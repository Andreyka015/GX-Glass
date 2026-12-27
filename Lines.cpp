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

namespace {
using namespace Gdiplus;
using Microsoft::WRL::ComPtr;
using Element=ComPtr<IUIAutomationElement>;
enum Kind{Tab,Address,Caption,Button};
struct Box {
    RECT r{};
    Kind kind{};
    bool chosen{};
};
struct Layout { std::vector<Box> boxes; RECT page{}; };
using Result=std::shared_ptr<Layout>;
struct Request { HWND op; RECT frame; unsigned id; };
struct Work { Request req{}; bool queued{}; Result result; };
struct Queue {
    std::mutex guard;
    std::condition_variable signal;
    std::map<HWND,Work> jobs;
    std::atomic_bool stop{false};
};
std::shared_ptr<Queue> service;
HANDLE worker{};
unsigned serial{};
struct View {
    unsigned id{};
    HWND op{};
    int width{},height{},hot{-1},strength{-1};
    bool down{},active{},dirty{};
    ULONGLONG last{};
    Result data;
};
std::map<HWND,View> windows;
int width(RECT r){return r.right-r.left;}
int height(RECT r){return r.bottom-r.top;}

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
    void visit(IUIAutomationElement* e,Layout& out,int depth=0){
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
            Kind kind{};
            if(s==L"TabViewGx")kind=Tab;
            else if(s==L"AddressBarViewGx")kind=Address;
            else if(s==L"CaptionButtonGx")kind=Caption;
            else if(type==UIA_ButtonControlTypeId||s==L"MainMenuViewGx")kind=Button;
            else {
                if(type==UIA_GroupControlTypeId||type==UIA_PaneControlTypeId||
                   type==UIA_TabControlTypeId||type==UIA_ToolBarControlTypeId||
                   type==UIA_CustomControlTypeId||type==UIA_ListControlTypeId)
                    visit(c.Get(),out,depth+1);
                continue;
            }
            RECT cross{};
            if(width(r)<14||height(r)<14||height(r)>130||IntersectRect(&cross,&r,&out.page))continue;
            bool selected=false;
            if(kind==Tab){
                VARIANT v{};c->GetCachedPropertyValue(UIA_SelectionItemIsSelectedPropertyId,&v);
                selected=v.vt==VT_BOOL&&v.boolVal;VariantClear(&v);
            }
            out.boxes.push_back({r,kind,selected});
        }
    }
    Result read(Request job){
        HWND op=job.op;
        auto out=std::make_shared<Layout>();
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
                    budget=240;visit(e.Get(),*out);
                    for(auto& b:out->boxes)OffsetRect(&b.r,-frame.left,-frame.top);
                    OffsetRect(&out->page,-frame.left,-frame.top);
                    return out;
                }
                if(name==L"Chrome_WidgetWin_1"||name==L"PageContainerViewGx")break;
                Element next;walker->GetParentElement(e.Get(),&next);e=std::move(next);
            }
        }
        Element root;u->ElementFromHandle(op,&root);
        if(root){budget=240;visit(root.Get(),*out);}
        for(auto& b:out->boxes)OffsetRect(&b.r,-frame.left,-frame.top);
        OffsetRect(&out->page,-frame.left,-frame.top);
        return out;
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
                auto it=std::find_if(q.jobs.begin(),q.jobs.end(),[](auto& kv){return kv.second.queued;});
                if(it==q.jobs.end()){q.signal.wait(lock);continue;}
                auto hwnd=it->first;auto job=it->second.req;it->second.queued=false;
                lock.unlock();
                auto result=reader.read(job);
                lock.lock();
                auto target=q.jobs.find(hwnd);
                if(target!=q.jobs.end()&&target->second.req.id==job.id)target->second.result=result;
            }
        }
    }catch(...){}
    CoUninitialize();return 0;
}

bool draw(HWND overlay,RECT frame,const View& v) {
    int w=v.width,h=v.height;
    if(w<1||h<1||1LL*w*h>40000000LL)return false;
    auto dc=CreateCompatibleDC(nullptr);
    BITMAPINFO bi{};bi.bmiHeader={40,w,-h,1,32,BI_RGB};
    void* pixels{};
    auto bm=CreateDIBSection(dc,&bi,DIB_RGB_COLORS,&pixels,nullptr,0);
    if(!bm){DeleteDC(dc);return false;}
    auto old=SelectObject(dc,bm);
    if(v.data&&!v.data->boxes.empty()){
        Bitmap canvas(w,h,4*w,PixelFormat32bppPARGB,(BYTE*)pixels);
        Graphics g(&canvas);g.SetSmoothingMode(SmoothingModeAntiAlias);
        auto p=v.data->page;
        g.ExcludeClip(Rect(p.left,p.top,width(p),height(p)));
        float factor=GetDpiForWindow(v.op)/96.f;
        int i=-1;
        for(auto& b:v.data->boxes){
            ++i;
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
    bool ok=UpdateLayeredWindow(overlay,nullptr,&at,&size,dc,&origin,0,&blend,ULW_ALPHA);
    SelectObject(dc,old);DeleteObject(bm);DeleteDC(dc);return ok;
}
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
    v.dirty|=resized||layoutChanged||(!v.active&&active);
    bool repaint=resized||level!=v.strength||active!=v.active;
    {
        std::lock_guard lock(service->guard);
        auto& work=service->jobs[overlay];
        if(work.result&&work.req.id==v.id){
            auto next=std::move(work.result);
            auto& prev=v.data;
            if(!prev||prev->boxes.size()!=next->boxes.size()||
               !std::equal(prev->boxes.begin(),prev->boxes.end(),next->boxes.begin(),[](auto& a,auto& b){
                   return a.kind==b.kind&&a.chosen==b.chosen&&EqualRect(&a.r,&b.r);
               })){v.data=next;repaint=true;}
        }
        if(v.dirty&&(!v.last||now-v.last>=185)){
            work.req={opera,frame,v.id};work.queued=true;v.dirty=false;v.last=now;service->signal.notify_one();
        }
    }
    POINT pos{};int hot=-1;
    if(active&&v.data&&GetCursorPos(&pos)){
        pos.x-=frame.left;pos.y-=frame.top;
        int i=0;for(auto& b:v.data->boxes){if(PtInRect(&b.r,pos)){hot=i;break;}++i;}
    }
    bool down=hot>=0&&(GetAsyncKeyState(VK_LBUTTON)&0x8000);
    repaint|=hot!=v.hot||down!=v.down;
    v.hot=hot;v.down=down;v.active=active;v.strength=level;
    if(repaint){if(!draw(overlay,frame,v))v.strength=-1;}
    else {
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
