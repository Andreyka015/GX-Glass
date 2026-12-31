#define NOMINMAX
#include "Visuals.h"
#include "Panel.h"
#include <shellapi.h>
#include <shlobj.h>
#include <gdiplus.h>
#include <map>
#include <set>
#include <cstdio>
#include <cstdarg>
#include <cwchar>
#include <iterator>
#include <filesystem>
#include <winver.h>
#include "Lines.h"
using namespace std;
namespace fs=std::filesystem;
bool diagnostics=false;
FILE* logFile=nullptr;
void trace(const char* fmt,...){
    if(!logFile)return;
    fprintf(logFile,"%llu ",GetTickCount64());
    va_list v;va_start(v,fmt);vfprintf(logFile,fmt,v);va_end(v);fprintf(logFile,"\n");fflush(logFile);
}
Options options;
constexpr auto kProp=L"GXGlass.LWA.Owner.6A64B4C0";
constexpr auto kLayer=L"GXGlass.Layer.6A64B4C0";
constexpr auto kApp=L"GXGlass.Service.6A64B4C0";
constexpr UINT WM_TRAY=WM_APP+10,WM_REFRESH=WM_APP+11,WM_PANEL=WM_APP+12,WM_QUITGX=WM_APP+13,WM_ENABLEGX=WM_APP+14,WM_LINES=WM_APP+15;
HWND service;
HINSTANCE inst;
fs::path settingsFile,exe;
DWORD testPid=0;bool running=true, hotkey=false, refreshQueued=false,layoutDirty=false;
struct Names {const wchar_t* name;int Options::*member;};
const Names fields[]={{L"Enabled",&Options::enabled},{L"Transparency",&Options::transparency},{L"Blur",&Options::blur},{L"Outlines",&Options::outlines},{L"Sites",&Options::sites},{L"Light",&Options::light},{L"NewTab",&Options::start}};
void loadOptions(){
    options=Options{};
    for(auto& f:fields){
        int& v=options.*(f.member);int n=GetPrivateProfileIntW(L"Glass",f.name,v,settingsFile.c_str());
        v=clamp(n,0,(f.member==&Options::enabled||f.member==&Options::start||f.member==&Options::light)?1:100);
    }
}
void saveOptions(){
    wstring data;
    for(auto& f:fields){data+=f.name;data+=L"=";data+=to_wstring(options.*(f.member));data+=L'\0';}
    if(!WritePrivateProfileSectionW(L"Glass",data.c_str(),settingsFile.c_str()))PanelStatus(L"Не удалось сохранить настройки");
}
DWORD pidOf(HWND h){DWORD p=0;GetWindowThreadProcessId(h,&p);return p;}
bool hasClass(HWND h,const wchar_t* name){wchar_t c[100]={};GetClassNameW(h,c,100);return !wcscmp(c,name);}
bool isWidget(HWND h){return hasClass(h,L"Chrome_WidgetWin_1")||hasClass(h,L"Chrome_WidgetWin_2")||hasClass(h,L"Chrome_WidgetWin_0");}
bool shown(HWND h){
    if(!IsWindowVisible(h)||IsIconic(h))return false;
    int cloak=0;DwmGetWindowAttribute(h,DWMWA_CLOAKED,&cloak,sizeof cloak);
    return !cloak;
}
RECT bounds(HWND h){
    RECT r{};
    if(FAILED(DwmGetWindowAttribute(h,DWMWA_EXTENDED_FRAME_BOUNDS,&r,sizeof r))||IsRectEmpty(&r))GetWindowRect(h,&r);
    return r;
}
bool gxProcess(DWORD pid){
    if(testPid&&pid!=testPid)return false;
    HANDLE h=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);if(!h)return false;
    wchar_t text[2048];DWORD n=size(text);BOOL ok=QueryFullProcessImageNameW(h,0,text,&n);CloseHandle(h);
    if(!ok||_wcsicmp(fs::path(text).filename().c_str(),L"opera.exe"))return false;
    DWORD dummy=0,bytes=GetFileVersionInfoSizeW(text,&dummy);
    if(!bytes||bytes>1048576)return false;
    vector<BYTE> data(bytes);
    if(!GetFileVersionInfoW(text,0,bytes,data.data()))return false;
    struct Translation { WORD lang,code; }* tr=nullptr;
    UINT len=0;
    if(!VerQueryValueW(data.data(),L"\\VarFileInfo\\Translation",(void**)&tr,&len))return false;
    for(UINT i=0;i<len/sizeof(Translation);++i){
        wchar_t query[120];swprintf(query,120,L"\\StringFileInfo\\%04x%04x\\ProductName",tr[i].lang,tr[i].code);
        wchar_t* name=nullptr;UINT count=0;
        if(VerQueryValueW(data.data(),query,(void**)&name,&count)&&name&&wcsstr(name,L"Opera GX"))return true;
    }
    return false;
}
bool startPage(HWND h){
    // No browser API, history, URL, or document inspection. Match only
    // known short, localized start-page captions. Never log the title.
    wchar_t text[100]={};
    if(GetWindowTextLengthW(h)>=99||!GetWindowTextW(h,text,100))return false;
    wstring title=text;
    for(auto suffix:{L" - Opera GX",L" - Opera",L" — Opera GX",L" — Opera"})
        if(title.ends_with(suffix)){title.resize(title.size()-wcslen(suffix));break;}
    for(auto caption:{L"Экспресс-панель",L"Новая вкладка",L"Speed Dial",L"New Tab",L"Schnellwahl",L"Accès rapide",L"Експрес-панель",L"Szybkie wybieranie"})
        if(title==caption)return true;
    return false;
}
RECT viewBounds(HWND h,RECT frame){
    RECT un={};
    for(HWND c=GetWindow(h,GW_CHILD);c;c=GetWindow(c,GW_HWNDNEXT)){
        if(!IsWindowVisible(c)||!hasClass(c,L"Chrome_RenderWidgetHostHWND"))continue;
        RECT r{},clip;GetWindowRect(c,&r);
        if(IntersectRect(&clip,&r,&frame)&&Width(clip)>=90&&Height(clip)>=60)UnionRect(&un,&un,&clip);
    }
    if(!IsRectEmpty(&un))OffsetRect(&un,-frame.left,-frame.top);
    return un;
}
void restore(HWND h,DWORD owner){
    if((ULONG_PTR)GetPropW(h,kProp)!=owner)return;
    auto ex=GetWindowLongW(h,GWL_EXSTYLE);
    if(ex&WS_EX_LAYERED){
        SetLayeredWindowAttributes(h,0,255,LWA_ALPHA);
        SetWindowLongW(h,GWL_EXSTYLE,ex&~WS_EX_LAYERED);
    }
    RemovePropW(h,kProp);
}
BOOL CALLBACK recover(HWND h,LPARAM owner){if((ULONG_PTR)GetPropW(h,kProp)==(ULONG_PTR)owner&&isWidget(h)&&gxProcess(pidOf(h)))restore(h,(DWORD)owner);return TRUE;}
int guard(DWORD owner){
    HANDLE p=OpenProcess(SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,FALSE,owner);
    if(p){
        wchar_t path[2048]={};DWORD len=size(path);
        if(!QueryFullProcessImageNameW(p,0,path,&len)||_wcsicmp(path,exe.c_str())){CloseHandle(p);return 1;}
        WaitForSingleObject(p,INFINITE);CloseHandle(p);
    }
    EnumWindows(recover,owner);return 0;
}
bool startGuard(){
    STARTUPINFOW si={sizeof(si)};PROCESS_INFORMATION pi{};
    wstring args=L"\""+exe.wstring()+L"\" --guard "+to_wstring(GetCurrentProcessId());
    if(!CreateProcessW(exe.c_str(),args.data(),0,0,FALSE,CREATE_NO_WINDOW,nullptr,exe.parent_path().c_str(),&si,&pi))return false;
    CloseHandle(pi.hProcess);CloseHandle(pi.hThread);return true;
}
LRESULT CALLBACK layerProc(HWND h,UINT m,WPARAM a,LPARAM b){
    if(m==WM_NCHITTEST)return HTTRANSPARENT;
    if(m==WM_ERASEBKGND)return 1;
    if(m==WM_MOUSEACTIVATE)return MA_NOACTIVATE;
    return DefWindowProcW(h,m,a,b);
}
HWND layer(bool lines=false){
    return CreateWindowExW(WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW|WS_EX_TRANSPARENT|(lines?WS_EX_LAYERED:WS_EX_NOREDIRECTIONBITMAP),
                           kLayer,L"",WS_POPUP,0,0,1,1,0,0,inst,0);
}
void place(HWND h, HWND prior, RECT frame,bool overlay=false){
    if(!h)return;
    UINT f=SWP_NOACTIVATE|SWP_NOOWNERZORDER|SWP_NOSENDCHANGING;
    RECT r;GetWindowRect(h,&r);
    if(!IsWindowVisible(h))f|=SWP_SHOWWINDOW;
    if(EqualRect(&r,&frame))f|=SWP_NOMOVE|SWP_NOSIZE;
    if(overlay){
        HWND above=GetWindow(prior,GW_HWNDPREV);
        if(above==h)f|=SWP_NOZORDER;
        else prior=(above&&!(GetWindowLongW(above,GWL_EXSTYLE)&WS_EX_TOPMOST))?above:HWND_TOP;
    }else if(GetWindow(h,GW_HWNDPREV)==prior)f|=SWP_NOZORDER;
    if((f&(SWP_NOMOVE|SWP_NOZORDER))!=(SWP_NOMOVE|SWP_NOZORDER)||(f&SWP_SHOWWINDOW))
        SetWindowPos(h,prior,frame.left,frame.top,Width(frame),Height(frame),f);
}
#include "Quick.h"
// Some GX transitions (F11) restore a saved copy of the previous extended
// style. Only clear a returned layered flag on a window we actually managed.
map<HWND,DWORD> previous;
struct Glass {
    HWND h,canvas=nullptr,blur=nullptr,lines=nullptr;
    DWORD pid;
    Layers layers;
    bool popup=false,nt=false,attached=false,blurError=false;
    RECT frame={},page={};Options last{};
    ULONGLONG missingSince{};
    int opacity=-1;
    Glass(HWND win,bool menu):h(win),pid(pidOf(win)),popup(menu){}
    void dropLines(){if(lines){LinesDrop(lines);DestroyWindow(lines);lines=nullptr;}}
    void dropBlur(){if(blur){BlurFree(blur);DestroyWindow(blur);blur=nullptr;}}
    void detach(){
        if(attached&&pidOf(h)==pid){
            if(!popup)previous[h]=pid;
            restore(h,GetCurrentProcessId());
        }
        attached=false;opacity=-1;
        layers.clear();if(canvas){DestroyWindow(canvas);canvas=nullptr;}dropBlur();dropLines();
    }
    ~Glass(){detach();}
    bool alpha(int value){
        auto ex=GetWindowLongW(h,GWL_EXSTYLE);
        if(!attached||!(ex&WS_EX_LAYERED)){
            if(ex&WS_EX_LAYERED)return false;
            if(!SetPropW(h,kProp,(HANDLE)(ULONG_PTR)GetCurrentProcessId()))return false;
            SetLastError(0);
            if(!SetWindowLongW(h,GWL_EXSTYLE,ex|WS_EX_LAYERED)&&GetLastError()!=0){RemovePropW(h,kProp);return false;}
            attached=true;opacity=-1;
        }
        BYTE actual=255;COLORREF key=0;DWORD flags=0;
        if(opacity!=value||!GetLayeredWindowAttributes(h,&key,&actual,&flags)||actual!=value){
            if(!SetLayeredWindowAttributes(h,0,(BYTE)value,LWA_ALPHA))return false;
            opacity=value;
        }
        return true;
    }
    bool refresh(RECT f,RECT v,bool isStart,bool requestLayout){
        const auto& o=options;
        bool geometry=Width(f)!=Width(frame)||Height(f)!=Height(frame)||!EqualRect(&v,&page);
        int ui=o.transparency;
        int site=popup||isStart?ui:o.sites;
        int a=clamp(int(lround((100-max(ui,site))*2.55)),1,255);
        bool changed=geometry||nt!=isStart||last.transparency!=ui||last.sites!=o.sites||last.light!=o.light;
        if(a<255){
            if(!canvas)canvas=layer();
            if(!canvas)return false;
            place(canvas,h,f);
            if(changed||!attached||opacity!=a){
                if(!layers.update(canvas,h,f,v,isStart,o.light,ui,site,(255-a)/255.f,popup))return false;
            }
            if(o.blur>0){
                if(!blur)blur=layer();
                if(blur&&(geometry||last.blur!=o.blur||!attached||!IsWindowVisible(blur))){
                    int hr=BlurSet(blur,Width(f),Height(f),o.blur);
                    blurError=hr!=0;
                    if(hr){trace("blur error %x",hr);dropBlur();}
                }
                if(blur)place(blur,canvas,f);
            }else{dropBlur();blurError=false;}
            if(!alpha(a))return false;
        }else if(attached)detach();
        if(!popup&&o.outlines){
            if(!lines){lines=layer(true);requestLayout=true;}
            if(lines){
                LinesRefresh(h,lines,f,o.outlines,requestLayout||geometry||nt!=isStart);
                place(lines,h,f,true);
            }
        }else dropLines();
        last=o;nt=isStart;frame=f;page=v;
        return true;
    }
};
map<HWND,unique_ptr<Glass>> windows;
map<HWND,ULONGLONG> popupSince;
map<DWORD,bool> cache;
struct Candidate {HWND h;DWORD pid;bool popup;RECT frame;};
// The address dropdown is a separate owned window. Its top row is a
// cutout for the *owner's* live editor. A backdrop on this window covers
// the caret and text. Recognize it before attaching any layers, including
// while the dropdown's WebView is still hidden or changing height.
bool toolbarDropdown(const Candidate& popup){
    HWND parent=GetWindow(popup.h,GW_OWNER);
    if(!parent||pidOf(parent)!=popup.pid||!isWidget(parent))return false;
    RECT frame=bounds(parent),view=viewBounds(parent,frame);
    RECT r=popup.frame;
    int dpi=GetDpiForWindow(parent);
    int row=MulDiv(48,dpi,96);
    int top=r.top-frame.top;
    int limit=IsRectEmpty(&view)?3*row:view.top;
    if(top < -row || top>limit+row/4 ||
       r.right<=frame.left || r.left>=frame.right)return false;
    // Keep side panels (including Easy Setup) eligible for glass.
    bool spansBar=(GetWindowLongW(popup.h,GWL_EXSTYLE)&WS_EX_NOACTIVATE) &&
        Width(r)>=Width(frame)/3 &&
        r.left>frame.left+row/2 && r.right<frame.right-row/2;
    HWND child=FindWindowExW(popup.h,nullptr,L"Chrome_RenderWidgetHostHWND",nullptr);
    RECT web{};
    bool editorGap=child&&GetWindowRect(child,&web)&&web.top>=r.top+row/3&&
                   web.top<=r.top+2*row&&Width(web)>=Width(r)*3/4;
    return spansBar||editorGap;
}
BOOL CALLBACK findGX(HWND h,LPARAM context){
    if(!IsWindowVisible(h)||!isWidget(h))return TRUE;
    DWORD pid=pidOf(h);
    if(!cache.count(pid))cache[pid]=gxProcess(pid);
    if(!cache[pid]||!shown(h))return TRUE;
    auto ex=GetWindowLongW(h,GWL_EXSTYLE);auto style=GetWindowLongW(h,GWL_STYLE);
    if(ex&WS_EX_TOPMOST)return TRUE;
    if((ex&WS_EX_LAYERED)&&(ULONG_PTR)GetPropW(h,kProp)!=GetCurrentProcessId()){
        if(!previous.count(h)||previous[h]!=pid)return TRUE;
        BYTE a=255;COLORREF key=0;DWORD flags=0;
        if(GetLayeredWindowAttributes(h,&key,&a,&flags)&&(a!=255||flags!=LWA_ALPHA))return TRUE;
        SetWindowLongW(h,GWL_EXSTYLE,ex&~WS_EX_LAYERED);
        previous.erase(h);
    }
    RECT f=bounds(h);if(Width(f)<65||Height(f)<30)return TRUE;
    bool popup=!(style&WS_CAPTION);
    if(popup&&!(style&WS_POPUP))return TRUE;
    if(popup&&!GetWindow(h,GW_OWNER)&&!(ex&WS_EX_TOOLWINDOW))return TRUE;
    if(!popup&&!hasClass(h,L"Chrome_WidgetWin_1"))return TRUE;
    ((vector<Candidate>*)context)->push_back({h,pid,popup,f});return TRUE;
}
int mainCount=0;
bool updating=false;
void refresh(bool layout){
    if(!running||updating)return;
    updating=true;
    vector<Candidate> found;
    if(cache.size()>64)cache.clear();
    EnumWindows(findGX,(LPARAM)&found);
    set<DWORD> normal;
    set<HWND> nativePopups,editing;
    for(auto& e:found){
        if(!e.popup)normal.insert(e.pid);
        else if(toolbarDropdown(e)){
            nativePopups.insert(e.h);
            editing.insert(GetWindow(e.h,GW_OWNER));
        }
    }
    mainCount=0;
    set<HWND> valid;
    set<HWND> visiblePopups;
    bool fallback=false,blurError=false,error=false;
    HWND quick=nullptr;
    for(auto& e:found){
        HWND h=e.h;
        if(!normal.count(e.pid))continue;
        if(e.popup){
            if(nativePopups.count(h))continue;
            // GX animates some popups by moving a WebView in from outside
            // its parent. Changing WS_EX_LAYERED mid-transition can strand
            // it offscreen. Wait until the initial animation has settled.
            visiblePopups.insert(h);
            auto [it,newPopup]=popupSince.try_emplace(h,GetTickCount64());
            if(GetTickCount64()-it->second<450){
                if(newPopup)SetTimer(service,5,480,nullptr);
                continue;
            }
            if(FindWindowExW(h,0,L"Chrome_RenderWidgetHostHWND",nullptr)&&Width(viewBounds(h,e.frame))<Width(e.frame)/2)continue;
        }
        if(e.popup&&Quick::matches(h,e.frame))quick=h;
        if(!e.popup)mainCount++;
        if(!options.enabled)continue;
        if(!e.popup){
            auto it=windows.find(h);
            if(it!=windows.end()&&it->second->lines)
                LinesEditing(it->second->lines,editing.count(h)!=0);
        }
        RECT v=viewBounds(h,e.frame);
        if(!e.popup&&IsRectEmpty(&v)){
            // Navigation and tab changes hide the old renderer before the
            // new one is shown. Toggling WS_EX_LAYERED in this gap can
            // reset the Chromium surface mid-navigation.
            auto it=windows.find(h);
            if(it!=windows.end() && it->second->pid==e.pid && !it->second->popup){
                auto& win=*it->second;
                auto now=GetTickCount64();
                if(!win.missingSince)win.missingSince=now;
                if(now-win.missingSince<650 && EqualRect(&e.frame,&win.frame)){
                    valid.insert(h);
                    SetTimer(service,6,40,nullptr);
                }
            }
            continue;
        }
        if(!e.popup&&v.top<2&&Height(v)>=Height(e.frame)-6)continue;
        if(e.popup){
            // Short-lived browser menus are also independent top-level
            // windows. Leave large video and standalone app panels alone.
            if(!IsRectEmpty(&v)&&Width(v)>1000&&Height(v)>700)continue;
            v={0,Height(e.frame),Width(e.frame),Height(e.frame)};
        }
        bool nt=!e.popup&&options.start&&startPage(h);
        auto& handle=windows[h];
        if(!handle||handle->pid!=e.pid||handle->popup!=e.popup)handle=make_unique<Glass>(h,e.popup);
        handle->missingSince=0;
        if(handle->refresh(e.frame,v,nt,layout)){
            valid.insert(h);fallback|=handle->layers.fallback;blurError|=handle->blurError;
        }else error=true;
    }
    erase_if(windows,[&](auto& p){return !valid.count(p.first);});
    erase_if(popupSince,[&](auto& p){return !visiblePopups.count(p.first);});
    Quick::show(quick);
    PanelStatus(!options.enabled?L"Режим выключен  ·  стандартный вид Opera GX":
                error?L"Не удалось применить эффект к одному из окон":
                blurError?L"Размытие недоступно  ·  проверьте эффекты Windows":
                fallback?L"Базовый режим DWM  ·  без коррекции контраста":
                !mainCount?L"Ожидание окна Opera GX":
                windows.empty()?L"Эффект приостановлен для этого окна":
                L"Opera GX подключена    ·    Режим включён");
    updating=false;
}
void enqueue(bool layout=false){
    layoutDirty|=layout;
    if(!refreshQueued){refreshQueued=true;PostMessageW(service,WM_REFRESH,0,0);}
}
void SettingsChanged(){
    enqueue();SetTimer(service,3,200,nullptr);
    if(PanelHandle())InvalidateRect(PanelHandle(),nullptr,FALSE);
}
void LinesReady(HWND opera,HWND overlay){
    PostMessageW(service,WM_LINES,(WPARAM)opera,(LPARAM)overlay);
}
void CALLBACK events(HWINEVENTHOOK,DWORD event,HWND h,LONG obj,LONG child,DWORD,DWORD){
    if(!running||!h)return;
    if(obj==OBJID_CLIENT){
        // Only browser chrome, never document accessibility events.
        if(event==EVENT_OBJECT_REORDER||event==EVENT_OBJECT_SELECTION||
           (event==EVENT_OBJECT_LOCATIONCHANGE&&child!=CHILDID_SELF)){
            auto it=windows.find(h);
            if(it!=windows.end()&&it->second->lines)LinesMotion(it->second->lines);
        }
        return;
    }
    if(obj!=OBJID_WINDOW||child!=CHILDID_SELF)return;
    bool known=windows.count(h);
    if(event==EVENT_SYSTEM_FOREGROUND){enqueue(true);return;}
    if(event==EVENT_OBJECT_DESTROY){
        previous.erase(h);
        if(known||h==Quick::anchor)enqueue();
        return;
    }
    if(!known&&!isWidget(h)&&!hasClass(h,L"Chrome_RenderWidgetHostHWND"))return;
    if(event==EVENT_OBJECT_LOCATIONCHANGE){
        if(!refreshQueued){refreshQueued=true;SetTimer(service,4,10,nullptr);}
    }
    else enqueue(event==EVENT_OBJECT_NAMECHANGE||event==EVENT_SYSTEM_MOVESIZEEND||event==EVENT_OBJECT_SHOW);
}
NOTIFYICONDATAW nid={sizeof nid};
UINT taskbarCreated=0;
void notify(){
    nid.hWnd=service;nid.uID=1;nid.uFlags=NIF_ICON|NIF_TIP|NIF_MESSAGE;nid.uCallbackMessage=WM_TRAY;
    nid.hIcon=LoadIconW(inst,MAKEINTRESOURCE(1));if(!nid.hIcon)nid.hIcon=LoadIconW(nullptr,IDI_APPLICATION);
    wcscpy_s(nid.szTip,hotkey?L"GX Glass  ·  Ctrl + Alt + G":L"GX Glass  ·  Прозрачный режим");
    Shell_NotifyIconW(NIM_ADD,&nid);
}
void popupMenu(){
    HMENU m=CreatePopupMenu();
    AppendMenuW(m,MF_STRING,1,L"Открыть настройки");SetMenuDefaultItem(m,1,FALSE);
    AppendMenuW(m,MF_STRING|(options.enabled?MF_CHECKED:0),2,L"Прозрачный режим");
    AppendMenuW(m,MF_SEPARATOR,0,nullptr);AppendMenuW(m,MF_STRING,3,L"Выключить и выйти");
    POINT pt;GetCursorPos(&pt);SetForegroundWindow(service);
    int id=TrackPopupMenu(m,TPM_RETURNCMD|TPM_RIGHTBUTTON,pt.x,pt.y,0,service,nullptr);
    DestroyMenu(m);PostMessageW(service,WM_NULL,0,0);
    if(id==1)PanelShow();if(id==2){options.enabled=!options.enabled;SettingsChanged();}
    if(id==3)PostMessageW(service,WM_QUITGX,0,0);
}
LRESULT CALLBACK proc(HWND h,UINT m,WPARAM a,LPARAM b){
    if(taskbarCreated&&m==taskbarCreated){notify();return 0;}
    switch(m){
    case WM_LINES:{
        auto it=windows.find((HWND)a);
        if(it!=windows.end() && it->second->lines==(HWND)b && !IsIconic((HWND)a))
            LinesRefresh((HWND)a,(HWND)b,it->second->frame,options.outlines,false);
        return 0;}
    case WM_TIMER:
        if(a==5||a==6){KillTimer(h,a);enqueue();}
        else if(a==4){KillTimer(h,4);PostMessageW(h,WM_REFRESH,0,0);}
        else if(a==3){KillTimer(h,3);saveOptions();}
        else if(a==2){
            for(auto& [key,v]:windows)if(v->lines&&IsWindowVisible(key)&&!IsIconic(key))
                LinesRefresh(key,v->lines,v->frame,options.outlines,false);
        }else enqueue();
        return 0;
    case WM_REFRESH:{
        bool request=layoutDirty;layoutDirty=false;refreshQueued=false;
        refresh(request);return 0;}
    case WM_TRAY:
        if(b==WM_LBUTTONUP)PanelShow();
        if(b==WM_RBUTTONUP)popupMenu();return 0;
    case WM_DISPLAYCHANGE:case WM_SETTINGCHANGE:enqueue(true);return 0;
    case WM_HOTKEY:case WM_PANEL:PanelShow();return 0;
    case WM_ENABLEGX:options.enabled=1;SettingsChanged();return 0;
    case WM_ENDSESSION:if(!a)return 0;[[fallthrough]];
    case WM_QUITGX:case WM_CLOSE:
        running=false;saveOptions();windows.clear();PostQuitMessage(0);return 0;
    }
    return DefWindowProcW(h,m,a,b);
}
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,LPWSTR,int){
    inst=instance;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    wchar_t path[2048]={};GetModuleFileNameW(0,path,size(path));exe=path;
    bool quit=false,silent=false,standard=false,enable=false;
    int n=0;LPWSTR* args=CommandLineToArgvW(GetCommandLineW(),&n);
    for(int i=1;i<n;i++){
        wstring s=args[i];
        if(s==L"--guard"&&i+1<n)return guard(wcstoul(args[++i],0,10));
        if(s==L"--test"&&i+1<n){testPid=wcstoul(args[++i],0,10);diagnostics=true;}
        if(s==L"--exit")quit=true;
        if(s==L"--silent")silent=true;
        if(s==L"--standard")standard=true;
        if(s==L"--on")enable=true;
    }
    LocalFree(args);
    const wchar_t* cls=diagnostics?L"GXGlass.Test.6A64B4C0":kApp;
    wstring mutexName=wstring(L"Local\\")+cls;
    HANDLE mutex=CreateMutexW(nullptr,TRUE,mutexName.c_str());
    if(!mutex||GetLastError()==ERROR_ALREADY_EXISTS){
        // A second logon launch must not raise the settings panel.
        if(silent&&!quit&&!enable)return 0;
        HWND old=FindWindowW(cls,nullptr);
        if(old){AllowSetForegroundWindow(pidOf(old));PostMessageW(old,quit?WM_QUITGX:enable?WM_ENABLEGX:WM_PANEL,0,0);}
        return 0;
    }
    if(quit)return 0;
    if(diagnostics){
        settingsFile=exe.parent_path()/L"test.ini";
        logFile=_wfopen((exe.parent_path()/L"run.log").c_str(),L"w");
    }else{
        wchar_t appData[MAX_PATH]={};
        if(FAILED(SHGetFolderPathW(0,CSIDL_LOCAL_APPDATA,0,0,appData)))return 1;
        fs::path d=fs::path(appData)/L"GXGlass";CreateDirectoryW(d.c_str(),0);settingsFile=d/L"settings.ini";
    }
    loadOptions();if(enable)options.enabled=1;
    if(!startGuard()){MessageBoxW(0,L"Не удалось запустить защиту восстановления окна.",L"GX Glass",MB_OK|MB_ICONERROR);return 1;}
    CoInitializeEx(0,COINIT_APARTMENTTHREADED);
    ULONG_PTR token=0;Gdiplus::GdiplusStartupInput gdi;Gdiplus::GdiplusStartup(&token,&gdi,nullptr);
    if(!standard)dev.init();
    WNDCLASSW c={};c.hInstance=inst;c.lpszClassName=kLayer;c.lpfnWndProc=layerProc;RegisterClassW(&c);
    c.lpszClassName=cls;c.lpfnWndProc=proc;RegisterClassW(&c);
    service=CreateWindowExW(WS_EX_TOOLWINDOW,cls,L"GX Glass",WS_POPUP,0,0,0,0,0,0,inst,0);
    if(!service)return 1;
    taskbarCreated=RegisterWindowMessageW(L"TaskbarCreated");
    hotkey=RegisterHotKey(service,1,MOD_CONTROL|MOD_ALT|MOD_NOREPEAT,'G');
    notify();
    vector<HWINEVENTHOOK> hooks;
    for(auto event:{EVENT_SYSTEM_FOREGROUND,EVENT_SYSTEM_MOVESIZEEND,EVENT_SYSTEM_MINIMIZESTART,EVENT_SYSTEM_MINIMIZEEND,EVENT_OBJECT_DESTROY,EVENT_OBJECT_SHOW,EVENT_OBJECT_HIDE,EVENT_OBJECT_LOCATIONCHANGE,EVENT_OBJECT_NAMECHANGE,EVENT_OBJECT_REORDER,EVENT_OBJECT_SELECTION})
        hooks.push_back(SetWinEventHook(event,event,0,events,0,0,WINEVENT_OUTOFCONTEXT|WINEVENT_SKIPOWNPROCESS));
    SetTimer(service,1,950,nullptr);SetTimer(service,2,80,nullptr);
    if(!silent)PanelShow();
    refresh(true);
    trace("started PID %lu hotkey %d",GetCurrentProcessId(),hotkey);
    MSG msg;while(GetMessageW(&msg,0,0,0)>0){TranslateMessage(&msg);DispatchMessageW(&msg);}
    running=false;
    for(auto h:hooks)if(h)UnhookWinEvent(h);
    windows.clear();Quick::close();LinesDrop(nullptr);
    if(PanelHandle())DestroyWindow(PanelHandle());
    if(hotkey)UnregisterHotKey(service,1);
    Shell_NotifyIconW(NIM_DELETE,&nid);DestroyWindow(service);
    BlurFree(nullptr);dev.d3.Reset();dev.base.Reset();
    Gdiplus::GdiplusShutdown(token);CoUninitialize();
    if(logFile)fclose(logFile);
    ReleaseMutex(mutex);CloseHandle(mutex);return 0;
}
