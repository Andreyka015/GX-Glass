// Windows 11 glass underlay. All calls are made on the main STA message thread.
// The only window operated on here is one created by this process.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <unknwn.h>
#include <dwmapi.h>
#include <dispatcherqueue.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Graphics.Effects.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.Composition.h>
#include <winrt/Windows.UI.Composition.Desktop.h>
#include <algorithm>
#include <map>
#include <memory>

// ABI declarations for the two Windows SDK interfaces missing from MinGW's
// windows.ui.composition.interop.h and windows.graphics.effects.interop.h.
struct GlassDesktopInterop : ::IUnknown {
    virtual HRESULT STDMETHODCALLTYPE CreateDesktopWindowTarget(HWND, BOOL, void**) = 0;
    virtual HRESULT STDMETHODCALLTYPE EnsureOnThread(DWORD) = 0;
};
struct GlassEffectInterop : ::IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetEffectId(GUID*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetNamedPropertyMapping(LPCWSTR, UINT*, UINT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetPropertyCount(UINT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetProperty(UINT, void**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetSource(UINT, void**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetSourceCount(UINT*) = 0;
};
namespace winrt::impl {
    template<> inline constexpr guid guid_v<GlassDesktopInterop>{
        0x29e691fa,0x4567,0x4dca,{0xb3,0x19,0xd0,0xf2,0x07,0xeb,0x68,0x07}};
    template<> inline constexpr guid guid_v<GlassEffectInterop>{
        0x2fc57384,0xa068,0x44d7,{0xa3,0x31,0x30,0x98,0x2f,0xcf,0x71,0x77}};
}

namespace {
using namespace winrt;
using namespace winrt::Windows::Graphics::Effects;
using namespace winrt::Windows::UI::Composition;
using namespace winrt::Windows::UI::Composition::Desktop;
using winrt::Windows::Foundation::IPropertyValue;
using winrt::Windows::Foundation::PropertyValue;
using winrt::Windows::System::DispatcherQueueController;

// A description for the system D2D Gaussian blur. No Win2D DLL and no
// application-side capture, texture copies or rendered frame loop.
struct GlassGaussian : implements<GlassGaussian, IGraphicsEffect,
                                          IGraphicsEffectSource, GlassEffectInterop> {
    hstring name{L"Frost"};
    IGraphicsEffectSource source{CompositionEffectSourceParameter(L"Host")};
    hstring Name() const { return name; }
    void Name(hstring const& value) { name = value; }
    HRESULT STDMETHODCALLTYPE GetEffectId(GUID* id) noexcept override {
        *id = {0x1feb6d69,0x2fe6,0x4ac9,{0x8c,0x58,0x1d,0x7f,0x93,0xe7,0xa6,0xa5}};
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetNamedPropertyMapping(LPCWSTR key, UINT* which, UINT* mapping) noexcept override {
        if (!key || _wcsicmp(key,L"Sigma") != 0) return E_INVALIDARG;
        *which = 0; *mapping = 1; // D2D1 standard deviation, direct mapping
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPropertyCount(UINT* count) noexcept override {
        *count = 3; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetProperty(UINT i, void** value) noexcept override try {
        *value = nullptr;
        if (i > 2) return E_INVALIDARG;
        // Standard deviation, balanced optimization, hard (mirrored) border.
        auto property = i == 0 ? PropertyValue::CreateSingle(1.0f) : PropertyValue::CreateUInt32(1u);
        *value = detach_abi(property.as<IPropertyValue>());
        return S_OK;
    } catch (...) { return to_hresult(); }
    HRESULT STDMETHODCALLTYPE GetSource(UINT i, void** value) noexcept override {
        *value = nullptr;
        if (i != 0) return E_INVALIDARG;
        copy_to_abi(source, *value); return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetSourceCount(UINT* count) noexcept override {
        *count = 1; return S_OK;
    }
};

struct Underlay {
    DesktopWindowTarget target{nullptr};
    SpriteVisual sprite{nullptr};
    CompositionEffectBrush effect{nullptr};
    int width{}, height{}, amount{-1};
    void update(int w, int h, int level) {
        if (w != width || h != height) {
            sprite.Size({float(w), float(h)});
            width = w; height = h;
        }
        if (amount != level) {
            // HostBackdropBrush may already include a system blur. Fade from
            // the original background at low levels, then increase sigma.
            float sigma = 0.0036f * level * level;
            effect.Properties().InsertScalar(L"Frost.Sigma", sigma);
            sprite.Opacity(std::min(level / 42.0f, 1.0f));
            amount = level;
        }
    }
    ~Underlay() {
        try { if (target) { target.Root(nullptr); target.Close(); } } catch (...) {}
    }
};

struct GlassRuntime {
    DispatcherQueueController queue{nullptr};
    Compositor compositor{nullptr};
    CompositionEffectFactory factory{nullptr};
    std::map<HWND, Underlay> views;

    void initialize() {
        if (!queue && !winrt::Windows::System::DispatcherQueue::GetForCurrentThread()) {
            DispatcherQueueOptions options{sizeof(DispatcherQueueOptions), DQTYPE_THREAD_CURRENT, DQTAT_COM_NONE};
            check_hresult(CreateDispatcherQueueController(options,
                reinterpret_cast<PDISPATCHERQUEUECONTROLLER*>(put_abi(queue))));
        }
        if (!compositor) compositor = Compositor();
        if (!factory)
            factory = compositor.CreateEffectFactory(make<GlassGaussian>(), {L"Frost.Sigma"});
    }

    void attach(HWND hwnd, Underlay& view) {
        BOOL enabled = TRUE;
        check_hresult(DwmSetWindowAttribute(hwnd, 17, &enabled, sizeof(enabled))); // DWMWA_USE_HOSTBACKDROPBRUSH
        check_hresult(compositor.as<GlassDesktopInterop>()->CreateDesktopWindowTarget(
            hwnd, FALSE, put_abi(view.target)));
        view.effect = factory.CreateBrush();
        view.effect.SetSourceParameter(L"Host", compositor.CreateHostBackdropBrush());
        view.sprite = compositor.CreateSpriteVisual();
        view.sprite.Brush(view.effect);
        view.target.Root(view.sprite);
    }
    ~GlassRuntime() {
        views.clear();
        factory = nullptr;
        try { if (compositor) compositor.Close(); } catch (...) {}
        compositor = nullptr;
        try { if (queue) queue.ShutdownQueueAsync(); } catch (...) {}
    }
};

std::unique_ptr<GlassRuntime> runtime;
}

// Invoke with a null handle for final shutdown before CoUninitialize.
extern "C" void BlurFree(HWND hwnd) {
    if (!runtime) return;
    if (!hwnd) { runtime.reset(); return; }
    runtime->views.erase(hwnd);
}

extern "C" int BlurSet(HWND hwnd, int w, int h, int amount) {
    if (!hwnd || GetWindowThreadProcessId(hwnd, nullptr) != GetCurrentThreadId()) return E_INVALIDARG;
    if (w <= 0 || h <= 0 || amount <= 0) { BlurFree(hwnd); return S_OK; }
    try {
        if (!runtime) runtime = std::make_unique<GlassRuntime>();
        runtime->initialize();
        auto [it, created] = runtime->views.try_emplace(hwnd);
        if (created) runtime->attach(hwnd, it->second);
        it->second.update(w, h, std::min(amount, 100));
        return S_OK;
    } catch (...) {
        auto result = winrt::to_hresult();
        BlurFree(hwnd);
        return result;
    }
}
