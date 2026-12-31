#pragma once
#include <windows.h>
#include <dwmapi.h>
#include <dcomp.h>
#include <d2d1_1.h>
#include <d2d1effects.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <array>
#include <memory>
#include <vector>
#include <string>
using Microsoft::WRL::ComPtr;

inline int Width(RECT r){return int(r.right-r.left);}
inline int Height(RECT r){return int(r.bottom-r.top);}
inline int Width(SIZE sz){return sz.cx;}
inline int Height(SIZE sz){return sz.cy;}
extern "C" int BlurSet(HWND,int,int,int);
extern "C" void BlurFree(HWND);
extern bool diagnostics;
void trace(const char*,...);

// This undocumented, version-sensitive entry point allows the compositor to
// apply a color matrix directly to the live UI. The regular thumbnail API
// handles other builds. No code ever runs in the source process.
// ABI reference: https://blog.adeltax.com/dwm-thumbnails-but-with-idcompositionvisual/
using SharedThumbnail=HRESULT(WINAPI*)(HWND,HWND,DWORD,DWM_THUMBNAIL_PROPERTIES*,void*,void**,HTHUMBNAIL*);
struct Device {
    ComPtr<IDCompositionDesktopDevice> base;
    ComPtr<IDCompositionDevice3> d3;
    SharedThumbnail shared=nullptr;
    void init(){
        DWORD build=0; OSVERSIONINFOW info={sizeof(info)};
        auto readVersion=(LONG(WINAPI*)(OSVERSIONINFOW*))GetProcAddress(GetModuleHandle(L"ntdll.dll"),"RtlGetVersion");
        if(readVersion&&readVersion(&info)==0) build=info.dwBuildNumber;
        if(build!=26100 && build!=26200)return;
        auto create=(HRESULT(WINAPI*)(IUnknown*,REFIID,void**))GetProcAddress(LoadLibraryExW(L"dcomp.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32),"DCompositionCreateDevice3");
        if(!create||FAILED(create(nullptr,IID_PPV_ARGS(&base)))||FAILED(base.As(&d3)))return;
        shared=(SharedThumbnail)GetProcAddress(GetModuleHandle(L"dwmapi.dll"),MAKEINTRESOURCEA(147));
    }
} dev;
struct Segment {
    HTHUMBNAIL id=nullptr;
    ComPtr<IDCompositionVisual> source;
    ComPtr<IDCompositionVisual2> region;
    ComPtr<IDCompositionColorMatrixEffect> mat;
    RECT rect{};
    int type=-1;
    float amount=-9.f; bool lite=false;
    void release(){
        if(id)DwmUnregisterThumbnail(id);
        id=nullptr;mat.Reset();source.Reset();region.Reset();type=-1;amount=-9.f;
    }
    ~Segment(){release();}
};

struct Layers {
    ComPtr<IDCompositionTarget> target;
    ComPtr<IDCompositionVisual2> root;
    std::array<Segment,5> strips;
    bool useMatrix=false, fallback=false;
    int dx=0,dy=0;
    void clear(){
        if(root)root->RemoveAllVisuals();
        for(auto& s:strips)s.release();
        if(target)target->SetRoot(nullptr);
        root.Reset();target.Reset();
        if(useMatrix)dev.base->Commit();
        useMatrix=false;
    }
    ~Layers(){clear();}
    bool prepare(HWND out){
        if(useMatrix||fallback)return true;
        if(!dev.shared){fallback=true;return true;}
        if(FAILED(dev.base->CreateTargetForHwnd(out,TRUE,&target))||
           FAILED(dev.base->CreateVisual(&root))||FAILED(target->SetRoot(root.Get()))){trace("failed line %d",__LINE__);return false;}
        useMatrix=true;return true;
    }
    // Only the desktop compositor sees pixels. The helper specifies
    // rectangles and transfer coefficients, never reading browser images.
    bool strip(HWND out,HWND opera,int i,RECT r,int type,float protect,bool light){
        Segment& s=strips[i];
        if(Width(r)<1||Height(r)<1||(type==1&&protect<.001f&&(Width(r)<5||Height(r)<5))||(type==0&&protect<.001f)||(!useMatrix&&protect<.001f)){
            if(s.region)root->RemoveVisual(s.region.Get());
            s.release();return true;
        }
        bool changed=!EqualRect(&r,&s.rect);
        // The thumbnail belongs to the browser HWND, not the current tab.
        // A Speed Dial -> website transition only changes the color matrix.
        bool fresh=!s.id||s.type<0||(useMatrix&&changed);
        if(!changed&&!fresh&&s.type==type&&s.lite==light&&std::abs(s.amount-protect)<.0001f)return true;
        if(fresh){
            if(s.region)root->RemoveVisual(s.region.Get());
            s.release();
        }
        DWM_THUMBNAIL_PROPERTIES p={};
        p.dwFlags=DWM_TNP_RECTDESTINATION|DWM_TNP_RECTSOURCE|DWM_TNP_OPACITY|DWM_TNP_VISIBLE|DWM_TNP_SOURCECLIENTAREAONLY;
        p.rcDestination=p.rcSource=r;OffsetRect(&p.rcSource,dx,dy);p.fVisible=TRUE;
        p.opacity=(BYTE)std::lround(255*(useMatrix?1.f:protect));
        if(!useMatrix){
            if(!s.id&&FAILED(DwmRegisterThumbnail(out,opera,&s.id))){trace("failed line %d",__LINE__);return false;}
            if(FAILED(DwmUpdateThumbnailProperties(s.id,&p))){trace("failed line %d",__LINE__);return false;}
        }else{
            if(!s.id){
                auto fp=p;fp.rcDestination={0,0,Width(r),Height(r)};
                HRESULT hr=dev.shared(out,opera,2,&fp,dev.base.Get(),(void**)s.source.GetAddressOf(),&s.id);
                trace("shared %d %lx",i,hr);
                if(FAILED(hr)||
                    !s.source||FAILED(dev.base->CreateVisual(&s.region))||
                    FAILED(s.region->AddVisual(s.source.Get(),FALSE,nullptr))||
                    FAILED(root->AddVisual(s.region.Get(),TRUE,nullptr))){trace("failed line %d",__LINE__);return false;}
            }
            if(fresh||changed){
                if(FAILED(s.region->SetOffsetX(float(r.left)))||FAILED(s.region->SetOffsetY(float(r.top))))return false;
                D2D_RECT_F clip={0,0,float(Width(r)),float(Height(r))};
                if(FAILED(s.region->SetClip(clip))){trace("failed line %d",__LINE__);return false;}
            }
            if(type!=0||protect<.99999f||s.mat){
                if(!s.mat){
                    if(FAILED(dev.d3->CreateColorMatrixEffect(&s.mat))||
                       FAILED(s.mat->SetAlphaMode(D2D1_COLORMATRIX_ALPHA_MODE_PREMULTIPLIED))||
                       FAILED(s.mat->SetClampOutput(TRUE))||FAILED(s.region->SetEffect(s.mat.Get()))){trace("failed line %d",__LINE__);return false;}
                }
                // Alpha of the underlay: compensate the uniform alpha applied
                // to the real, interactive window. On UI strips restore opaque
                // foreground details via a clamped, luminance-dependent ramp.
                float g=(1.f-protect)*(type==1?1.f:type==2?.85f:0.f);
                float c=type==2?3.1f:1.04f;
                float k=(light?-1.f:1.f)*g*c;
                float bias=protect+g*(light?c*3.f:0.f)-g*(type==2?7.1f:.42f);
                D2D1_MATRIX_5X4_F x={};
                x._11=x._22=x._33=1.f;x._14=x._24=x._34=k;x._54=bias;
                if(FAILED(s.mat->SetMatrix(x))){trace("failed line %d",__LINE__);return false;}
            }
        }
        s.amount=protect;s.lite=light;s.rect=r;s.type=type;
        return true;
    }
    bool compose(HWND out,HWND opera,RECT frame,RECT page,bool newTab,bool light,int ui,int site,float transmission,bool popup){
        int w=Width(frame),h=Height(frame);
        if(!prepare(out)){trace("failed line %d",__LINE__);return false;}
        // A maximized Chromium frame may have invisible resize borders.
        RECT raw={};
        GetWindowRect(opera,&raw);
        // Both thumbnail source coordinate systems include invisible resize
        // borders even when the public thumbnail size reports only DWM bounds.
        int x=frame.left-raw.left;
        int y=frame.top-raw.top;
        if(x!=dx||y!=dy){dx=x;dy=y;for(auto& s:strips)s.type=-1;}
        trace("frame %dx%d pad %d,%d page %ld,%ld-%ld,%ld T%d S%d start%d popup%d matrix%d",w,h,dx,dy,page.left,page.top,page.right,page.bottom,ui,site,newTab,popup,useMatrix);
        float a=ui>=site?0.f:std::clamp(1.f-ui*.01f/transmission,0.f,1.f);
        float b=site>=ui?0.f:std::clamp(1.f-site*.01f/transmission,0.f,1.f);
        RECT rects[]={{0,0,w,page.top},{0,page.top,page.left,page.bottom},{page.right,page.top,w,page.bottom},{0,page.bottom,w,h},page};
        for(int i=0;i<5;i++){
            int kind=i==4?(newTab?2:0):1;
            if(!strip(out,opera,i,rects[i],kind,i==4?b:a,light)){trace("failed line %d",__LINE__);return false;}
        }
        if(useMatrix){auto hr=dev.base->Commit(); if(FAILED(hr)){trace("commit %x",hr);return false;}} return true;
    }
    bool update(HWND out,HWND opera,RECT frame,RECT page,bool newTab,bool light,int ui,int site,float transmission,bool popup){
        if(compose(out,opera,frame,page,newTab,light,ui,site,transmission,popup))return true;
        if(fallback){trace("failed line %d",__LINE__);return false;}
        clear();fallback=true;
        trace("standard DWM fallback");
        return compose(out,opera,frame,page,newTab,light,ui,site,transmission,popup);
    }
};
