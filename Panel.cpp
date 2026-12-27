#define NOMINMAX
#include "Panel.h"
#include <windowsx.h>
#include <objidl.h>
#include <gdiplus.h>
#include <dwmapi.h>
#include <string>
#include <algorithm>
#include <cmath>

namespace {
using namespace Gdiplus;
constexpr float W=458, H=612, x0=43,x1=415;
constexpr ARGB accent=0xffff2859, pink=0xffff688a, ink=0xfff6f5fb,
               text=0xffe6e5ed,muted=0xffaaa8ba, edge=0xff33313d;
constexpr wchar_t panelClass[]=L"GXGlass.Local.Panel";
HWND pane{};
ULONG_PTR gdi{};
std::wstring status=L"Поиск окон Opera GX";
float scale=1;
int hover=-1,press=-1,focus=0;
bool keyboard=false,tracking=false;
const Rect bounds[] = {
    {19,56,420,48}, {28,180,402,30}, {28,243,402,30},
    {28,306,402,30}, {28,369,402,30}, {24,429,410,50},
    {24,480,410,60}, {21,559,187,36}, {404,8,43,35}
};
int& slider(int i) {
    if(i==1)return options.transparency;
    if(i==2)return options.blur;
    if(i==3)return options.outlines;
    return options.sites;
}
bool isSlider(int i){return i>=1&&i<=4;}
void redraw(){if(pane)InvalidateRect(pane,nullptr,FALSE);}
void change(){redraw();SettingsChanged();}
void setSlider(int i,int n) {
    n=std::clamp(n,0,100);
    if(n!=slider(i)){slider(i)=n;change();}
}
int hit(int x,int y) {
    for(int i=0;i<9;i++) if(bounds[i].Contains(int(x/scale),int(y/scale)))return i;
    return -1;
}
void activate(int i){
    switch(i) {
    case 0: options.enabled=!options.enabled; break;
    case 5: options.start=!options.start;break;
    case 6: options.light=!options.light;break;
    case 7: options=Options{};break;
    case 8: SendMessage(pane,WM_CLOSE,0,0);return;
    default:return;
    }
    change();
}
void drag(int x){setSlider(press,int(std::lround((x/scale-x0)*100/(x1-x0))));}
void rounded(Graphics& g,REAL x,REAL y,REAL w,REAL h,REAL r,ARGB fill,ARGB border=0){
    GraphicsPath path;
    REAL d=r*2;
    path.AddArc(x,y,d,d,180.f,90.f);path.AddArc(x+w-d,y,d,d,270.f,90.f);
    path.AddArc(x+w-d,y+h-d,d,d,0.f,90.f);path.AddArc(x,y+h-d,d,d,90.f,90.f);
    path.CloseFigure();
    if(fill){SolidBrush b(fill);g.FillPath(&b,&path);}
    if(border){Pen p(border,1.f);g.DrawPath(&p,&path);}
}
void label(Graphics& g,const wchar_t* s,float x,float mid,float wide,float size,ARGB color,
           bool strong=false,StringAlignment align=StringAlignmentNear){
    Font f(strong?L"Segoe UI Semibold":L"Segoe UI",size,FontStyleRegular,UnitPixel);
    SolidBrush b(color);
    StringFormat fmt;
    fmt.SetFormatFlags(StringFormatFlagsNoWrap);
    fmt.SetAlignment(align);
    fmt.SetLineAlignment(StringAlignmentCenter);
    fmt.SetTrimming(StringTrimmingEllipsisCharacter);
    g.DrawString(s,-1,&f,RectF(x,mid-size,wide,2*size),&fmt,&b);
}
void toggle(Graphics& g,int id,float cx,float cy,float radius,bool on){
    bool hot=hover==id;
    rounded(g,cx-radius*1.86f,cy-radius,3.72f*radius,2.f*radius,radius,
            on?(hot?0xffff4672:accent):(hot?0xff676376:0xff484654));
    SolidBrush b(ink);
    g.FillEllipse(&b,cx+(on?1:-1)*radius*.86f-radius+3,cy-radius+3,2*radius-6,2*radius-6);
}
void paintPanel(Graphics& g){
    g.Clear(Color(0xff111017));g.ScaleTransform(scale,scale);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
    g.SetPixelOffsetMode(PixelOffsetModeHalf);
    // Stacked facets in the title bar.
    for(int i=2;i>=0;--i){
        float y=21.f+i*5.f;
        PointF p[]={{23,y},{35,y-6},{47,y},{35,y+6}};
        SolidBrush b(i==0?accent:(i==1?0xffb12153:0xff6c1a41));g.FillPolygon(&b,p,4);
    }
    label(g,L"GX GLASS",53,26,110,14,ink,true);
    if(hover==8)rounded(g,407,10,37,31,6,0xffa41b40);
    Pen close(hover==8?ink:muted,1.5f);
    g.DrawLine(&close,420,20,431,31);g.DrawLine(&close,431,20,420,31);
    Pen rule(edge,1.f);g.DrawLine(&rule,0,51,458,51);
    label(g,L"Прозрачный режим",21,81,350,25,ink,true);
    toggle(g,0,408,82,13,options.enabled);
    label(g,status.c_str(),23,114,413,13,muted);
    rounded(g,21,145,416,267,13,0xff1d1b25,edge);
    const wchar_t* names[]={L"Прозрачность",L"Размытие",L"Контуры элементов",L"Прозрачность содержимого сайтов"};
    for(int i=1;i<=4;++i){
        int n=slider(i);
        float y=195.f+(i-1)*63.f;
        bool active=hover==i||press==i||(keyboard&&i==focus);
        if(active)rounded(g,27,y-43,404,58,8,0xff24222e);
        label(g,names[i-1],38,y-26,310,15,text,true);
        wchar_t value[32];swprintf(value,32,L"%d%%",n);
        label(g,value,348,y-26,71,15,n?pink:muted,true,StringAlignmentFar);
        float x=x0+(x1-x0)*n/100;
        rounded(g,x0-2,y-2,x1-x0+4,4,2,0xff494654);
        if(n)rounded(g,x0-2,y-2,x-x0+4,4,2,accent);
        SolidBrush halo(0x54ff3868),body(accent),tip(ink);
        if(active)g.FillEllipse(&halo,x-11,y-11,22.f,22.f);
        g.FillEllipse(&body,x-7,y-7,14.f,14.f);g.FillEllipse(&tip,x-4,y-4,8.f,8.f);
    }
    rounded(g,21,428,416,113,13,0xff1d1b25,edge);
    g.DrawLine(&rule,39,480,419,480);
    label(g,L"Прозрачная новая вкладка",38,453,320,15,text,true);
    toggle(g,5,398,454,11,options.start);
    label(g,L"Светлая тема GX",38,498,320,15,text,true);
    label(g,L"Коррекция контраста текста и значков",38,519,335,13,muted);
    toggle(g,6,398,510,11,options.light);
    rounded(g,21,559,187,36,8,press==7?0xff461a2f:hover==7?0xff30202e:0xff201e29,
            hover==7?accent:0xff494655);
    label(g,L"Сбросить настройки",21,576,187,14,ink,true,StringAlignmentCenter);
    label(g,L"Открыть панель",213,576,108,12,muted,false,StringAlignmentFar);
    rounded(g,328,564,109,26,6,0xff1b1922,edge);
    label(g,L"Ctrl + Alt + G",328,576,109,13,text,true,StringAlignmentCenter);
    if(keyboard){
        auto r=bounds[focus];
        if(isSlider(focus)){r.Y-=28;r.Height+=28;}
        rounded(g,float(r.X),float(r.Y),float(r.Width),float(r.Height),7,0,pink);
    }
}
void place(HWND h,HMONITOR m,UINT dpi,const RECT* suggested=nullptr){
    MONITORINFO mi{sizeof(mi)};GetMonitorInfo(m,&mi);RECT a=mi.rcWork;
    LONG aw=a.right-a.left,ah=a.bottom-a.top;
    scale=std::min({dpi/96.f,(aw-16.f)/W,(ah-16.f)/H});
    LONG width=LONG(std::lround(W*scale)),height=LONG(std::lround(H*scale));
    LONG x=suggested?suggested->left:a.left+(aw-width)/2;
    LONG y=suggested?suggested->top:a.top+(ah-height)/2;
    SetWindowPos(h,nullptr,std::clamp(x,a.left,a.right-width),std::clamp(y,a.top,a.bottom-height),
                 width,height,SWP_NOACTIVATE|SWP_NOZORDER);
    InvalidateRect(h,nullptr,FALSE);
}
void key(WPARAM k){
    keyboard=true;
    if(k==VK_ESCAPE){SendMessage(pane,WM_CLOSE,0,0);return;}
    if(k==VK_TAB)focus=(focus+(GetKeyState(VK_SHIFT)<0?8:1))%9;
    if(k==VK_SPACE||k==VK_RETURN)activate(focus);
    if(isSlider(focus)){
        int v=slider(focus),step=GetKeyState(VK_SHIFT)<0?10:1;
        switch(k){
        case VK_LEFT:case VK_DOWN:v-=step;break;
        case VK_RIGHT:case VK_UP:v+=step;break;
        case VK_PRIOR:v+=10;break;
        case VK_NEXT:v-=10;break;
        case VK_HOME:v=0;break;
        case VK_END:v=100;break;
        }
        setSlider(focus,v);
    }
    redraw();
}
LRESULT CALLBACK proc(HWND h,UINT m,WPARAM wp,LPARAM lp) {
    int x=GET_X_LPARAM(lp),y=GET_Y_LPARAM(lp);
    switch(m){
    case WM_ERASEBKGND:return 1;
    case WM_PAINT:{
        PAINTSTRUCT ps;auto out=BeginPaint(h,&ps);RECT r;GetClientRect(h,&r);
        HDC dc=CreateCompatibleDC(out);auto bm=CreateCompatibleBitmap(out,r.right,r.bottom);
        auto prev=SelectObject(dc,bm);
        {Graphics g(dc);paintPanel(g);}
        BitBlt(out,0,0,r.right,r.bottom,dc,0,0,SRCCOPY);
        SelectObject(dc,prev);DeleteObject(bm);DeleteDC(dc);EndPaint(h,&ps);return 0;}
    case WM_NCHITTEST:{
        POINT p{x,y};ScreenToClient(h,&p);
        if(p.y<51*scale&&p.x<402*scale)return HTCAPTION;
        return HTCLIENT;}
    case WM_SETCURSOR:
        if(LOWORD(lp)==HTCLIENT){SetCursor(LoadCursor(nullptr,hover<0?IDC_ARROW:IDC_HAND));return TRUE;}
        break;
    case WM_MOUSEMOVE:{
        if(!tracking){TRACKMOUSEEVENT t{sizeof(t),TME_LEAVE,h,0};tracking=TrackMouseEvent(&t);}
        int i=hit(x,y);
        if(i!=hover){hover=i;redraw();}
        if(isSlider(press))drag(x);
        return 0;}
    case WM_MOUSELEAVE:tracking=false;hover=-1;redraw();return 0;
    case WM_LBUTTONDOWN:
        keyboard=false;
        if((press=hit(x,y))>=0){
            focus=press;
            SetFocus(h);SetCapture(h);
            if(isSlider(press))drag(x);
        }
        redraw();return 0;
    case WM_LBUTTONUP:{
        int old=press;press=-1;
        if(GetCapture()==h)ReleaseCapture();
        if(old>=0&&old==hit(x,y))activate(old);
        redraw();return 0;}
    case WM_CAPTURECHANGED:press=-1;redraw();return 0;
    case WM_MOUSEWHEEL:{
        POINT p{x,y};ScreenToClient(h,&p);int i=hit(p.x,p.y);
        if(isSlider(i))setSlider(i,slider(i)+GET_WHEEL_DELTA_WPARAM(wp)/WHEEL_DELTA);
        return 0;}
    case WM_KEYDOWN:
        if((lp&(1LL<<30))&&(wp==VK_RETURN||wp==VK_SPACE))return 0;
        key(wp);return 0;
    case WM_CHAR:return 0;
    case WM_DPICHANGED:{
        RECT r=*(RECT*)lp;place(h,MonitorFromRect(&r,MONITOR_DEFAULTTONEAREST),HIWORD(wp),&r);return 0;}
    case WM_DISPLAYCHANGE:{
        RECT r;GetWindowRect(h,&r);place(h,MonitorFromWindow(h,MONITOR_DEFAULTTONEAREST),GetDpiForWindow(h),&r);return 0;}
    case WM_CLOSE:
        if(GetCapture()==h)ReleaseCapture();
        ShowWindow(h,SW_HIDE);return 0;
    case WM_NCDESTROY:
        pane=nullptr;
        if(gdi){GdiplusShutdown(gdi);gdi=0;}
        break;
    }
    return DefWindowProc(h,m,wp,lp);
}
}
HWND PanelHandle(){return pane;}
void PanelStatus(const wchar_t* s){
    if(s&&status!=s){status=s;if(IsWindowVisible(pane))redraw();}
}
void PanelShow(){
    if(!pane){
        auto instance=GetModuleHandle(nullptr);
        GdiplusStartupInput input;
        if(GdiplusStartup(&gdi,&input,nullptr)!=Ok)return;
        WNDCLASS wc{};wc.hInstance=instance;wc.lpfnWndProc=proc;wc.lpszClassName=panelClass;
        wc.hCursor=LoadCursor(nullptr,IDC_ARROW);
        wc.hIcon=LoadIcon(instance,MAKEINTRESOURCE(1));RegisterClass(&wc);
        POINT p;GetCursorPos(&p);
        pane=CreateWindowEx(WS_EX_APPWINDOW,panelClass,L"Прозрачный режим · GX Glass",
                            WS_POPUP|WS_SYSMENU,p.x,p.y,1,1,nullptr,nullptr,instance,nullptr);
        if(!pane){if(gdi){GdiplusShutdown(gdi);gdi=0;}return;}
        DWORD corner=2,dark=1;
        DwmSetWindowAttribute(pane,33,&corner,sizeof(corner));
        DwmSetWindowAttribute(pane,20,&dark,sizeof(dark));
        place(pane,MonitorFromPoint(p,MONITOR_DEFAULTTONEAREST),GetDpiForWindow(pane));
    }
    if(!IsWindowVisible(pane)){focus=0;keyboard=false;hover=-1;}
    ShowWindow(pane,IsIconic(pane)?SW_RESTORE:SW_SHOW);
    SetForegroundWindow(pane);redraw();
}
