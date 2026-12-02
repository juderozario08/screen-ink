#include "platform/platform.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <dxgi1_2.h>

#include <SDL3/SDL.h>

#include <atomic>
#include <cstring>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>

namespace screen_ink {

namespace {

template <typename T>
class ComPtr {
public:
    ComPtr() = default;
    ~ComPtr() { reset(); }
    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;
    ComPtr(ComPtr&& other) noexcept : ptr_(std::exchange(other.ptr_, nullptr)) {}
    ComPtr& operator=(ComPtr&& other) noexcept {
        if (this != &other) {
            reset();
            ptr_ = std::exchange(other.ptr_, nullptr);
        }
        return *this;
    }

    void reset() {
        if (ptr_ != nullptr) {
            ptr_->Release();
            ptr_ = nullptr;
        }
    }

    T* get() const { return ptr_; }
    T** put() {
        reset();
        return &ptr_;
    }
    void** put_void() {
        reset();
        return reinterpret_cast<void**>(&ptr_);
    }
    T* operator->() const { return ptr_; }
    explicit operator bool() const { return ptr_ != nullptr; }

private:
    T* ptr_ = nullptr;
};

constexpr int kHotkeyDrawId = 1;
constexpr int kHotkeyZoomId = 2;
constexpr const char* kPipeName = "\\\\.\\pipe\\screen-ink-ipc";

HWND resolve_hwnd(void* native_handle) {
    if (native_handle == nullptr) {
        return nullptr;
    }
    if (IsWindow(static_cast<HWND>(native_handle))) {
        return static_cast<HWND>(native_handle);
    }
    auto* sdl_win = static_cast<SDL_Window*>(native_handle);
    SDL_PropertiesID props = SDL_GetWindowProperties(sdl_win);
    if (props != 0) {
        return static_cast<HWND>(
            SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
    }
    return nullptr;
}

RECT monitor_rect(HMONITOR monitor) {
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (monitor != nullptr && GetMonitorInfoW(monitor, &mi)) {
        return mi.rcMonitor;
    }
    RECT r{};
    r.left = GetSystemMetrics(SM_XVIRTUALSCREEN);
    r.top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    r.right = r.left + GetSystemMetrics(SM_CXVIRTUALSCREEN);
    r.bottom = r.top + GetSystemMetrics(SM_CYVIRTUALSCREEN);
    return r;
}

bool capture_gdi(HMONITOR monitor, CaptureFrame& out) {
    const RECT r = monitor_rect(monitor);
    const int x = r.left;
    const int y = r.top;
    const int w = r.right - r.left;
    const int h = r.bottom - r.top;
    if (w <= 0 || h <= 0) {
        return false;
    }

    HDC screen_dc = GetDC(nullptr);
    if (!screen_dc) {
        return false;
    }
    HDC mem_dc = CreateCompatibleDC(screen_dc);
    HBITMAP bmp = CreateCompatibleBitmap(screen_dc, w, h);
    if (!mem_dc || !bmp) {
        if (bmp) DeleteObject(bmp);
        if (mem_dc) DeleteDC(mem_dc);
        ReleaseDC(nullptr, screen_dc);
        return false;
    }

    HGDIOBJ old_obj = SelectObject(mem_dc, bmp);
    BitBlt(mem_dc, 0, 0, w, h, screen_dc, x, y, SRCCOPY | CAPTUREBLT);

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    out.width = w;
    out.height = h;
    out.bgra_pixels.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u);
    const int lines = GetDIBits(mem_dc, bmp, 0, static_cast<UINT>(h),
                                out.bgra_pixels.data(), &bmi, DIB_RGB_COLORS);

    SelectObject(mem_dc, old_obj);
    DeleteObject(bmp);
    DeleteDC(mem_dc);
    ReleaseDC(nullptr, screen_dc);
    return lines > 0;
}

// A 32-bit bottom-up DIB section used as the source of UpdateLayeredWindow.
struct Dib {
    HDC dc = nullptr;
    HBITMAP bmp = nullptr;
    HGDIOBJ old = nullptr;
    std::uint8_t* bits = nullptr;
    int width = 0;
    int height = 0;

    bool ensure(int w, int h) {
        if (bmp != nullptr && w == width && h == height) {
            return true;
        }
        release();
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = w;
        bmi.bmiHeader.biHeight = h; // positive: bottom-up, matching glReadPixels
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        dc = CreateCompatibleDC(nullptr);
        void* raw = nullptr;
        bmp = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &raw, nullptr, 0);
        if (dc == nullptr || bmp == nullptr || raw == nullptr) {
            release();
            return false;
        }
        old = SelectObject(dc, bmp);
        bits = static_cast<std::uint8_t*>(raw);
        width = w;
        height = h;
        return true;
    }

    void release() {
        if (dc != nullptr && old != nullptr) SelectObject(dc, old);
        if (bmp != nullptr) DeleteObject(bmp);
        if (dc != nullptr) DeleteDC(dc);
        dc = nullptr;
        bmp = nullptr;
        old = nullptr;
        bits = nullptr;
        width = height = 0;
    }
};

class WinPlatform final : public IPlatform {
public:
    ~WinPlatform() override {
        stop_live_capture();
        stop_ipc_server();
        if (hotkeys_registered_) {
            SDL_SetWindowsMessageHook(nullptr, nullptr);
            UnregisterHotKey(nullptr, kHotkeyDrawId);
            UnregisterHotKey(nullptr, kHotkeyZoomId);
        }
        for (auto& [hwnd, dib] : dibs_) {
            dib.release();
        }
    }

    // Overlays are per-pixel-alpha layered windows fed by UpdateLayeredWindow (see
    // begin_cpu_frame). The usual alternative, a GL window made transparent with DWM
    // blur-behind, depends on the GPU driver's present path: on some multi-monitor
    // AMD setups it shows solid black, and windows that exactly cover a monitor get
    // promoted to "fullscreen" and lose transparency. Layered windows avoid both.
    void configure_overlay_window(void* native_handle) override {
        HWND hwnd = resolve_hwnd(native_handle);
        if (!hwnd) {
            return;
        }
        // Undo the blur-behind SDL applies for SDL_WINDOW_TRANSPARENT; it does not
        // mix with layered windows.
        DWM_BLURBEHIND bb{};
        bb.dwFlags = DWM_BB_ENABLE;
        bb.fEnable = FALSE;
        DwmEnableBlurBehindWindow(hwnd, &bb);

        LONG_PTR ex_style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        // Layered for per-pixel alpha; tool window so overlays stay out of the
        // taskbar and Alt+Tab.
        ex_style |= WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW;
        ex_style &= ~static_cast<LONG_PTR>(WS_EX_APPWINDOW);
        SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex_style);
        SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }

    void set_click_through(void* native_handle, bool enabled) override {
        HWND hwnd = resolve_hwnd(native_handle);
        if (!hwnd) {
            return;
        }
        // Must stay layered: SetLayeredWindowAttributes / removing WS_EX_LAYERED would
        // stop UpdateLayeredWindow from working. WS_EX_TRANSPARENT alone makes the
        // window ignore the mouse.
        LONG_PTR ex_style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        if (enabled) {
            ex_style |= WS_EX_TRANSPARENT;
        } else {
            ex_style &= ~static_cast<LONG_PTR>(WS_EX_TRANSPARENT);
        }
        ex_style |= WS_EX_LAYERED | WS_EX_TOPMOST;
        SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex_style);
        SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }

    bool presents_from_cpu() const override { return true; }

    std::uint8_t* begin_cpu_frame(void* native_handle, int width, int height) override {
        HWND hwnd = resolve_hwnd(native_handle);
        if (!hwnd || width <= 0 || height <= 0) {
            return nullptr;
        }
        Dib& dib = dibs_[hwnd];
        if (!dib.ensure(width, height)) {
            dibs_.erase(hwnd);
            return nullptr;
        }
        return dib.bits;
    }

    void end_cpu_frame(void* native_handle) override {
        HWND hwnd = resolve_hwnd(native_handle);
        auto it = dibs_.find(hwnd);
        if (it == dibs_.end()) {
            return;
        }
        Dib& dib = it->second;
        SIZE size{dib.width, dib.height};
        POINT src{0, 0};
        BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        // pptDst = nullptr keeps the window where it is.
        UpdateLayeredWindow(hwnd, nullptr, nullptr, &size, dib.dc, &src, 0, &blend, ULW_ALPHA);
    }

    void forget_window(void* native_handle) override {
        HWND hwnd = resolve_hwnd(native_handle);
        auto it = dibs_.find(hwnd);
        if (it != dibs_.end()) {
            it->second.release();
            dibs_.erase(it);
        }
    }

    // Hands the foreground to the topmost normal window below the overlays (the one
    // the user was working in), so typing goes there again without a click.
    void yield_focus() override {
        HWND fg = GetForegroundWindow();
        DWORD fg_pid = 0;
        GetWindowThreadProcessId(fg, &fg_pid);
        if (fg == nullptr || fg_pid != GetCurrentProcessId()) {
            return; // someone else already has it
        }
        for (HWND h = GetTopWindow(nullptr); h != nullptr; h = GetWindow(h, GW_HWNDNEXT)) {
            DWORD pid = 0;
            GetWindowThreadProcessId(h, &pid);
            if (pid == GetCurrentProcessId() || !IsWindowVisible(h) || IsIconic(h)) {
                continue;
            }
            const LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
            if ((ex & WS_EX_TOOLWINDOW) != 0 || (ex & WS_EX_NOACTIVATE) != 0 ||
                GetWindow(h, GW_OWNER) != nullptr) {
                continue;
            }
            RECT r{};
            if (!GetWindowRect(h, &r) || r.right - r.left <= 0 || r.bottom - r.top <= 0) {
                continue;
            }
            SetForegroundWindow(h);
            return;
        }
    }

    bool register_hotkeys() override {
        if (hotkeys_registered_) {
            return true;
        }
        SDL_SetWindowsMessageHook(&WinPlatform::windows_message_hook, this);
        BOOL ok1 = RegisterHotKey(nullptr, kHotkeyDrawId, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 0x44);
        BOOL ok2 = RegisterHotKey(nullptr, kHotkeyZoomId, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 0x5A);
        hotkeys_registered_ = (ok1 != FALSE) || (ok2 != FALSE);
        return hotkeys_registered_;
    }

    HotkeyAction poll_hotkey() override {
        {
            std::lock_guard<std::mutex> lock(ipc_mutex_);
            if (!hotkey_queue_.empty()) {
                HotkeyAction act = hotkey_queue_.front();
                hotkey_queue_.pop();
                return act;
            }
        }

        MSG msg{};
        while (PeekMessageW(&msg, nullptr, WM_HOTKEY, WM_HOTKEY, PM_REMOVE)) {
            if (msg.wParam == kHotkeyDrawId) {
                return HotkeyAction::TOGGLE_DRAW;
            }
            if (msg.wParam == kHotkeyZoomId) {
                return HotkeyAction::TOGGLE_ZOOM;
            }
        }
        return HotkeyAction::NONE;
    }

    void select_capture_monitor(void* native_handle) override {
        HWND hwnd = resolve_hwnd(native_handle);
        HMONITOR monitor = hwnd ? MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST) : nullptr;
        if (monitor != capture_monitor_) {
            release_dxgi();
            last_frame_ = CaptureFrame{};
            capture_monitor_ = monitor;
        }
    }

    bool capture_single_frame(CaptureFrame& out) override {
        // Let DWM finish composing the frame in which the overlay was hidden, so
        // the overlay itself is not in the capture.
        DwmFlush();
        // GDI first: a freshly created DXGI duplication often hands back an empty
        // (all-black) first frame, which made zoom show a blank background.
        if (capture_gdi(capture_monitor_, out)) {
            return true;
        }
        const bool ok = acquire_dxgi_frame(out, 100);
        if (!live_active_) {
            release_dxgi();
        }
        return ok;
    }

    bool start_live_capture() override {
        live_active_ = true;
        return init_dxgi();
    }

    void stop_live_capture() override {
        live_active_ = false;
        release_dxgi();
    }

    bool get_latest_frame(CaptureFrame& out) override {
        if (!live_active_) {
            return false;
        }
        return acquire_dxgi_frame(out, 0);
    }

    float get_dpi_scale() const override {
        HDC hdc = GetDC(nullptr);
        float scale = 1.0f;
        if (hdc) {
            int dpi_x = GetDeviceCaps(hdc, LOGPIXELSX);
            if (dpi_x > 0) {
                scale = static_cast<float>(dpi_x) / 96.0f;
            }
            ReleaseDC(nullptr, hdc);
        }
        return scale;
    }

    bool start_ipc_server() override {
        if (ipc_running_.exchange(true)) {
            return true;
        }
        ipc_thread_ = std::thread([this]() { ipc_server_loop(); });
        return true;
    }

    bool send_cli_command(const std::string& command) override {
        if (!WaitNamedPipeA(kPipeName, 200)) {
            return false;
        }
        HANDLE pipe = CreateFileA(kPipeName, GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) {
            return false;
        }
        DWORD written = 0;
        BOOL ok = WriteFile(pipe, command.data(), static_cast<DWORD>(command.size()), &written, nullptr);
        CloseHandle(pipe);
        return ok != FALSE;
    }

private:
    bool init_dxgi() {
        if (duplication_) {
            return true;
        }

        // Find the adapter/output that drives the selected monitor. The D3D device
        // must be created on that same adapter for DuplicateOutput to succeed.
        ComPtr<IDXGIFactory1> factory;
        HRESULT hr = CreateDXGIFactory1(__uuidof(IDXGIFactory1), factory.put_void());
        if (FAILED(hr)) {
            return false;
        }
        ComPtr<IDXGIAdapter1> adapter;
        ComPtr<IDXGIOutput> output;
        for (UINT ai = 0; !output; ++ai) {
            ComPtr<IDXGIAdapter1> candidate;
            if (factory->EnumAdapters1(ai, candidate.put()) == DXGI_ERROR_NOT_FOUND) {
                break;
            }
            for (UINT oi = 0;; ++oi) {
                ComPtr<IDXGIOutput> out;
                if (candidate->EnumOutputs(oi, out.put()) == DXGI_ERROR_NOT_FOUND) {
                    break;
                }
                DXGI_OUTPUT_DESC desc{};
                out->GetDesc(&desc);
                const bool wanted = (capture_monitor_ == nullptr) ? desc.AttachedToDesktop
                                                                  : (desc.Monitor == capture_monitor_);
                if (wanted) {
                    output = std::move(out);
                    adapter = std::move(candidate);
                    break;
                }
            }
        }
        if (!output) {
            return false;
        }

        const D3D_FEATURE_LEVEL levels[] = {
            D3D_FEATURE_LEVEL_11_1,
            D3D_FEATURE_LEVEL_11_0,
            D3D_FEATURE_LEVEL_10_1,
        };
        D3D_FEATURE_LEVEL achieved{};
        hr = D3D11CreateDevice(
            adapter.get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
            levels, static_cast<UINT>(sizeof(levels) / sizeof(levels[0])),
            D3D11_SDK_VERSION, d3d_device_.put(), &achieved, d3d_context_.put());
        if (FAILED(hr)) {
            release_dxgi();
            return false;
        }

        ComPtr<IDXGIOutput1> output1;
        hr = output->QueryInterface(__uuidof(IDXGIOutput1), output1.put_void());
        if (FAILED(hr)) {
            release_dxgi();
            return false;
        }

        hr = output1->DuplicateOutput(d3d_device_.get(), duplication_.put());
        if (FAILED(hr)) {
            release_dxgi();
            return false;
        }
        return true;
    }

    void release_dxgi() {
        staging_tex_.reset();
        duplication_.reset();
        d3d_context_.reset();
        d3d_device_.reset();
        staging_w_ = 0;
        staging_h_ = 0;
    }

    bool acquire_dxgi_frame(CaptureFrame& out, UINT timeout_ms) {
        if (!init_dxgi()) {
            return false;
        }

        DXGI_OUTDUPL_FRAME_INFO info{};
        ComPtr<IDXGIResource> resource;
        HRESULT hr = duplication_->AcquireNextFrame(timeout_ms, &info, resource.put());
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
            return false;
        }
        if (hr == DXGI_ERROR_ACCESS_LOST || FAILED(hr)) {
            release_dxgi();
            return false;
        }

        ComPtr<ID3D11Texture2D> frame_tex;
        hr = resource->QueryInterface(__uuidof(ID3D11Texture2D), frame_tex.put_void());
        if (FAILED(hr)) {
            duplication_->ReleaseFrame();
            return false;
        }

        D3D11_TEXTURE2D_DESC desc{};
        frame_tex->GetDesc(&desc);

        if (!staging_tex_ || staging_w_ != static_cast<int>(desc.Width) ||
            staging_h_ != static_cast<int>(desc.Height)) {
            D3D11_TEXTURE2D_DESC sdesc{};
            sdesc.Width = desc.Width;
            sdesc.Height = desc.Height;
            sdesc.MipLevels = 1;
            sdesc.ArraySize = 1;
            sdesc.Format = desc.Format;
            sdesc.SampleDesc.Count = 1;
            sdesc.Usage = D3D11_USAGE_STAGING;
            sdesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(d3d_device_->CreateTexture2D(&sdesc, nullptr, staging_tex_.put()))) {
                duplication_->ReleaseFrame();
                return false;
            }
            staging_w_ = static_cast<int>(desc.Width);
            staging_h_ = static_cast<int>(desc.Height);
        }

        d3d_context_->CopyResource(staging_tex_.get(), frame_tex.get());
        duplication_->ReleaseFrame();

        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(d3d_context_->Map(staging_tex_.get(), 0, D3D11_MAP_READ, 0, &mapped))) {
            return false;
        }

        out.width = staging_w_;
        out.height = staging_h_;
        const std::size_t row_bytes = static_cast<std::size_t>(out.width) * 4u;
        out.bgra_pixels.resize(row_bytes * static_cast<std::size_t>(out.height));
        const auto* src_base = static_cast<const std::uint8_t*>(mapped.pData);
        for (int row = 0; row < out.height; ++row) {
            std::memcpy(out.bgra_pixels.data() + static_cast<std::size_t>(row) * row_bytes,
                        src_base + static_cast<std::size_t>(row) * mapped.RowPitch,
                        row_bytes);
        }
        d3d_context_->Unmap(staging_tex_.get(), 0);

        last_frame_ = out;
        return true;
    }

    void stop_ipc_server() {
        if (!ipc_running_.exchange(false)) {
            return;
        }
        HANDLE wake = CreateFileA(kPipeName, GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (wake != INVALID_HANDLE_VALUE) {
            CloseHandle(wake);
        }
        if (ipc_thread_.joinable()) {
            ipc_thread_.join();
        }
    }

    void ipc_server_loop() {
        while (ipc_running_.load()) {
            HANDLE pipe = CreateNamedPipeA(
                kPipeName, PIPE_ACCESS_INBOUND,
                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                1, 256, 256, 0, nullptr);
            if (pipe == INVALID_HANDLE_VALUE) {
                Sleep(100);
                continue;
            }
            BOOL connected = ConnectNamedPipe(pipe, nullptr) ? TRUE : (GetLastError() == ERROR_PIPE_CONNECTED);
            if (connected && ipc_running_.load()) {
                char buf[128]{};
                DWORD bytes_read = 0;
                if (ReadFile(pipe, buf, sizeof(buf) - 1, &bytes_read, nullptr) && bytes_read > 0) {
                    std::string cmd(buf, bytes_read);
                    std::lock_guard<std::mutex> lock(ipc_mutex_);
                    if (cmd.find("--quit") != std::string::npos) {
                        hotkey_queue_.push(HotkeyAction::QUIT);
                    } else if (cmd.find("--zoom") != std::string::npos) {
                        hotkey_queue_.push(HotkeyAction::TOGGLE_ZOOM);
                    } else if (cmd.find("--toggle") != std::string::npos) {
                        hotkey_queue_.push(HotkeyAction::TOGGLE_DRAW);
                    }
                }
            }
            DisconnectNamedPipe(pipe);
            CloseHandle(pipe);
        }
    }

    static bool SDLCALL windows_message_hook(void* userdata, MSG* msg) {
        if (userdata && msg && msg->message == WM_HOTKEY) {
            auto* self = static_cast<WinPlatform*>(userdata);
            std::lock_guard<std::mutex> lock(self->ipc_mutex_);
            if (msg->wParam == kHotkeyDrawId) {
                self->hotkey_queue_.push(HotkeyAction::TOGGLE_DRAW);
                return false;
            }
            if (msg->wParam == kHotkeyZoomId) {
                self->hotkey_queue_.push(HotkeyAction::TOGGLE_ZOOM);
                return false;
            }
        }
        return true;
    }

    bool hotkeys_registered_ = false;
    bool live_active_ = false;
    HMONITOR capture_monitor_ = nullptr;
    std::unordered_map<HWND, Dib> dibs_;

    ComPtr<ID3D11Device> d3d_device_;
    ComPtr<ID3D11DeviceContext> d3d_context_;
    ComPtr<IDXGIOutputDuplication> duplication_;
    ComPtr<ID3D11Texture2D> staging_tex_;
    int staging_w_ = 0;
    int staging_h_ = 0;
    CaptureFrame last_frame_;

    std::atomic<bool> ipc_running_{false};
    std::thread ipc_thread_;
    std::mutex ipc_mutex_;
    std::queue<HotkeyAction> hotkey_queue_;
};

} // namespace

std::unique_ptr<IPlatform> create_platform() {
    return std::make_unique<WinPlatform>();
}

} // namespace screen_ink
