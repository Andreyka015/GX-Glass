#pragma once
// Companion shortcut next to the standard GX "Easy setup" panel.
// The popup itself belongs to Opera. Nothing is placed over its controls.
namespace Quick {
using namespace Gdiplus;
HWND button=nullptr;
bool over=false;
HWND anchor=nullptr;
constexpr auto caption=L"Прозрачный режим";
LRESULT CALLBACK proc(HWND h,UINT m,WPARAM a,LPARAM b){
    switch(m){
    case WM_MOUSEACTIVATE:return MA_NOACTIVATE;
    case WM_ERASEBKGND:return 1;
    case WM_MOUSEMOVE:
        if(!over){
            over=true;TRACKMOUSEEVENT t={sizeof(t),TME_LEAVE,h,0};
            TrackMouseEvent(&t);InvalidateRect(h,nullptr,FALSE);
        }
        return 0;
    case WM_MOUSELEAVE:over=false;InvalidateRect(h,nullptr,FALSE);return 0;
    case WM_LBUTTONDOWN:
        ShowWindow(h,SW_HIDE);PanelShow();return 0;
    case WM_PAINT:{
        PAINTSTRUCT ps;auto dc=BeginPaint(h,&ps);
        RECT r;GetClientRect(h,&r);
        {
            Graphics g(dc);
            g.SetSmoothingMode(SmoothingModeAntiAlias);
            g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
            float k=float(Width(r))/205.f;
            g.ScaleTransform(k,k);
            g.Clear(over?Color(50,27,45):Color(21,19,29));
            Pen line(over?Color(255,66,119):Color(128,70,97),1.2f);
            g.DrawRectangle(&line,0.6f,0.6f,203.5f,37.5f);
            for(int i=2;i>=0;i--){
                float cy=15+4*i;
                PointF p[]={{11,cy},{21,cy-5},{31,cy},{21,cy+5}};
                SolidBrush brush(i==0?Color(255,40,89):i==1?Color(196,33,83):Color(119,28,69));
                g.FillPolygon(&brush,p,4);
            }
            Font font(L"Segoe UI",13.f,FontStyleBold,UnitPixel);
            StringFormat f;f.SetLineAlignment(StringAlignmentCenter);
            SolidBrush fg(Color(251,247,254));
            g.DrawString(caption,-1,&font,RectF(36,0,151,38),&f,&fg);
            Pen white(Color(241,209,221),1.4f);
            g.DrawLine(&white,187,15,191,19);g.DrawLine(&white,191,19,187,23);
        }
        EndPaint(h,&ps);return 0;
    }}
    return DefWindowProcW(h,m,a,b);
}
bool matches(HWND h,RECT f){
    HWND owner=GetWindow(h,GW_OWNER);
    if(!owner||!shown(owner)||!hasClass(owner,L"Chrome_WidgetWin_1")||pidOf(owner)!=pidOf(h))return false;
    HWND fg=GetForegroundWindow();
    if(fg!=owner&&fg!=h)return false;
    auto frame=bounds(owner),page=viewBounds(owner,frame);
    if(IsRectEmpty(&page))return false;
    int d=GetDpiForWindow(h);
    int w=MulDiv(Width(f),96,d);
    return w>=532&&w<=545&&abs(f.right-frame.right)<MulDiv(14,d,96)&&
        abs(f.top-frame.top-page.top)<MulDiv(10,d,96)&&
        abs(Height(page)-Height(f))<MulDiv(14,d,96);
}
void show(HWND popup){
    if(!popup){
        if(button&&IsWindowVisible(button))ShowWindow(button,SW_HIDE);
        anchor=nullptr;return;
    }
    if(!button){
        WNDCLASSW c={};c.lpfnWndProc=proc;c.hInstance=inst;c.lpszClassName=L"GXGlass.Shortcut.6A64B4C0";
        c.hCursor=LoadCursorW(nullptr,IDC_HAND);RegisterClassW(&c);
        button=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE,c.lpszClassName,caption,WS_POPUP,0,0,1,1,0,0,inst,0);
        DWORD corner=3;DwmSetWindowAttribute(button,33,&corner,sizeof corner);
    }
    RECT p=bounds(popup),owner=bounds(GetWindow(popup,GW_OWNER));
    int dpi=GetDpiForWindow(popup),gap=MulDiv(9,dpi,96),w=MulDiv(205,dpi,96),h=MulDiv(39,dpi,96);
    int x=p.left-gap-w,y=p.top+gap;
    if(x<owner.left){show(nullptr);return;}
    RECT dest={x,y,x+w,y+h};
    place(button,popup,dest,true);
    anchor=popup;
}
void close(){if(button)DestroyWindow(button);button=nullptr;anchor=nullptr;}
}
