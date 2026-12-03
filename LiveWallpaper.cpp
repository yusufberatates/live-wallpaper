// LiveWallpaper - a tiny native video wallpaper for Windows 10/11.
//
// Plays a looping, muted video behind the desktop icons. Frames are decoded on
// the GPU into a small ring buffer and shown in step with the display's
// refresh, so the jump from the last frame back to the first is seamless.
// It pauses itself when a maximized/fullscreen app covers the screen, the PC
// is locked or the display is off, so it costs ~0% CPU/GPU while you're
// working or gaming. Videos bigger than the screen (e.g. 4K on a 1080p
// display) are converted once to screen size and cached, cutting RAM ~4x.
//
// Build: run build.bat (needs Visual Studio Build Tools with C++).

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include <commdlg.h>
#include <wtsapi32.h>
#include <d3d11_4.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>
#include <stdio.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <string>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "wtsapi32.lib")
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mf.lib")
#pragma comment(lib, "mfuuid.lib")

using Microsoft::WRL::ComPtr;

static const wchar_t* kAppName    = L"LiveWallpaper";
static const wchar_t* kCtrlClass  = L"LiveWallpaperCtrl";
static const wchar_t* kVideoClass = L"LiveWallpaperVideo";
static const wchar_t* kRegKey     = L"Software\\LiveWallpaper";
static const wchar_t* kRunKey     = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
// GUID_CONSOLE_DISPLAY_STATE: the monitor turned off / on / dimmed.
static const GUID kDisplayState = { 0x6fe69556, 0x704a, 0x47a0, { 0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47 } };

enum : UINT { WM_TRAY = WM_APP + 1, WM_REATTACH, WM_TRANSCODED, WM_PLAYER };
enum : UINT { ID_CHOOSE = 100, ID_PAUSE, ID_AUTOPAUSE, ID_STARTUP, ID_EXIT };
enum : UINT_PTR { TIMER_WATCH = 1, TIMER_RESTART, TIMER_DISPLAY };

#ifdef LW_TRACE   // build with /DLW_TRACE to log playback timing to %TEMP%\LiveWallpaper.log
#include <stdarg.h>
#include <share.h>
static void Trace(const char* fmt, ...) {
    static FILE* f = [] {
        wchar_t p[MAX_PATH]; GetTempPathW(MAX_PATH, p); wcscat_s(p, L"LiveWallpaper.log");
        return _wfsopen(p, L"w", _SH_DENYWR);       // others may read it while we run
    }();
    static LONGLONG freq = [] { LARGE_INTEGER q; QueryPerformanceFrequency(&q); return q.QuadPart; }();
    if (!f) return;
    LARGE_INTEGER t; QueryPerformanceCounter(&t);
    va_list a; va_start(a, fmt);
    _lock_file(f);
    fprintf(f, "%10.3f ", t.QuadPart * 1000.0 / freq); vfprintf(f, fmt, a); fputc('\n', f); fflush(f);
    _unlock_file(f);
    va_end(a);
}
#define TRACE(...) Trace(__VA_ARGS__)
#else
#define TRACE(...) ((void)0)
#endif

class Player;
static HINSTANCE         g_inst;
static HWND              g_ctrl;          // hidden window: tray icon, timers, broadcasts
static HWND              g_video;         // video surface embedded in the desktop
static HWND              g_host;          // desktop window we are parented to
static Player*           g_player;
static WORD              g_playerId;      // tells the current player's events from stale ones
static SIZE              g_videoSize;     // of the file being played
static std::wstring      g_path;          // video the user picked
static std::wstring      g_playPath;      // file actually playing (may be a converted copy)
static bool              g_optimizing;    // background conversion running
static bool              g_needsConvert;  // the GPU can't decode g_path as it is
static bool              g_copyFailed;    // a converted copy of g_path didn't play: don't make another
static bool              g_userPaused, g_autoPaused, g_locked, g_displayOff;
static bool              g_pausedNow;
static bool              g_autoPause = true;
static UINT              WM_TASKBARCREATED;

static void StartWallpaper();
static void SetTrayTip(const wchar_t* tip);

// ---------------------------------------------------------------- settings --

static std::wstring RegGetString(HKEY root, const wchar_t* key, const wchar_t* name) {
    wchar_t buf[2048]; DWORD size = sizeof(buf);
    if (RegGetValueW(root, key, name, RRF_RT_REG_SZ, nullptr, buf, &size) == ERROR_SUCCESS) return buf;
    return L"";
}
static void RegSetString(HKEY root, const wchar_t* key, const wchar_t* name, const std::wstring& v) {
    RegSetKeyValueW(root, key, name, REG_SZ, v.c_str(), (DWORD)((v.size() + 1) * sizeof(wchar_t)));
}
static DWORD RegGetDword(const wchar_t* name, DWORD def) {
    DWORD v = 0, size = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER, kRegKey, name, RRF_RT_REG_DWORD, nullptr, &v, &size) == ERROR_SUCCESS) return v;
    return def;
}
static void RegSetDword(const wchar_t* name, DWORD v) {
    RegSetKeyValueW(HKEY_CURRENT_USER, kRegKey, name, REG_DWORD, &v, sizeof(v));
}

static std::wstring ExePath() {
    wchar_t p[MAX_PATH]; GetModuleFileNameW(nullptr, p, MAX_PATH); return p;
}
static bool StartupEnabled() {
    return !RegGetString(HKEY_CURRENT_USER, kRunKey, kAppName).empty();
}
static void SetStartup(bool on) {
    if (on) RegSetString(HKEY_CURRENT_USER, kRunKey, kAppName, L"\"" + ExePath() + L"\"");
    else    RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kAppName);
}

static bool PickVideo(HWND owner, std::wstring& out) {
    wchar_t file[MAX_PATH] = L"";
    OPENFILENAMEW ofn = { sizeof(ofn) };
    ofn.hwndOwner   = owner;
    ofn.lpstrFilter = L"Videos\0*.mp4;*.m4v;*.mov;*.wmv;*.avi;*.mkv;*.webm\0All files\0*.*\0";
    ofn.lpstrFile   = file;
    ofn.nMaxFile    = MAX_PATH;
    ofn.lpstrTitle  = L"Choose a video for your live wallpaper";
    ofn.Flags       = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&ofn)) return false;
    out = file;
    return true;
}

// ------------------------------------------------------------------ player --
// Each video gets two threads:
//  * decode: the source reader decodes on the GPU and every frame is copied
//    into a free slot of a small ring buffer. At the end of the file it seeks
//    back to the start while the ring still holds a few frames, so the restart
//    is hidden and the loop has no gap.
//  * render: wakes on every vertical blank, decides whether the next frame is
//    due and has the GPU video processor scale/convert it straight into the
//    window's swap chain.

enum : WORD { EV_NEEDS_CONVERT = 1, EV_FAILED, EV_DEVICE_LOST };

struct FrameInfo {
    RECT   visible;                              // picture area inside the decoded texture
    double par;                                  // pixel aspect ratio
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE color;
};

static bool SameInfo(const FrameInfo& a, const FrameInfo& b) {
    return EqualRect(&a.visible, &b.visible) && a.par == b.par &&
           a.color.YCbCr_Matrix == b.color.YCbCr_Matrix && a.color.Nominal_Range == b.color.Nominal_Range;
}

// Part of the picture that fills an outW x outH screen without black bars ("Fill").
static RECT FillCrop(const RECT& vis, double par, LONG outW, LONG outH) {
    double vw = vis.right - vis.left, vh = vis.bottom - vis.top;
    if (vw <= 0 || vh <= 0 || !(par > 0) || outW <= 0 || outH <= 0) return vis;
    double va = vw * par / vh, wa = (double)outW / outH;
    RECT r = vis;
    if (va > wa) { LONG cut = (LONG)((vw - vh * wa / par) / 2); r.left += cut; r.right  -= cut; }
    else         { LONG cut = (LONG)((vh - vw * par / wa) / 2); r.top  += cut; r.bottom -= cut; }
    return r;
}

static LONGLONG Qpc() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }

// Waits for a thread while still answering messages other threads send us
// (DXGI may, and would deadlock otherwise).
static void WaitForThread(HANDLE h) {
    while (MsgWaitForMultipleObjects(1, &h, FALSE, INFINITE, QS_SENDMESSAGE) == WAIT_OBJECT_0 + 1) {
        MSG m; PeekMessageW(&m, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
    }
}

class Player {
public:
    // Opens `path` and starts playing it into `hwnd`. Trouble found later is
    // posted to `notify` as WM_PLAYER with wParam = MAKEWPARAM(EV_*, id).
    static Player* Create(HWND hwnd, HWND notify, WORD id, const std::wstring& path, SIZE* videoSize, HRESULT* err) {
        std::unique_ptr<Player> p(new Player(hwnd, notify, id));
        HRESULT hr = p->Open(path, videoSize);
        if (SUCCEEDED(hr)) hr = p->StartThreads();
        *err = hr;
        return SUCCEEDED(hr) ? p.release() : nullptr;
    }
    ~Player() {
        Signal([&] { stop_ = true; });
        for (HANDLE t : { decodeThread_, renderThread_ })
            if (t) { WaitForThread(t); CloseHandle(t); }
    }
    // While paused nothing is decoded or drawn (the first frame is still shown).
    void SetPaused(bool paused) { Signal([&] { paused_ = paused; }); }
    bool HasPresented() const { return presented_; }

private:
    static const int kMaxSlots = 8;
    static constexpr LONGLONG kMinFrame = 10000, kMaxFrame = 50000000;   // 1 ms .. 5 s per frame (100 ns units)
    static constexpr double kBufferSeconds = 0.12;   // decoded ahead: hides the seek back to the start
    struct Slot { ComPtr<ID3D11Texture2D> tex; LONGLONG duration; FrameInfo info; };
    struct View { ComPtr<ID3D11VideoProcessorInputView> view; ID3D11Texture2D* tex = nullptr; };

    Player(HWND hwnd, HWND notify, WORD id) : hwnd_(hwnd), notify_(notify), id_(id) {}

    template <class F> void Signal(F change) {
        AcquireSRWLockExclusive(&lock_); change(); ReleaseSRWLockExclusive(&lock_);
        WakeAllConditionVariable(&changed_);
    }
    bool Stopping() { AcquireSRWLockShared(&lock_); bool s = stop_; ReleaseSRWLockShared(&lock_); return s; }
    int Buffered()  { AcquireSRWLockShared(&lock_); int n = count_; ReleaseSRWLockShared(&lock_); return n; }
    void Notify(WORD ev) { PostMessageW(notify_, WM_PLAYER, MAKEWPARAM(ev, id_), 0); }
    WORD LostOr(WORD ev) { return dev_->GetDeviceRemovedReason() != S_OK ? EV_DEVICE_LOST : ev; }

    HRESULT Open(const std::wstring& path, SIZE* videoSize) {
        static const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
                                                    D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 };
        HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                       D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                                       levels, ARRAYSIZE(levels), D3D11_SDK_VERSION, &dev_, nullptr, &ctx_);
        ComPtr<ID3D11Multithread> mt;                 // the decoder uses the device from its own threads
        if (SUCCEEDED(hr)) hr = ctx_.As(&mt);
        if (SUCCEEDED(hr)) { mt->SetMultithreadProtected(TRUE); hr = dev_.As(&vdev_); }
        if (SUCCEEDED(hr)) hr = ctx_.As(&vctx_);
        if (SUCCEEDED(hr)) hr = CreateSwapChain();

        UINT token = 0;
        if (SUCCEEDED(hr)) hr = MFCreateDXGIDeviceManager(&token, &devMgr_);
        if (SUCCEEDED(hr)) hr = devMgr_->ResetDevice(dev_.Get(), token);
        ComPtr<IMFAttributes> attrs;
        if (SUCCEEDED(hr)) hr = MFCreateAttributes(&attrs, 2);
        if (SUCCEEDED(hr)) {
            attrs->SetUnknown(MF_SOURCE_READER_D3D_MANAGER, devMgr_.Get());
            attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
            hr = MFCreateSourceReaderFromURL(path.c_str(), attrs.Get(), &reader_);
        }
        const DWORD video = (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM;
        if (SUCCEEDED(hr)) {
            reader_->SetStreamSelection((DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
            hr = reader_->SetStreamSelection(video, TRUE);
        }
        ComPtr<IMFMediaType> type;
        if (SUCCEEDED(hr)) hr = MFCreateMediaType(&type);
        if (SUCCEEDED(hr)) {
            type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            for (const GUID& format : { MFVideoFormat_NV12, MFVideoFormat_P010 }) {   // 8-bit, then 10-bit
                type->SetGUID(MF_MT_SUBTYPE, format);
                if (SUCCEEDED(hr = reader_->SetCurrentMediaType(video, nullptr, type.Get()))) break;
            }
        }
        if (FAILED(hr)) return hr;
        ReadMediaType();
        *videoSize = { info_.visible.right - info_.visible.left, info_.visible.bottom - info_.visible.top };
        if (videoSize->cx <= 0 || videoSize->cy <= 0) return E_INVALIDARG;
        rateHint_ = frameDuration_;
        capacity_ = std::max(3, std::min(kMaxSlots, (int)std::ceil(kBufferSeconds * 1e7 / frameDuration_)));
        return S_OK;
    }

    HRESULT CreateSwapChain() {
        RECT rc; GetClientRect(hwnd_, &rc);
        outW_ = std::max<LONG>(rc.right, 1);
        outH_ = std::max<LONG>(rc.bottom, 1);
        ComPtr<IDXGIDevice1> dxgi; ComPtr<IDXGIAdapter> adapter; ComPtr<IDXGIFactory2> factory;
        HRESULT hr = dev_.As(&dxgi);
        if (SUCCEEDED(hr)) { dxgi->SetMaximumFrameLatency(1); hr = dxgi->GetAdapter(&adapter); }
        if (SUCCEEDED(hr)) hr = adapter->GetParent(IID_PPV_ARGS(&factory));
        DXGI_SWAP_CHAIN_DESC1 d = {};
        d.Width = outW_; d.Height = outH_;
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        d.SampleDesc.Count = 1;
        d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        // Flip model: DWM shows it straight from our buffers. (A blt-model swap
        // chain stays invisible in the layered window the desktop needs.)
        d.BufferCount = 2;
        d.Scaling = DXGI_SCALING_STRETCH;
        d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        if (SUCCEEDED(hr)) hr = factory->CreateSwapChainForHwnd(dev_.Get(), hwnd_, &d, nullptr, nullptr, &swap_);
        if (SUCCEEDED(hr)) {
            factory->MakeWindowAssociation(hwnd_, DXGI_MWA_NO_WINDOW_CHANGES | DXGI_MWA_NO_ALT_ENTER);
            if (FAILED(swap_->GetContainingOutput(&output_))) adapter->EnumOutputs(0, &output_);
        }
        return hr;
    }

    // Picture area, aspect, colors and frame rate of the decoder's output.
    void ReadMediaType() {
        ComPtr<IMFMediaType> t;
        if (FAILED(reader_->GetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &t))) return;
        UINT32 w = 0, h = 0, num = 0, den = 0;
        MFGetAttributeSize(t.Get(), MF_MT_FRAME_SIZE, &w, &h);
        FrameInfo fi = {};
        fi.visible = { 0, 0, (LONG)w, (LONG)h };
        MFVideoArea a;              // decoders pad (1080 -> 1088); the aperture is the real picture
        if (SUCCEEDED(t->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, (UINT8*)&a, sizeof(a), nullptr)) && a.Area.cx > 0 && a.Area.cy > 0 &&
            a.OffsetX.value >= 0 && a.OffsetY.value >= 0 &&                 // values come from the file: keep them inside the frame
            (LONGLONG)a.OffsetX.value + a.Area.cx <= w && (LONGLONG)a.OffsetY.value + a.Area.cy <= h)
            fi.visible = { a.OffsetX.value, a.OffsetY.value, a.OffsetX.value + a.Area.cx, a.OffsetY.value + a.Area.cy };
        fi.par = SUCCEEDED(MFGetAttributeRatio(t.Get(), MF_MT_PIXEL_ASPECT_RATIO, &num, &den)) && num && den
                     ? std::clamp((double)num / den, 0.1, 10.0) : 1.0;
        UINT32 matrix = MFGetAttributeUINT32(t.Get(), MF_MT_YUV_MATRIX, MFVideoTransferMatrix_Unknown);
        fi.color.YCbCr_Matrix = matrix == MFVideoTransferMatrix_BT709 ||
                                (matrix != MFVideoTransferMatrix_BT601 && fi.visible.bottom - fi.visible.top >= 720);
        fi.color.Nominal_Range = MFGetAttributeUINT32(t.Get(), MF_MT_VIDEO_NOMINAL_RANGE, 0) == MFNominalRange_0_255
                                     ? D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255 : D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
        info_ = fi;
        if (SUCCEEDED(MFGetAttributeRatio(t.Get(), MF_MT_FRAME_RATE, &num, &den)) && num && den)
            frameDuration_ = std::clamp(10000000LL * den / num, kMinFrame, kMaxFrame);
    }

    HRESULT StartThreads() {
        decodeThread_ = CreateThread(nullptr, 0, [](void* p) -> DWORD { return ((Player*)p)->DecodeLoop(); }, this, 0, nullptr);
        renderThread_ = CreateThread(nullptr, 0, [](void* p) -> DWORD { return ((Player*)p)->RenderLoop(); }, this, 0, nullptr);
        return decodeThread_ && renderThread_ ? S_OK : HRESULT_FROM_WIN32(GetLastError());
    }

    // ---- decode thread

    DWORD DecodeLoop() {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        int framesThisPass = 0;
        for (;;) {
            DWORD flags = 0; LONGLONG time = 0; ComPtr<IMFSample> sample;
            HRESULT hr = reader_->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, &flags, &time, &sample);
            if (Stopping()) break;
            if (FAILED(hr) || (flags & MF_SOURCE_READERF_ERROR)) { Notify(LostOr(EV_FAILED)); break; }
            if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) ReadMediaType();
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
                if (framesThisPass == 0) { Notify(EV_FAILED); break; }      // nothing playable in the file
                framesThisPass = 0;
                TRACE("decode: end of file, %d frames buffered", Buffered());
                PROPVARIANT start; PropVariantInit(&start);
                start.vt = VT_I8; start.hVal.QuadPart = 0;
                if (FAILED(reader_->SetCurrentPosition(GUID_NULL, start))) { Notify(EV_FAILED); break; }
                continue;
            }
            if (!sample) continue;
            hr = PushFrame(sample.Get());
            if (hr == S_FALSE) break;                                       // stopping
            if (FAILED(hr)) { Notify(hr == E_NOINTERFACE ? EV_NEEDS_CONVERT : LostOr(EV_FAILED)); break; }
            if (framesThisPass++ == 0) TRACE("decode: first frame, %d buffered", Buffered());
        }
        CoUninitialize();
        return 0;
    }

    // Copies a decoded frame into the next free ring slot. S_FALSE: stopping.
    // E_NOINTERFACE: the frame was decoded on the CPU (no GPU support for the codec).
    HRESULT PushFrame(IMFSample* sample) {
        ComPtr<IMFMediaBuffer> buffer; ComPtr<IMFDXGIBuffer> gpu; ComPtr<ID3D11Texture2D> src;
        UINT sub = 0;
        HRESULT hr = sample->GetBufferByIndex(0, &buffer);
        if (SUCCEEDED(hr) && FAILED(buffer.As(&gpu))) return E_NOINTERFACE;
        if (SUCCEEDED(hr)) hr = gpu->GetResource(IID_PPV_ARGS(&src));
        if (SUCCEEDED(hr)) hr = gpu->GetSubresourceIndex(&sub);
        if (FAILED(hr)) return hr;
        LONGLONG duration = 0;
        if (FAILED(sample->GetSampleDuration(&duration)) || duration <= 0) duration = frameDuration_;
        duration = std::clamp(duration, kMinFrame, kMaxFrame);

        AcquireSRWLockExclusive(&lock_);
        while (count_ == capacity_ && !stop_) SleepConditionVariableSRW(&changed_, &lock_, INFINITE, 0);
        bool stop = stop_;
        int i = (head_ + count_) % capacity_;
        ReleaseSRWLockExclusive(&lock_);
        if (stop) return S_FALSE;

        Slot& s = slots_[i];                    // free slot: only this thread touches it until queued
        D3D11_TEXTURE2D_DESC d, have = {};
        src->GetDesc(&d);
        if (s.tex) s.tex->GetDesc(&have);
        if (!s.tex || have.Width != d.Width || have.Height != d.Height || have.Format != d.Format) {
            TRACE("decode: decoder pool %ux%u x%u, format %d", d.Width, d.Height, d.ArraySize, d.Format);
            s.tex.Reset();
            d.MipLevels = d.ArraySize = 1;
            d.Usage = D3D11_USAGE_DEFAULT;
            d.CPUAccessFlags = d.MiscFlags = 0;
            if (FAILED(dev_->CreateTexture2D(&d, nullptr, &s.tex))) {
                d.BindFlags = 0;
                if (FAILED(hr = dev_->CreateTexture2D(&d, nullptr, &s.tex))) return hr;
            }
        }
        ctx_->CopySubresourceRegion(s.tex.Get(), 0, 0, 0, 0, src.Get(), sub, nullptr);
        s.duration = duration;
        s.info = info_;
        Signal([&] { ++count_; });
        return S_OK;
    }

    // ---- render thread

    DWORD RenderLoop() {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);   // tiny work, but it must be on time
        LARGE_INTEGER f; QueryPerformanceFrequency(&f);
        const double qpcPerSec = (double)f.QuadPart;
        // Display refresh interval in seconds. The rate Windows reports is only
        // a first guess; the real one is measured from the vblank waits, as a
        // wrong figure makes the video run fast or slow.
        double period = 1.0 / 60;
        DEVMODEW mode = {}; mode.dmSize = sizeof(mode);
        if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency > 1)
            period = 1.0 / mode.dmDisplayFrequency;
        TRACE("render: refresh guess %.3f ms", period * 1000);
        double recent[32]; int next = 0, filled = 0;                    // measured refresh intervals

        LONGLONG lastVBlank = 0;
        double shown = 0, due = 0;      // in refreshes: how long the current frame has been up / should stay up
        int quickWaits = 0;
        bool idle = false;
        for (;;) {
            AcquireSRWLockExclusive(&lock_);
            while (paused_ && presented_ && !stop_) { idle = true; SleepConditionVariableSRW(&changed_, &lock_, INFINITE, 0); }
            bool stop = stop_;
            ReleaseSRWLockExclusive(&lock_);
            if (stop) break;
            if (idle) { idle = false; lastVBlank = 0; }                  // resumed: don't count the paused time

            // Wait for the next refresh. Some outputs (display off, remote
            // desktop) return at once: fall back to sleeping, never spin.
            LONGLONG before = Qpc();
            bool waited = output_ && SUCCEEDED(output_->WaitForVBlank());
            quickWaits = Qpc() - before < qpcPerSec * 0.002 ? quickWaits + 1 : 0;
            if (!waited || quickWaits >= 3) { waited = false; Sleep((DWORD)(period * 1000) + 1); }
            LONGLONG now = Qpc();
            int refreshes = 1;
            if (lastVBlank) {
                double dt = (now - lastVBlank) / qpcPerSec;
                if (dt < 0.002) continue;                                 // still the same refresh
                if (waited) {           // a low percentile ignores waits that overslept a refresh
                    recent[next] = dt; next = (next + 1) % 32; filled = std::min(filled + 1, 32);
                    if (filled >= 8) {
                        double sorted[32]; std::copy(recent, recent + filled, sorted);
                        std::nth_element(sorted, sorted + filled / 4, sorted + filled);
                        period = sorted[filled / 4];
                    }
                }
                refreshes = std::max(1, (int)std::lround(dt / period));
            }
            lastVBlank = now;
            shown += refreshes;
            if (due > 0 && shown + 0.5 < due) continue;                  // current frame still has time on screen

            AcquireSRWLockShared(&lock_);
            bool have = count_ > 0;
            int i = head_;
            ReleaseSRWLockShared(&lock_);
            if (!have) continue;                                          // decoder behind: keep the current frame

            HRESULT hr = Draw(i);
            double length = slots_[i].duration / 1e7 / period;           // in refreshes
            Signal([&] { head_ = (head_ + 1) % capacity_; --count_; });
            if (SUCCEEDED(hr)) hr = swap_->Present(0, 0);
            if (FAILED(hr)) { Notify(LostOr(EV_FAILED)); break; }
            presented_ = true;
            TRACE("render: present, %d buffered, refresh %.3f ms", Buffered(), period * 1000);

            // Frames lasting within 2% of a whole number of refreshes (30 fps on
            // 60 Hz, 29.97 on 60 Hz...) snap to it for perfectly even motion.
            double k = std::round(length);
            if (k >= 1 && std::fabs(length - k) <= 0.02 * length) length = k;
            shown = due > 0 ? shown - due : 0;
            if (shown >= length) shown = 0;                               // fell behind: don't rush to catch up
            due = length;
        }
        CoUninitialize();
        return 0;
    }

    // Scales/crops/converts slot i into the swap chain's back buffer.
    HRESULT Draw(int i) {
        const Slot& s = slots_[i];
        D3D11_TEXTURE2D_DESC d; s.tex->GetDesc(&d);
        HRESULT hr;
        if (!vp_ || d.Width != vpInput_.Width || d.Height != vpInput_.Height || d.Format != vpInput_.Format)
            if (FAILED(hr = CreateProcessor(d))) return hr;
        if (!appliedValid_ || !SameInfo(applied_, s.info)) {
            RECT src = FillCrop(s.info.visible, s.info.par, outW_, outH_);
            vctx_->VideoProcessorSetStreamSourceRect(vp_.Get(), 0, TRUE, &src);
            vctx_->VideoProcessorSetStreamColorSpace(vp_.Get(), 0, &s.info.color);
            applied_ = s.info;
            appliedValid_ = true;
        }
        View& v = views_[i];
        if (v.tex != s.tex.Get()) {             // a view keeps its texture alive, so the pointer can't be reused
            v.view.Reset();
            v.tex = nullptr;
            D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC vd = {};
            vd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
            if (FAILED(hr = vdev_->CreateVideoProcessorInputView(s.tex.Get(), vpEnum_.Get(), &vd, &v.view))) return hr;
            v.tex = s.tex.Get();
        }
        D3D11_VIDEO_PROCESSOR_STREAM stream = {};
        stream.Enable = TRUE;
        stream.pInputSurface = v.view.Get();
        return vctx_->VideoProcessorBlt(vp_.Get(), outView_.Get(), 0, 1, &stream);
    }

    HRESULT CreateProcessor(const D3D11_TEXTURE2D_DESC& d) {
        vp_.Reset(); vpEnum_.Reset(); outView_.Reset();
        for (View& v : views_) { v.view.Reset(); v.tex = nullptr; }
        appliedValid_ = false;
        D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd = {};
        cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
        cd.InputFrameRate = cd.OutputFrameRate = { 10000000, (UINT)rateHint_ };
        cd.InputWidth = d.Width;  cd.InputHeight = d.Height;
        cd.OutputWidth = outW_;   cd.OutputHeight = outH_;
        cd.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
        ComPtr<ID3D11Texture2D> back;
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC od = {};
        od.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        HRESULT hr = vdev_->CreateVideoProcessorEnumerator(&cd, &vpEnum_);
        if (SUCCEEDED(hr)) hr = vdev_->CreateVideoProcessor(vpEnum_.Get(), 0, &vp_);
        if (SUCCEEDED(hr)) hr = swap_->GetBuffer(0, IID_PPV_ARGS(&back));
        if (SUCCEEDED(hr)) hr = vdev_->CreateVideoProcessorOutputView(back.Get(), vpEnum_.Get(), &od, &outView_);
        if (FAILED(hr)) { vp_.Reset(); return hr; }
        vpInput_ = d;
        RECT all = { 0, 0, outW_, outH_ };
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE rgb = {};                       // full-range RGB
        vctx_->VideoProcessorSetStreamFrameFormat(vp_.Get(), 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
        vctx_->VideoProcessorSetStreamDestRect(vp_.Get(), 0, TRUE, &all);
        vctx_->VideoProcessorSetOutputTargetRect(vp_.Get(), TRUE, &all);
        vctx_->VideoProcessorSetOutputColorSpace(vp_.Get(), &rgb);
        vctx_->VideoProcessorSetStreamAutoProcessingMode(vp_.Get(), 0, FALSE);
        return S_OK;
    }

    HWND hwnd_, notify_;
    WORD id_;
    ComPtr<ID3D11Device> dev_;
    ComPtr<ID3D11DeviceContext> ctx_;
    ComPtr<ID3D11VideoDevice> vdev_;
    ComPtr<ID3D11VideoContext> vctx_;
    ComPtr<IDXGISwapChain1> swap_;
    ComPtr<IDXGIOutput> output_;
    ComPtr<IMFDXGIDeviceManager> devMgr_;
    ComPtr<IMFSourceReader> reader_;           // released before the device manager
    LONG outW_ = 1, outH_ = 1;

    // decode thread
    FrameInfo info_ = {};
    LONGLONG frameDuration_ = 333333;          // 100 ns units, from the frame rate
    LONGLONG rateHint_ = 333333;               // frame duration at open, read by the render thread

    // ring buffer shared by both threads, guarded by lock_
    SRWLOCK lock_ = SRWLOCK_INIT;
    CONDITION_VARIABLE changed_ = CONDITION_VARIABLE_INIT;
    Slot slots_[kMaxSlots] = {};
    int capacity_ = 4, head_ = 0, count_ = 0;
    bool stop_ = false, paused_ = false;
    std::atomic<bool> presented_{ false };

    // render thread
    ComPtr<ID3D11VideoProcessorEnumerator> vpEnum_;
    ComPtr<ID3D11VideoProcessor> vp_;
    ComPtr<ID3D11VideoProcessorOutputView> outView_;
    View views_[kMaxSlots];
    D3D11_TEXTURE2D_DESC vpInput_ = {};
    FrameInfo applied_ = {};
    bool appliedValid_ = false;

    HANDLE decodeThread_ = nullptr, renderThread_ = nullptr;
};

// ------------------------------------------------- screen-size optimizer --
// Decoding a 4K video keeps several 4K frames (12 MB each) in memory. Making a
// one-time copy at screen resolution is the single biggest RAM saving. The
// same conversion turns codecs the GPU can't decode into H.264.

static SIZE PrimaryScreenSize() {
    MONITORINFO mi = { sizeof(mi) };
    GetMonitorInfoW(MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY), &mi);
    return { mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top };
}

// Size that still covers the screen ("fill") while keeping the video's shape.
static SIZE TargetSize(SIZE vid, SIZE screen) {
    double s = std::max((double)screen.cx / vid.cx, (double)screen.cy / vid.cy);
    return { ((LONG)(vid.cx * s + 1)) & ~1, ((LONG)(vid.cy * s + 1)) & ~1 };
}

static std::wstring CacheDir() {
    wchar_t base[MAX_PATH];
    if (!GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH)) return L"";
    std::wstring dir = std::wstring(base) + L"\\LiveWallpaper";
    CreateDirectoryW(dir.c_str(), nullptr);
    dir += L"\\cache";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

// Cache file name depends on the source path, size, date and target size.
static std::wstring CachePathFor(const std::wstring& src, SIZE target) {
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExW(src.c_str(), GetFileExInfoStandard, &fa)) return L"";
    unsigned long long h = 1469598103934665603ULL;
    auto mix = [&](const void* p, size_t n) {
        for (size_t i = 0; i < n; ++i) { h ^= ((const unsigned char*)p)[i]; h *= 1099511628211ULL; }
    };
    std::wstring lower = src; CharLowerBuffW(&lower[0], (DWORD)lower.size());
    mix(lower.data(), lower.size() * sizeof(wchar_t));
    mix(&fa.nFileSizeLow, sizeof(DWORD)); mix(&fa.nFileSizeHigh, sizeof(DWORD));
    mix(&fa.ftLastWriteTime, sizeof(FILETIME));
    wchar_t name[96];
    swprintf_s(name, L"\\%016llx_%ldx%ld.mp4", h, target.cx, target.cy);
    std::wstring dir = CacheDir();
    return dir.empty() ? L"" : dir + name;
}

static std::wstring ExistingCacheFor(const std::wstring& src) {
    // We don't know the video size before opening it, so look for any copy made for this screen.
    std::wstring dir = CacheDir();
    if (dir.empty()) return L"";
    std::wstring probe = CachePathFor(src, { 0, 0 });
    if (probe.empty()) return L"";
    std::wstring prefix = probe.substr(dir.size() + 1, 17);         // "<hash>_"
    SIZE scr = PrimaryScreenSize();
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW((dir + L"\\" + prefix + L"*.mp4").c_str(), &fd);
    if (f == INVALID_HANDLE_VALUE) return L"";
    std::wstring found;
    do {
        long w = 0, hgt = 0;
        if (swscanf_s(fd.cFileName + prefix.size(), L"%ldx%ld", &w, &hgt) == 2 &&
            (w == scr.cx && hgt >= scr.cy || hgt == scr.cy && w >= scr.cx)) { found = dir + L"\\" + fd.cFileName; break; }
    } while (FindNextFileW(f, &fd));
    FindClose(f);
    return found;
}

// Keeps only the copy that's playing now, so copies of videos you've moved on
// from don't pile up on disk. A half-written copy is removed too, unless a
// conversion is running right now (one cut off by shutdown would stay forever).
static void PruneCache(const std::wstring& playing, const std::wstring& picked, bool converting) {
    std::wstring dir = CacheDir();
    if (dir.empty()) return;
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW((dir + L"\\*.mp4").c_str(), &fd);
    if (f == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        std::wstring p = dir + L"\\" + fd.cFileName;
        if (converting && wcsstr(fd.cFileName, L".part.")) continue;
        if (!lstrcmpiW(p.c_str(), playing.c_str()) || !lstrcmpiW(p.c_str(), picked.c_str())) continue;
        DeleteFileW(p.c_str());
    } while (FindNextFileW(f, &fd));
    FindClose(f);
}

struct TranscodeJob { std::wstring src, out; SIZE size; };

static HRESULT Transcode(const TranscodeJob& job, const std::wstring& tmp) {
    ComPtr<IMFSourceResolver> resolver; ComPtr<IUnknown> unk; ComPtr<IMFMediaSource> source;
    ComPtr<IMFPresentationDescriptor> pd; ComPtr<IMFTranscodeProfile> profile;
    ComPtr<IMFAttributes> video, container; ComPtr<IMFTopology> topo; ComPtr<IMFMediaSession> session;
    MF_OBJECT_TYPE ot;
    UINT32 fpsN = 30, fpsD = 1;

    HRESULT hr = MFCreateSourceResolver(&resolver);
    if (SUCCEEDED(hr)) hr = resolver->CreateObjectFromURL(job.src.c_str(), MF_RESOLUTION_MEDIASOURCE, nullptr, &ot, &unk);
    if (SUCCEEDED(hr)) hr = unk.As(&source);
    if (SUCCEEDED(hr)) hr = source->CreatePresentationDescriptor(&pd);
    if (SUCCEEDED(hr)) {                     // keep the original frame rate
        DWORD n = 0; pd->GetStreamDescriptorCount(&n);
        for (DWORD i = 0; i < n; ++i) {
            BOOL sel; ComPtr<IMFStreamDescriptor> sd; ComPtr<IMFMediaTypeHandler> th; ComPtr<IMFMediaType> mt;
            GUID major = {};
            UINT32 a = 0, b = 0;
            if (SUCCEEDED(pd->GetStreamDescriptorByIndex(i, &sel, &sd)) && SUCCEEDED(sd->GetMediaTypeHandler(&th)) &&
                SUCCEEDED(th->GetMajorType(&major)) && major == MFMediaType_Video &&
                SUCCEEDED(th->GetCurrentMediaType(&mt)) &&
                SUCCEEDED(MFGetAttributeRatio(mt.Get(), MF_MT_FRAME_RATE, &a, &b)) && a && b) { fpsN = a; fpsD = b; }
        }
    }
    if (SUCCEEDED(hr)) hr = MFCreateTranscodeProfile(&profile);
    if (SUCCEEDED(hr)) hr = MFCreateAttributes(&video, 8);
    if (SUCCEEDED(hr)) {
        video->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
        MFSetAttributeSize(video.Get(), MF_MT_FRAME_SIZE, job.size.cx, job.size.cy);
        MFSetAttributeRatio(video.Get(), MF_MT_FRAME_RATE, fpsN, fpsD);
        MFSetAttributeRatio(video.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        video->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        // ~0.15 bits per pixel per frame: visually clean for a wallpaper
        double bps = (double)job.size.cx * job.size.cy * ((double)fpsN / fpsD) * 0.15;
        video->SetUINT32(MF_MT_AVG_BITRATE, (UINT32)std::min(std::max(bps, 2e6), 40e6));
        hr = profile->SetVideoAttributes(video.Get());       // no audio attributes -> audio dropped
    }
    if (SUCCEEDED(hr)) hr = MFCreateAttributes(&container, 2);
    if (SUCCEEDED(hr)) {
        container->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4);
        hr = profile->SetContainerAttributes(container.Get());
    }
    if (SUCCEEDED(hr)) hr = MFCreateTranscodeTopology(source.Get(), tmp.c_str(), profile.Get(), &topo);
    if (SUCCEEDED(hr)) {
        topo->SetUINT32(MF_TOPOLOGY_HARDWARE_MODE, MFTOPOLOGY_HWMODE_USE_HARDWARE);
        hr = MFCreateMediaSession(nullptr, &session);
    }
    if (SUCCEEDED(hr)) hr = session->SetTopology(0, topo.Get());
    if (SUCCEEDED(hr)) { PROPVARIANT v; PropVariantInit(&v); hr = session->Start(&GUID_NULL, &v); }
    bool ended = false;
    while (SUCCEEDED(hr)) {
        ComPtr<IMFMediaEvent> ev;
        if (FAILED(hr = session->GetEvent(0, &ev))) break;
        MediaEventType t = MEUnknown; HRESULT st = S_OK;
        ev->GetType(&t); ev->GetStatus(&st);
        if (FAILED(st)) { hr = st; break; }
        if (t == MESessionEnded) { ended = true; session->Close(); }
        else if (t == MESessionClosed) break;
    }
    if (SUCCEEDED(hr) && !ended) hr = E_FAIL;

    if (session) session->Shutdown();
    if (source) source->Shutdown();
    return hr;
}

static DWORD WINAPI TranscodeThread(LPVOID param) {
    auto* job = (TranscodeJob*)param;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION, MFSTARTUP_FULL);
    std::wstring tmp = job->out.substr(0, job->out.size() - 4) + L".part.mp4";
    HRESULT hr = Transcode(*job, tmp);
    bool ok = SUCCEEDED(hr) && MoveFileExW(tmp.c_str(), job->out.c_str(), MOVEFILE_REPLACE_EXISTING);
    if (!ok) DeleteFileW(tmp.c_str());
    MFShutdown();
    CoUninitialize();
    if (!PostMessageW(g_ctrl, WM_TRANSCODED, ok, (LPARAM)job)) delete job;
    return 0;
}

// Makes (or reuses) a copy that's cheap to play: screen-sized, or - when
// `force`d because the GPU can't decode the original - just re-encoded.
// Returns false if there was nothing to do.
static bool MaybeOptimize(bool force) {
    if (g_optimizing || g_copyFailed || g_playPath != g_path || g_videoSize.cx <= 0 || g_videoSize.cy <= 0) return false;
    SIZE vid = g_videoSize, target = TargetSize(vid, PrimaryScreenSize());
    bool shrink = (LONGLONG)target.cx * target.cy * 10 < (LONGLONG)vid.cx * vid.cy * 8;
    if (!shrink) {
        if (!force) return false;               // already close to screen size
        target = { vid.cx & ~1L, vid.cy & ~1L };   // never upscale
    }
    std::wstring out = CachePathFor(g_path, target);
    if (out.empty()) return false;
    if (GetFileAttributesW(out.c_str()) != INVALID_FILE_ATTRIBUTES) {   // made on an earlier run
        g_playPath = out;
        StartWallpaper();
        return true;
    }
    auto* job = new TranscodeJob{ g_path, out, target };
    HANDLE t = CreateThread(nullptr, 0, TranscodeThread, job, 0, nullptr);
    if (!t) { delete job; return false; }
    CloseHandle(t);
    g_optimizing = true;
    SetTrayTip(L"Live Wallpaper - optimizing video for your screen...");
    return true;
}

// ----------------------------------------------------------- desktop embed --

// Puts `wnd` behind the desktop icons. Handles both the classic layout
// (separate top-level WorkerW) and the Windows 11 24H2+ layout (WorkerW and
// SHELLDLL_DefView are children of Progman).
static HWND AttachToDesktop(HWND wnd) {
    HWND progman = FindWindowW(L"Progman", nullptr);
    if (!progman) return nullptr;
    // Ask Explorer to spawn the WorkerW that sits behind the icons.
    SendMessageTimeoutW(progman, 0x052C, 0xD, 0x1, SMTO_NORMAL, 1000, nullptr);

    LONG style = GetWindowLongW(wnd, GWL_STYLE);
    SetWindowLongW(wnd, GWL_STYLE, (style & ~WS_POPUP) | WS_CHILD | WS_CLIPSIBLINGS);

    for (int attempt = 0; attempt < 20; ++attempt) {
        HWND defView = FindWindowExW(progman, nullptr, L"SHELLDLL_DefView", nullptr);
        HWND inner   = FindWindowExW(progman, nullptr, L"WorkerW", nullptr);
        if (defView && inner) {
            // 24H2+: sit between the icons (DefView) and the static wallpaper (WorkerW).
            SetParent(wnd, progman);
            SetWindowLongW(wnd, GWL_EXSTYLE, GetWindowLongW(wnd, GWL_EXSTYLE) | WS_EX_LAYERED);
            SetLayeredWindowAttributes(wnd, 0, 255, LWA_ALPHA);
            SetWindowPos(wnd, defView, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            SetWindowPos(inner, wnd, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            return progman;
        }
        // Classic: the WorkerW right after the top-level window that owns the icons.
        struct Ctx { HWND progman, worker; } ctx = { progman, nullptr };
        EnumWindows([](HWND top, LPARAM lp) -> BOOL {
            Ctx* c = (Ctx*)lp;
            if (top != c->progman && FindWindowExW(top, nullptr, L"SHELLDLL_DefView", nullptr)) {
                c->worker = FindWindowExW(nullptr, top, L"WorkerW", nullptr);
                return FALSE;
            }
            return TRUE;
        }, (LPARAM)&ctx);
        if (ctx.worker) { SetParent(wnd, ctx.worker); return ctx.worker; }
        Sleep(100);   // Explorer may still be creating the windows
    }
    SetParent(wnd, progman);   // last resort
    return progman;
}

static void PositionVideo() {
    if (!g_video || !g_host) return;
    MONITORINFO mi = { sizeof(mi) };
    GetMonitorInfoW(MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY), &mi);
    RECT r = mi.rcMonitor;
    MapWindowPoints(HWND_DESKTOP, g_host, (POINT*)&r, 2);
    SetWindowPos(g_video, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                 SWP_NOZORDER | SWP_NOACTIVATE);
}

// --------------------------------------------------------------- wallpaper --

static LRESULT CALLBACK VideoProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_ERASEBKGND: return 1;                       // never paint over the video
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        if (!g_player || !g_player->HasPresented()) FillRect(dc, &ps.rcPaint, (HBRUSH)GetStockObject(BLACK_BRUSH));
        EndPaint(h, &ps);
        return 0;
    }
    case WM_DESTROY:                                    // Explorer took the desktop down with it
        if (h == g_video) { g_video = nullptr; PostMessageW(g_ctrl, WM_REATTACH, 0, 0); }
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static void RefreshDesktop() {
    if (g_host && IsWindow(g_host))
        RedrawWindow(g_host, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
}

static void StopPlayer() {
    delete g_player;
    g_player = nullptr;
}

static void StopWallpaper() {
    StopPlayer();
    if (HWND v = g_video) { g_video = nullptr; DestroyWindow(v); }
    RefreshDesktop();
}

static bool CreateVideoWindow() {
    g_video = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, kVideoClass, L"", WS_POPUP,
                              0, 0, 1, 1, nullptr, nullptr, g_inst, nullptr);
    if (!g_video) return false;
    g_host = AttachToDesktop(g_video);
    PositionVideo();
    ShowWindow(g_video, SW_SHOWNOACTIVATE);
    return true;
}

static void ApplyPlayState() {
    bool paused = g_userPaused || g_autoPaused || g_locked || g_displayOff;
    if (g_player) g_player->SetPaused(paused);
    // Nothing visible: hand our memory back to Windows (games etc.) until we resume.
    if (paused && !g_pausedNow) SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
    g_pausedNow = paused;
}

// The file can't be played: fall back from a converted copy to the original,
// otherwise ask for another video.
static void OnPlaybackFailed() {
    StopPlayer();
    if (g_playPath != g_path) {
        DeleteFileW(g_playPath.c_str());
        g_copyFailed = true;
        g_playPath = g_path;
        StartWallpaper();
    } else {
        PostMessageW(g_ctrl, WM_COMMAND, MAKEWPARAM(ID_CHOOSE, 1), 0);
    }
}

// (Re)starts playback of g_playPath. The window is kept, so switching videos
// shows the old frame until the new one is ready instead of flashing black.
static void StartWallpaper() {
    StopPlayer();
    g_needsConvert = false;
    if (g_playPath.empty() || ((!g_video || !IsWindow(g_video)) && !CreateVideoWindow())) return;
    HRESULT hr;
    g_player = Player::Create(g_video, g_ctrl, ++g_playerId, g_playPath, &g_videoSize, &hr);
    if (!g_player) { OnPlaybackFailed(); return; }
    g_pausedNow = false;
    ApplyPlayState();
    MaybeOptimize(false);
}

// Plays g_path, through its converted copy if one fits the current screen.
static void PlayVideo() {
    std::wstring copy = g_copyFailed ? L"" : ExistingCacheFor(g_path);
    g_playPath = copy.empty() ? g_path : copy;
    StartWallpaper();
}

static void SetVideo(const std::wstring& path) {
    g_path = path;
    g_copyFailed = false;
    RegSetString(HKEY_CURRENT_USER, kRegKey, L"Video", g_path);
    PlayVideo();
}

// ------------------------------------------------------- auto pause watch --

static bool IsShellWindow(HWND h) {
    wchar_t cls[64] = L"";
    GetClassNameW(h, cls, 64);
    return !lstrcmpW(cls, L"Progman") || !lstrcmpW(cls, L"WorkerW") ||
           !lstrcmpW(cls, L"Shell_TrayWnd") || !lstrcmpW(cls, L"Shell_SecondaryTrayWnd");
}

// True when the focused app is maximized or fullscreen on the primary monitor,
// i.e. the wallpaper can't be seen anyway.
static bool DesktopIsCovered() {
    HWND fg = GetForegroundWindow();
    if (!fg || IsShellWindow(fg) || IsIconic(fg)) return false;
    HMONITOR primary = MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
    if (MonitorFromWindow(fg, MONITOR_DEFAULTTONULL) != primary) return false;
    if (IsZoomed(fg)) return true;
    MONITORINFO mi = { sizeof(mi) }; GetMonitorInfoW(primary, &mi);
    RECT r; GetWindowRect(fg, &r);
    return r.left <= mi.rcMonitor.left && r.top <= mi.rcMonitor.top &&
           r.right >= mi.rcMonitor.right && r.bottom >= mi.rcMonitor.bottom;
}

// ------------------------------------------------------------------- tray --

static void AddTrayIcon() {
    NOTIFYICONDATAW nid = { sizeof(nid) };
    nid.hWnd = g_ctrl; nid.uID = 1;
    nid.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE;
    nid.uCallbackMessage = WM_TRAY;
    static HICON icon = [] {                     // loaded once: re-added after every Explorer restart
        HICON i = (HICON)LoadImageW(g_inst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                    GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
        return i ? i : LoadIconW(nullptr, IDI_APPLICATION);
    }();
    nid.hIcon = icon;
    lstrcpynW(nid.szTip, L"Live Wallpaper", ARRAYSIZE(nid.szTip));
    Shell_NotifyIconW(NIM_ADD, &nid);
}
static void RemoveTrayIcon() {
    NOTIFYICONDATAW nid = { sizeof(nid) }; nid.hWnd = g_ctrl; nid.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &nid);
}
static void SetTrayTip(const wchar_t* tip) {
    NOTIFYICONDATAW nid = { sizeof(nid) }; nid.hWnd = g_ctrl; nid.uID = 1; nid.uFlags = NIF_TIP;
    lstrcpynW(nid.szTip, tip, ARRAYSIZE(nid.szTip));
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

static void ShowTrayMenu() {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, ID_CHOOSE, L"Choose video...");
    AppendMenuW(m, MF_STRING, ID_PAUSE, g_userPaused ? L"Resume" : L"Pause");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (g_autoPause ? MF_CHECKED : 0), ID_AUTOPAUSE, L"Pause when an app is maximized / fullscreen");
    AppendMenuW(m, MF_STRING | (StartupEnabled() ? MF_CHECKED : 0), ID_STARTUP, L"Start with Windows");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, ID_EXIT, L"Exit");
    POINT pt; GetCursorPos(&pt);
    SetForegroundWindow(g_ctrl);
    TrackPopupMenu(m, TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_ctrl, nullptr);
    PostMessageW(g_ctrl, WM_NULL, 0, 0);
    DestroyMenu(m);
}

static LRESULT CALLBACK CtrlProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_TASKBARCREATED && m != 0) {      // Explorer restarted
        AddTrayIcon();
        PostMessageW(h, WM_REATTACH, 0, 0);
        return 0;
    }
    switch (m) {
    case WM_TRAY:
        if (LOWORD(l) == WM_RBUTTONUP || LOWORD(l) == WM_LBUTTONUP) ShowTrayMenu();
        return 0;
    case WM_COMMAND:
        switch (LOWORD(w)) {
        case ID_CHOOSE: {
            if (HIWORD(w) == 1)
                MessageBoxW(nullptr, L"Windows couldn't play that video.\nTry an .mp4 (H.264 or HEVC) file.",
                            L"Live Wallpaper", MB_ICONWARNING | MB_SETFOREGROUND);
            std::wstring p;
            if (PickVideo(nullptr, p)) SetVideo(p);
            else if (HIWORD(w) == 1) StopWallpaper();
            break;
        }
        case ID_PAUSE: g_userPaused = !g_userPaused; ApplyPlayState(); break;
        case ID_AUTOPAUSE:
            g_autoPause = !g_autoPause; RegSetDword(L"AutoPause", g_autoPause);
            if (!g_autoPause) { g_autoPaused = false; ApplyPlayState(); }
            break;
        case ID_STARTUP: SetStartup(!StartupEnabled()); break;
        case ID_EXIT: DestroyWindow(h); break;
        }
        return 0;
    case WM_TIMER:
        if (w == TIMER_WATCH) {
            bool covered = g_autoPause && DesktopIsCovered();
            if (covered != g_autoPaused) { g_autoPaused = covered; ApplyPlayState(); }
            // Once the new video really plays, drop copies of earlier ones (not
            // before: a file that turns out broken mustn't cost the old copy).
            static WORD prunedFor;
            if (g_player && g_player->HasPresented() && prunedFor != g_playerId) {
                prunedFor = g_playerId;
                PruneCache(g_playPath, g_path, g_optimizing);
            }
        } else {                                    // TIMER_RESTART / TIMER_DISPLAY: start fresh
            KillTimer(h, w);
            PositionVideo();
            PlayVideo();
        }
        return 0;
    case WM_PLAYER:
        if (HIWORD(w) != g_playerId || !g_player || !g_video) return 0;   // stale, or reattaching anyway
        if (LOWORD(w) == EV_DEVICE_LOST) {          // driver update / GPU reset
            StopPlayer();
            SetTimer(h, TIMER_RESTART, 2000, nullptr);
        } else if (LOWORD(w) == EV_NEEDS_CONVERT) {
            g_needsConvert = true;
            if (!MaybeOptimize(true) && !g_optimizing) OnPlaybackFailed();
        } else {
            OnPlaybackFailed();
        }
        return 0;
    case WM_TRANSCODED: {                           // a converted copy is ready (or failed)
        std::unique_ptr<TranscodeJob> job((TranscodeJob*)l);
        g_optimizing = false;
        SetTrayTip(L"Live Wallpaper");
        if (job->src != g_path) MaybeOptimize(g_needsConvert);      // user switched videos meanwhile
        else if (w) { g_playPath = job->out; StartWallpaper(); }
        else if (g_needsConvert) OnPlaybackFailed();
        return 0;
    }
    case WM_REATTACH:
        StopWallpaper();
        StartWallpaper();
        return 0;
    case WM_DISPLAYCHANGE:                          // let Explorer resize the desktop first
        SetTimer(h, TIMER_DISPLAY, 500, nullptr);
        return 0;
    case WM_WTSSESSION_CHANGE:
        if (w == WTS_SESSION_LOCK)   { g_locked = true;  ApplyPlayState(); }
        if (w == WTS_SESSION_UNLOCK) { g_locked = false; ApplyPlayState(); }
        return 0;
    case WM_POWERBROADCAST:
        if (w == PBT_POWERSETTINGCHANGE) {
            auto* ps = (POWERBROADCAST_SETTING*)l;
            if (ps && ps->PowerSetting == kDisplayState && ps->DataLength >= sizeof(DWORD)) {
                g_displayOff = *(const DWORD*)ps->Data == 0;
                ApplyPlayState();
            }
        }
        return TRUE;
    case WM_COPYDATA: {                             // second instance passed a file
        auto* cds = (COPYDATASTRUCT*)l;
        if (!cds || cds->dwData != 1 || !cds->lpData || cds->cbData > 32768 * sizeof(wchar_t)) return FALSE;
        std::wstring p((const wchar_t*)cds->lpData, cds->cbData / sizeof(wchar_t));
        DWORD attr = p.find(L'\0') == std::wstring::npos ? GetFileAttributesW(p.c_str()) : INVALID_FILE_ATTRIBUTES;
        if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY)) return FALSE;   // only an existing file
        SetVideo(p);
        return TRUE;
    }
    case WM_DESTROY:
        KillTimer(h, TIMER_WATCH);
        WTSUnRegisterSessionNotification(h);
        RemoveTrayIcon();
        StopWallpaper();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

// ------------------------------------------------------------------- main --

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    g_inst = inst;
    // Never load DLLs from the current directory. (Our own imports are limited
    // to System32 by /DEPENDENTLOADFLAG in build.bat.)
    SetDllDirectoryW(L"");
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    std::wstring argPath;
    int argc = 0;
    if (LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
        if (argc > 1) {
            wchar_t full[32768];
            DWORD n = GetFullPathNameW(argv[1], ARRAYSIZE(full), full, nullptr);
            if (n > 0 && n < ARRAYSIZE(full)) argPath = full;      // on overflow the buffer holds garbage
        }
        LocalFree(argv);
    }

    // Single instance: hand the new file to the running copy.
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\LiveWallpaper.SingleInstance");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND other = FindWindowW(kCtrlClass, nullptr)) {
            if (!argPath.empty()) {
                COPYDATASTRUCT cds = { 1, (DWORD)(argPath.size() * sizeof(wchar_t)), (void*)argPath.c_str() };
                SendMessageW(other, WM_COPYDATA, 0, (LPARAM)&cds);
            } else {
                PostMessageW(other, WM_COMMAND, ID_CHOOSE, 0);
            }
        }
        return 0;
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    MFStartup(MF_VERSION, MFSTARTUP_LITE);

    WNDCLASSEXW wc = { sizeof(wc) };
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = CtrlProc;  wc.lpszClassName = kCtrlClass;
    RegisterClassExW(&wc);
    wc.lpfnWndProc = VideoProc; wc.lpszClassName = kVideoClass;
    RegisterClassExW(&wc);

    WM_TASKBARCREATED = RegisterWindowMessageW(L"TaskbarCreated");
    g_ctrl = CreateWindowExW(WS_EX_TOOLWINDOW, kCtrlClass, kAppName, WS_POPUP, 0, 0, 0, 0,
                             nullptr, nullptr, inst, nullptr);
    // No message-filter exceptions: sandboxed (low-integrity) programs such as
    // browser processes must not be able to make us open a file of their choosing.

    g_autoPause = RegGetDword(L"AutoPause", 1) != 0;
    std::wstring path = argPath.empty() ? RegGetString(HKEY_CURRENT_USER, kRegKey, L"Video") : argPath;
    if (path.empty() || GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        path.clear();
        if (!PickVideo(nullptr, path)) { DestroyWindow(g_ctrl); MFShutdown(); CoUninitialize(); return 0; }
    }

    AddTrayIcon();
    WTSRegisterSessionNotification(g_ctrl, NOTIFY_FOR_THIS_SESSION);
    HPOWERNOTIFY displayNotify = RegisterPowerSettingNotification(g_ctrl, &kDisplayState, DEVICE_NOTIFY_WINDOW_HANDLE);
    SetTimer(g_ctrl, TIMER_WATCH, 1000, nullptr);
    SetVideo(path);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }

    if (displayNotify) UnregisterPowerSettingNotification(displayNotify);
    MFShutdown();
    CoUninitialize();
    if (mutex) CloseHandle(mutex);
    return 0;
}
