#define NOMINMAX
#include "Lines.h"
#include <dwmapi.h>
#include <objidl.h>
#include <gdiplus.h>
#include <uiautomation.h>
#include <wrl/client.h>
#include <algorithm>
#include <vector>
#include <map>
#include <memory>
#include <string>
#include <mutex>
#include <thread>
#include <condition_variable>
#include <atomic>
#include <chrono>
#include <cstring>

namespace {
using namespace Gdiplus;
using Microsoft::WRL::ComPtr;
using Element=ComPtr<IUIAutomationElement>;
enum Kind{Tab,Address,Caption,Button};
struct Box {
    RECT r{};
    Kind kind{};
    bool chosen{};
    bool tabStrip{};
};
struct Layout { std::vector<Box> boxes; RECT page{},bar{}; bool partial{}; };
using Result=std::shared_ptr<Layout>;
struct Request { HWND op; RECT frame; unsigned id; };
using Clock=std::chrono::steady_clock;
using namespace std::chrono_literals;
struct Work {
    Request req{};
    bool queued{},editing{};
    Result result;
    Clock::time_point next{},until{};
};
struct Queue {
    std::mutex guard;
    std::condition_variable signal;
    std::map<HWND,Work> jobs;
    std::atomic_bool stop{false};
};
std::shared_ptr<Queue> service;
HANDLE worker{};
unsigned serial{};
struct Surface {
    HDC dc=CreateCompatibleDC(nullptr);
    HBITMAP bitmap{};
    HGDIOBJ original{};
    void* pixels{};
    Surface(int w,int h){
        if(!dc)return;
        BITMAPINFO bi{};bi.bmiHeader={40,w,-h,1,32,BI_RGB};
        bitmap=CreateDIBSection(dc,&bi,DIB_RGB_COLORS,&pixels,nullptr,0);
        if(bitmap)original=SelectObject(dc,bitmap);
    }
    ~Surface(){
        if(original)SelectObject(dc,original);
        if(bitmap)DeleteObject(bitmap);
        if(dc)DeleteDC(dc);
    }
};
struct View {
    unsigned id{};
    HWND op{};
    int width{},height{},hot{-1},strength{-1};
    POINT origin{};
    bool down{},active{},dirty{};
    ULONGLONG last{};
    Result data;
    std::unique_ptr<Surface> surface;
    ULONGLONG painted{};
};
std::map<HWND,View> windows;
int width(RECT r){return r.right-r.left;}
int height(RECT r){return r.bottom-r.top;}

// During a GX resize, UIA reports moving tab origins but can retain the
// previous widths for several frames. The neighbouring origin is the
// maximum safe right edge, even for the wider selected tab and the + button.
void fitTabs(Layout& l){
    auto first=std::stable_partition(l.boxes.begin(),l.boxes.end(),[](auto& b){return !b.tabStrip;});
    std::stable_sort(first,l.boxes.end(),[](auto& a,auto& b){return a.r.left<b.r.left;});
    for(auto i=first;i!=l.boxes.end();++i){
        RECT r=i->r;
        if(!IsRectEmpty(&l.bar))IntersectRect(&i->r,&r,&l.bar);
        auto next=i+1;
        if(next==l.boxes.end()||next->r.top>=r.bottom||next->r.bottom<=r.top)continue;
        const LONG gap=next->r.left-i->r.right;
        // On close, the cached width can instead be too small. Follow
        // the adjacent origin only inside an expanding row of normal tabs.
        // Leave pinned tabs, group separators and the add button alone.
        bool expanding=l.partial&&i->kind==Tab&&next->kind==Tab&&
            width(r)>height(r)*2&&r.top==next->r.top&&r.bottom==next->r.bottom&&
            gap>2&&gap<=std::min(width(r)/4,height(r)+height(r)/3)&&
            next->r.left<l.bar.right;
        if(gap<0||expanding)i->r.right=next->r.left;
    }
    std::erase_if(l.boxes,[](auto& b){return width(b.r)<8||height(b.r)<8;});
}

RECT viewport(HWND op){
    RECT largest{};
    for(HWND c=GetWindow(op,GW_CHILD);c;c=GetWindow(c,GW_HWNDNEXT)){
        wchar_t cls[72]{};
        if(!IsWindowVisible(c)||!GetClassName(c,cls,72)||wcscmp(cls,L"Chrome_RenderWidgetHostHWND"))continue;
        RECT r{};
        if(GetWindowRect(c,&r)&&width(r)*height(r)>width(largest)*height(largest))largest=r;
    }
    return largest;
}

struct Reader {
    ComPtr<IUIAutomation> u;
    ComPtr<IUIAutomationTreeWalker> walker;
    ComPtr<IUIAutomationCacheRequest> cache;
    ComPtr<IUIAutomationCondition> yes;
    Queue& q;
    int budget{};
    struct StripCache {
        Element bar;
        RECT frame{};
        Layout fixed;
    };
    // Keep references on this COM thread. A background window's layout
    // pass must not evict the foreground strip in the middle of a resize.
    std::map<unsigned,StripCache> strips;
    Element bar;
    bool init(){
        if(FAILED(CoCreateInstance(__uuidof(CUIAutomation8),nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&u)))||
           FAILED(u->get_ControlViewWalker(&walker))||FAILED(u->CreateTrueCondition(&yes))||
           FAILED(u->CreateCacheRequest(&cache)))return false;
        ComPtr<IUIAutomation2> timeouts;
        if(SUCCEEDED(u.As(&timeouts))){timeouts->put_ConnectionTimeout(650);timeouts->put_TransactionTimeout(500);}
        cache->put_TreeScope(TreeScope_Element);
        for(auto id:{UIA_ClassNamePropertyId,UIA_ControlTypePropertyId,UIA_BoundingRectanglePropertyId,
                     UIA_SelectionItemIsSelectedPropertyId})cache->AddProperty(id);
        return true;
    }
    static std::wstring cls(IUIAutomationElement* e,bool cached){
        BSTR n{};
        if(cached)e->get_CachedClassName(&n);else e->get_CurrentClassName(&n);
        std::wstring s=n?n:L"";SysFreeString(n);return s;
    }
    // Never descend into the page, popups or the browser's own web views.
    void visit(IUIAutomationElement* e,Layout& out,int depth=0,bool strip=false){
        if(depth>19||!e||budget<=0||q.stop)return;
        ComPtr<IUIAutomationElementArray> children;
        if(FAILED(e->FindAllBuildCache(TreeScope_Children,yes.Get(),cache.Get(),&children))||!children)return;
        int n{};children->get_Length(&n);
        for(int i=0;i<n&&budget-->0&&!q.stop;++i){
            Element c;children->GetElement(i,&c);if(!c)continue;
            CONTROLTYPEID type{};c->get_CachedControlType(&type);
            if(type==UIA_DocumentControlTypeId)continue;
            auto s=cls(c.Get(),true);
            if(s==L"PageContainerViewGx"||s==L"ContentsWebView"||s==L"WebView"||
               s==L"Chrome_RenderWidgetHostHWND"||s==L"InfoBarContainerView")continue;
            RECT r{};c->get_CachedBoundingRectangle(&r);
            if(s==L"TabBarGx"){
                bar=c;out.bar=r;
                visit(c.Get(),out,depth+1,true);
                continue;
            }
            Kind kind{};
            if(s==L"TabViewGx")kind=Tab;
            else if(s==L"AddressBarViewGx")kind=Address;
            else if(s==L"CaptionButtonGx")kind=Caption;
            else if(type==UIA_ButtonControlTypeId||s==L"MainMenuViewGx")kind=Button;
            else {
                if(type==UIA_GroupControlTypeId||type==UIA_PaneControlTypeId||
                   type==UIA_TabControlTypeId||type==UIA_ToolBarControlTypeId||
                   type==UIA_CustomControlTypeId||type==UIA_ListControlTypeId)
                    visit(c.Get(),out,depth+1,strip);
                continue;
            }
            RECT cross{};
            if(width(r)<14||height(r)<14||height(r)>130||IntersectRect(&cross,&r,&out.page))continue;
            bool selected=false;
            if(kind==Tab){
                VARIANT v{};c->GetCachedPropertyValue(UIA_SelectionItemIsSelectedPropertyId,&v);
                selected=v.vt==VT_BOOL&&v.boolVal;VariantClear(&v);
            }
            out.boxes.push_back({r,kind,selected,strip||kind==Tab});
        }
    }
    Result finish(Request job,Result out){
        if(!out->partial&&bar){
            auto& cacheEntry=strips[job.id];
            cacheEntry.frame=job.frame;
            cacheEntry.bar=std::move(bar);
            cacheEntry.fixed=*out;
            std::erase_if(cacheEntry.fixed.boxes,[](auto& b){return b.tabStrip;});
        }
        fitTabs(*out);
        for(auto& b:out->boxes)OffsetRect(&b.r,-job.frame.left,-job.frame.top);
        OffsetRect(&out->page,-job.frame.left,-job.frame.top);
        OffsetRect(&out->bar,-job.frame.left,-job.frame.top);
        return out;
    }
    Result read(Request job,bool fast){
        HWND op=job.op;
        auto out=std::make_shared<Layout>();
        auto it=strips.find(job.id);
        if(fast&&it!=strips.end()&&EqualRect(&job.frame,&it->second.frame)){
            auto& cached=it->second;
            *out=cached.fixed;
            budget=512;
            visit(cached.bar.Get(),*out,0,true);
            if(out->boxes.size()>cached.fixed.boxes.size()){
                out->partial=true;
                return finish(job,out);
            }
            *out={};
        }
        bar.Reset();
        auto frame=job.frame;out->page=viewport(op);
        if(IsRectEmpty(&out->page)||out->page.top-frame.top<28||IsIconic(op))return out;
        // The live wallpaper can hide descendants from root traversal.
        // Anchor only on the verified, unobscured top strip above the renderer.
        for(int pc:{44,18,77}){
            POINT p{frame.left+width(frame)*pc/100,
                    frame.top+std::min<LONG>(out->page.top-frame.top-3,MulDiv(20,GetDpiForWindow(op),96))};
            if(GetAncestor(WindowFromPoint(p),GA_ROOT)!=op)continue;
            Element e;u->ElementFromPoint(p,&e);
            for(int depth=0;e&&depth<16&&!q.stop;++depth){
                auto name=cls(e.Get(),false);
                if(name==L"WindowDecoratorGx"){
                    budget=640;visit(e.Get(),*out);
                    return finish(job,out);
                }
                if(name==L"Chrome_WidgetWin_1"||name==L"PageContainerViewGx")break;
                Element next;walker->GetParentElement(e.Get(),&next);e=std::move(next);
            }
        }
        Element root;u->ElementFromHandle(op,&root);
        if(root){budget=640;visit(root.Get(),*out);}
        return finish(job,out);
    }
};

DWORD WINAPI run(void* state){
    std::unique_ptr<std::shared_ptr<Queue>> holder(static_cast<std::shared_ptr<Queue>*>(state));
    Queue& q=**holder;
    if(FAILED(CoInitializeEx(nullptr,COINIT_MULTITHREADED)))return 0;
    try{
        Reader reader{{},{},{},{},q};
        if(reader.init()){
            std::unique_lock lock(q.guard);
            while(!q.stop){
                auto wake=Clock::time_point::max();
                auto it=q.jobs.end();
                for(auto j=q.jobs.begin();j!=q.jobs.end();++j){
                    auto& work=j->second;
                    if(work.queued&&!work.editing&&work.next<wake){wake=work.next;it=j;}
                }
                if(it==q.jobs.end()){q.signal.wait(lock);continue;}
                auto now=Clock::now();
                if(wake>now){q.signal.wait_until(lock,wake);continue;}
                auto hwnd=it->first;auto& w=it->second;auto job=w.req;
                bool fast=now<w.until;
                // One full read after motion ends. Never poll UIA at idle.
                w.queued=fast;
                w.next=now+15ms;
                std::vector<unsigned> live;
                if(!fast)for(auto& [key,work]:q.jobs)live.push_back(work.req.id);
                lock.unlock();
                if(!fast)std::erase_if(reader.strips,[&](auto& kv){
                    return std::find(live.begin(),live.end(),kv.first)==live.end();
                });
                auto result=reader.read(job,fast);
                lock.lock();
                auto target=q.jobs.find(hwnd);
                if(target!=q.jobs.end()&&target->second.req.id==job.id&&!target->second.editing&&!result->boxes.empty()){
                    target->second.result=result;
                    LinesReady(job.op,hwnd);
                }
            }
        }
    }catch(...){}
    CoUninitialize();return 0;
}

bool draw(HWND overlay,RECT frame,View& v,bool tabsOnly) {
    int w=v.width,h=v.height;
    if(w<1||h<1||1LL*w*h>40000000LL)return false;
    if(!v.surface){v.surface=std::make_unique<Surface>(w,h);tabsOnly=false;}
    auto& surface=*v.surface;
    if(!surface.original){v.surface.reset();return false;}
    auto pixels=static_cast<BYTE*>(surface.pixels);
    RECT dirty{0,0,w,h};
    if(tabsOnly)dirty.bottom=std::clamp<LONG>(v.data->bar.bottom+3,1,h);
    std::memset(pixels,0,size_t(w)*4*dirty.bottom);
    v.painted=GetTickCount64();
    if(v.data&&!v.data->boxes.empty()){
        Bitmap canvas(w,dirty.bottom,4*w,PixelFormat32bppPARGB,pixels);
        Graphics g(&canvas);g.SetSmoothingMode(SmoothingModeAntiAlias);
        auto p=v.data->page;
        g.ExcludeClip(Rect(p.left,p.top,width(p),height(p)));
        float factor=GetDpiForWindow(v.op)/96.f;
        int i=-1;
        for(auto& b:v.data->boxes){
            ++i;
            if(b.r.top>=dirty.bottom)continue;
            bool hot=i==v.hot;
            float f=v.strength/100.f*(v.active?1:.8f);
            float a=hot?(v.down?255:234):b.chosen?194:b.kind==Button?83:b.kind==Caption?108:142;
            float thick=std::max(1.f,.82f*factor);
            Pen shadow(Color(BYTE(a*f*.62f),10,6,16),thick+1.6f);
            Pen stroke(Color(BYTE(std::min(255.f,a*f*(hot?1.55f:1.f))),255,
                             hot?(v.down?58:115):b.chosen?145:190,
                             hot?(v.down?100:156):b.chosen?175:211),thick);
            auto r=b.r;
            float inset=std::max(1.7f,factor*1.6f);
            float x=r.left+inset,y=r.top+inset,bw=width(r)-2*inset,bh=height(r)-2*inset;
            float d=std::min({(b.kind==Address?12.f:8.f)*factor,bw,bh});
            if(d<=2)continue;
            GraphicsPath path;
            path.AddArc(x,y,d,d,180.f,90.f);path.AddArc(x+bw-d,y,d,d,270.f,90.f);
            path.AddArc(x+bw-d,y+bh-d,d,d,0.f,90.f);path.AddArc(x,y+bh-d,d,d,90.f,90.f);
            path.CloseFigure();g.DrawPath(&shadow,&path);g.DrawPath(&stroke,&path);
        }
    }
    SIZE size{w,h};POINT at{frame.left,frame.top},origin{};
    BLENDFUNCTION blend{AC_SRC_OVER,0,255,AC_SRC_ALPHA};
    UPDATELAYEREDWINDOWINFO info{sizeof(info),nullptr,&at,&size,surface.dc,&origin,0,&blend,ULW_ALPHA,&dirty};
    return UpdateLayeredWindowIndirect(overlay,&info)!=FALSE;
}
}
void LinesEditing(HWND overlay,bool editing){
    if(!service)return;
    std::lock_guard lock(service->guard);
    auto it=service->jobs.find(overlay);
    if(it==service->jobs.end()||it->second.editing==editing)return;
    auto& w=it->second;
    w.editing=editing;
    w.result.reset();
    w.until={};
    w.queued=!editing;
    // Reuse the last known geometry during editing. Give GX time to
    // replace its renderer before asking it for a fresh control tree.
    if(!editing)w.next=Clock::now()+260ms;
    service->signal.notify_one();
}
void LinesMotion(HWND overlay){
    if(!service)return;
    std::lock_guard lock(service->guard);
    auto it=service->jobs.find(overlay);
    if(it==service->jobs.end()||!it->second.req.op||it->second.editing)return;
    auto& w=it->second;
    w.until=Clock::now()+360ms;
    w.queued=true;
    service->signal.notify_one();
}
void LinesRefresh(HWND opera, HWND overlay, RECT frame, int level, bool layoutChanged){
    if(!service){
        service=std::make_shared<Queue>();
        auto ref=new std::shared_ptr<Queue>(service);
        worker=CreateThread(nullptr,0,run,ref,0,nullptr);
        if(!worker){delete ref;service.reset();return;}
    }
    auto& v=windows[overlay];auto now=GetTickCount64();
    bool active=GetForegroundWindow()==opera;
    bool resized=v.width!=width(frame)||v.height!=height(frame)||v.op!=opera;
    if(resized){v={};v.op=opera;v.id=++serial;v.width=width(frame);v.height=height(frame);}
    else if(v.origin.x!=frame.left||v.origin.y!=frame.top){
        v.id=++serial;v.dirty=true;v.last=0;
    }
    v.origin={frame.left,frame.top};
    v.dirty|=resized||(layoutChanged&&active)||(!v.active&&active);
    bool repaint=resized||level!=v.strength||active!=v.active;
    bool tabsOnly=false;
    {
        std::lock_guard lock(service->guard);
        auto& work=service->jobs[overlay];
        if(work.result&&work.req.id==v.id){
            auto next=std::move(work.result);
            auto& prev=v.data;
            if(!prev||!EqualRect(&prev->page,&next->page)||prev->boxes.size()!=next->boxes.size()||
               !std::equal(prev->boxes.begin(),prev->boxes.end(),next->boxes.begin(),[](auto& a,auto& b){
                   return a.kind==b.kind&&a.chosen==b.chosen&&EqualRect(&a.r,&b.r);
               })){
                tabsOnly=!repaint&&prev&&next->partial&&!IsRectEmpty(&next->bar)&&
                         EqualRect(&prev->bar,&next->bar)&&EqualRect(&prev->page,&next->page);
                v.data=next;repaint=true;
            }
        }
        if(v.dirty&&(!v.last||now-v.last>=90)){
            if(work.req.id!=v.id){bool editing=work.editing;work={};work.editing=editing;}
            work.req={opera,frame,v.id};work.queued=true;v.dirty=false;v.last=now;service->signal.notify_one();
        }
    }
    POINT pos{};int hot=-1;
    if(active&&v.data&&GetCursorPos(&pos)){
        pos.x-=frame.left;pos.y-=frame.top;
        int i=0;for(auto& b:v.data->boxes){if(PtInRect(&b.r,pos)){hot=i;break;}++i;}
    }
    bool down=hot>=0&&(GetAsyncKeyState(VK_LBUTTON)&0x8000);
    if(hot!=v.hot||down!=v.down){repaint=true;tabsOnly=false;}
    v.hot=hot;v.down=down;v.active=active;v.strength=level;
    if(repaint){if(!draw(overlay,frame,v,tabsOnly))v.strength=-1;}
    else {
        if(now>=v.painted+500)v.surface.reset();
        RECT current{};GetWindowRect(overlay,&current);
        if(current.left!=frame.left||current.top!=frame.top)
            SetWindowPos(overlay,nullptr,frame.left,frame.top,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
    }
}
void LinesDrop(HWND overlay){
    if(!service)return;
    if(overlay){
        windows.erase(overlay);
        std::lock_guard lock(service->guard);service->jobs.erase(overlay);return;
    }
    windows.clear();
    {std::lock_guard lock(service->guard);service->stop=true;service->signal.notify_one();}
    WaitForSingleObject(worker,600);CloseHandle(worker);worker=nullptr;
    service.reset();
}
