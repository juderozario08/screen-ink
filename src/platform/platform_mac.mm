#include "platform/platform.hpp"

#import <Cocoa/Cocoa.h>
#import <CoreGraphics/CoreGraphics.h>
#import <CoreVideo/CoreVideo.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>

#include <SDL3/SDL.h>

#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <queue>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

@interface ScreenInkStreamOutput : NSObject <SCStreamOutput>
@property (nonatomic, assign) std::mutex* frameMutex;
@property (nonatomic, assign) screen_ink::CaptureFrame* latestFrame;
@property (nonatomic, assign) bool* hasNewFrame;
@end

@implementation ScreenInkStreamOutput
- (void)stream:(SCStream*)stream
didOutputSampleBuffer:(CMSampleBufferRef)sampleBuffer
        ofType:(SCStreamOutputType)type {
    (void)stream;
    if (type != SCStreamOutputTypeScreen || !CMSampleBufferIsValid(sampleBuffer)) {
        return;
    }
    CVImageBufferRef imageBuffer = CMSampleBufferGetImageBuffer(sampleBuffer);
    if (!imageBuffer) {
        return;
    }
    CVPixelBufferLockBaseAddress(imageBuffer, kCVPixelBufferLock_ReadOnly);
    const int width = static_cast<int>(CVPixelBufferGetWidth(imageBuffer));
    const int height = static_cast<int>(CVPixelBufferGetHeight(imageBuffer));
    const size_t bytesPerRow = CVPixelBufferGetBytesPerRow(imageBuffer);
    const uint8_t* src = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddress(imageBuffer));

    if (src && width > 0 && height > 0 && self.frameMutex && self.latestFrame && self.hasNewFrame) {
        std::lock_guard<std::mutex> lock(*self.frameMutex);
        self.latestFrame->width = width;
        self.latestFrame->height = height;
        const size_t rowBytes = static_cast<size_t>(width) * 4u;
        self.latestFrame->bgra_pixels.resize(rowBytes * static_cast<size_t>(height));
        for (int y = 0; y < height; ++y) {
            std::memcpy(self.latestFrame->bgra_pixels.data() + static_cast<size_t>(y) * rowBytes,
                        src + static_cast<size_t>(y) * bytesPerRow,
                        rowBytes);
        }
        *self.hasNewFrame = true;
    }
    CVPixelBufferUnlockBaseAddress(imageBuffer, kCVPixelBufferLock_ReadOnly);
}
@end

namespace screen_ink {

namespace {

// Per-user socket ($TMPDIR is private to the user on macOS) for CLI commands
// such as --quit from the hotkey daemon.
std::string ipc_socket_path() {
    const char* tmp = std::getenv("TMPDIR");
    std::string dir = (tmp && tmp[0]) ? tmp : "/tmp/";
    if (dir.back() != '/') dir += '/';
    return dir + "screen-ink.sock";
}

NSWindow* resolve_ns_window(void* native_handle) {
    if (!native_handle) {
        return nil;
    }
    auto* sdl_win = static_cast<SDL_Window*>(native_handle);
    SDL_PropertiesID props = SDL_GetWindowProperties(sdl_win);
    if (props != 0) {
        void* ptr = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, nullptr);
        if (ptr) {
            return (__bridge NSWindow*)ptr;
        }
    }
    return (__bridge NSWindow*)native_handle;
}

class MacPlatform final : public IPlatform {
public:
    // Created before SDL starts (and activates this app), so this is the app
    // the user was in when screen-ink was started.
    MacPlatform() { remember_frontmost_app(); }

    ~MacPlatform() override {
        stop_live_capture();
        if (ipc_fd_ >= 0) {
            ::close(ipc_fd_);
            ::unlink(ipc_socket_path().c_str());
        }
        if (event_tap_) {
            CGEventTapEnable(event_tap_, false);
            CFRelease(event_tap_);
            event_tap_ = nullptr;
        }
    }

    void configure_overlay_window(void* native_handle) override {
        NSWindow* nsWindow = resolve_ns_window(native_handle);
        if (!nsWindow) {
            return;
        }
        [nsWindow setLevel:NSScreenSaverWindowLevel];
        [nsWindow setOpaque:NO];
        [nsWindow setBackgroundColor:[NSColor clearColor]];
        [nsWindow setCollectionBehavior:
            NSWindowCollectionBehaviorCanJoinAllSpaces |
            NSWindowCollectionBehaviorFullScreenAuxiliary];
    }

    // SDL re-evaluates ignoresMouseEvents on every mouse move over a transparent
    // window (from its window shape), so setting the flag alone is undone at once.
    // A fully transparent shape makes SDL keep ignoring mouse input everywhere.
    void set_click_through(void* native_handle, bool enabled) override {
        auto* sdl_win = static_cast<SDL_Window*>(native_handle);
        NSWindow* nsWindow = resolve_ns_window(native_handle);
        if (!sdl_win || !nsWindow) {
            return;
        }
        if (enabled) {
            if (SDL_Surface* clear = SDL_CreateSurface(1, 1, SDL_PIXELFORMAT_ARGB8888)) {
                SDL_ClearSurface(clear, 0.0f, 0.0f, 0.0f, 0.0f);
                SDL_SetWindowShape(sdl_win, clear);
                SDL_DestroySurface(clear);
            }
        } else {
            SDL_SetWindowShape(sdl_win, nullptr);
            remember_frontmost_app();
        }
        [nsWindow setIgnoresMouseEvents:enabled];
    }

    void yield_focus() override {
        if (![NSApp isActive]) {
            return;
        }
        if (previous_app_ && !previous_app_.terminated) {
            [previous_app_ activateWithOptions:0];
        } else {
            [NSApp deactivate];
        }
    }

    bool register_hotkeys() override {
        if (event_tap_) {
            return true;
        }
        CGEventMask mask = CGEventMaskBit(kCGEventKeyDown);
        event_tap_ = CGEventTapCreate(
            kCGSessionEventTap,
            kCGHeadInsertEventTap,
            kCGEventTapOptionListenOnly,
            mask,
            &MacPlatform::event_tap_callback,
            this);
        if (!event_tap_) {
            return false;
        }
        CFRunLoopSourceRef source = CFMachPortCreateRunLoopSource(kCFAllocatorDefault, event_tap_, 0);
        CFRunLoopAddSource(CFRunLoopGetMain(), source, kCFRunLoopCommonModes);
        CFRelease(source);
        CGEventTapEnable(event_tap_, true);
        return true;
    }

    bool start_ipc_server() override {
        if (ipc_fd_ >= 0) {
            return true;
        }
        const std::string path = ipc_socket_path();
        sockaddr_un addr{};
        if (path.size() >= sizeof(addr.sun_path)) {
            return false;
        }
        const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) {
            return false;
        }
        ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
        ::fcntl(fd, F_SETFD, FD_CLOEXEC);
        addr.sun_family = AF_UNIX;
        std::strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);
        ::unlink(path.c_str());
        if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0 || ::listen(fd, 8) < 0) {
            ::close(fd);
            return false;
        }
        ipc_fd_ = fd;
        return true;
    }

    bool send_cli_command(const std::string& command) override {
        const std::string path = ipc_socket_path();
        sockaddr_un addr{};
        if (path.size() >= sizeof(addr.sun_path)) {
            return false;
        }
        const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) {
            return false;
        }
        addr.sun_family = AF_UNIX;
        std::strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);
        bool ok = false;
        if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
            ok = ::write(fd, command.data(), command.size()) > 0;
        }
        ::close(fd);
        return ok;
    }

    HotkeyAction poll_hotkey() override {
        if (ipc_fd_ >= 0) {
            const int client = ::accept(ipc_fd_, nullptr, nullptr);
            if (client >= 0) {
                char buf[128]{};
                const ssize_t n = ::read(client, buf, sizeof(buf) - 1);
                ::close(client);
                const std::string cmd = n > 0 ? std::string(buf, static_cast<std::size_t>(n)) : "";
                if (cmd.find("--quit") != std::string::npos) return HotkeyAction::QUIT;
                if (cmd.find("--zoom") != std::string::npos) return HotkeyAction::TOGGLE_ZOOM;
                if (cmd.find("--toggle") != std::string::npos) return HotkeyAction::TOGGLE_DRAW;
            }
        }
        std::lock_guard<std::mutex> lock(hotkey_mutex_);
        if (hotkey_queue_.empty()) {
            return HotkeyAction::NONE;
        }
        HotkeyAction act = hotkey_queue_.front();
        hotkey_queue_.pop();
        return act;
    }

    // Remembers the display the window is on (by frame, which works while hidden).
    void select_capture_monitor(void* native_handle) override {
        NSWindow* win = resolve_ns_window(native_handle);
        if (!win) {
            return;
        }
        const NSRect f = win.frame;
        const NSPoint center = NSMakePoint(NSMidX(f), NSMidY(f));
        for (NSScreen* screen in [NSScreen screens]) {
            if (NSPointInRect(center, screen.frame)) {
                NSNumber* num = screen.deviceDescription[@"NSScreenNumber"];
                if (num) capture_display_ = static_cast<CGDirectDisplayID>(num.unsignedIntValue);
                return;
            }
        }
    }

    bool capture_single_frame(CaptureFrame& out) override {
        {
            std::lock_guard<std::mutex> lock(frame_mutex_);
            if (latest_frame_.valid()) {
                out = latest_frame_;
                has_new_frame_ = false;
                return true;
            }
        }
        CGImageRef img = capture_display_image(capture_display_ != 0 ? capture_display_ : CGMainDisplayID());
        if (!img) {
            return false;
        }
        const int w = static_cast<int>(CGImageGetWidth(img));
        const int h = static_cast<int>(CGImageGetHeight(img));
        out.width = w;
        out.height = h;
        out.bgra_pixels.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u);

        CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
        CGContextRef ctx = CGBitmapContextCreate(
            out.bgra_pixels.data(),
            static_cast<size_t>(w),
            static_cast<size_t>(h),
            8,
            static_cast<size_t>(w) * 4u,
            cs,
            static_cast<uint32_t>(kCGImageAlphaPremultipliedFirst) |
                static_cast<uint32_t>(kCGBitmapByteOrder32Little));
        if (ctx) {
            CGContextDrawImage(ctx, CGRectMake(0, 0, w, h), img);
            CGContextRelease(ctx);
        }
        CGColorSpaceRelease(cs);
        CGImageRelease(img);
        return ctx != nullptr;
    }

    bool start_live_capture() override {
        if (@available(macOS 12.3, *)) {
            if (sc_stream_) {
                return true;
            }
            dispatch_semaphore_t sem = dispatch_semaphore_create(0);
            [SCShareableContent getShareableContentExcludingDesktopWindows:NO
                                                      onScreenWindowsOnly:YES
                                                        completionHandler:^(SCShareableContent* content, NSError* err) {
                if (!err && content.displays.count > 0) {
                    SCDisplay* mainDisplay = content.displays.firstObject;
                    SCContentFilter* filter = [[SCContentFilter alloc] initWithDisplay:mainDisplay excludingWindows:@[]];
                    SCStreamConfiguration* config = [[SCStreamConfiguration alloc] init];
                    config.width = mainDisplay.width;
                    config.height = mainDisplay.height;
                    config.pixelFormat = kCVPixelFormatType_32BGRA;
                    config.minimumFrameInterval = CMTimeMake(1, 60);

                    stream_output_ = [[ScreenInkStreamOutput alloc] init];
                    stream_output_.frameMutex = &frame_mutex_;
                    stream_output_.latestFrame = &latest_frame_;
                    stream_output_.hasNewFrame = &has_new_frame_;

                    sc_stream_ = [[SCStream alloc] initWithFilter:filter configuration:config delegate:nil];
                    NSError* addErr = nil;
                    [sc_stream_ addStreamOutput:stream_output_
                                           type:SCStreamOutputTypeScreen
                             sampleHandlerQueue:dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0)
                                          error:&addErr];
                    if (!addErr) {
                        [sc_stream_ startCaptureWithCompletionHandler:^(NSError* startErr) {
                            (void)startErr;
                        }];
                    }
                }
                dispatch_semaphore_signal(sem);
            }];
            dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 500 * NSEC_PER_MSEC));
            return sc_stream_ != nil;
        }
        return false;
    }

    void stop_live_capture() override {
        if (@available(macOS 12.3, *)) {
            if (sc_stream_) {
                [sc_stream_ stopCaptureWithCompletionHandler:^(NSError* err) {
                    (void)err;
                }];
                sc_stream_ = nil;
                stream_output_ = nil;
            }
        }
    }

    bool get_latest_frame(CaptureFrame& out) override {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        if (!has_new_frame_ || !latest_frame_.valid()) {
            return false;
        }
        out = latest_frame_;
        has_new_frame_ = false;
        return true;
    }

    float get_dpi_scale() const override {
        NSScreen* mainScreen = [NSScreen mainScreen];
        return mainScreen ? static_cast<float>(mainScreen.backingScaleFactor) : 1.0f;
    }

private:
    // The app to hand keyboard focus back to when the overlay steps aside.
    void remember_frontmost_app() {
        NSRunningApplication* front = [[NSWorkspace sharedWorkspace] frontmostApplication];
        if (front && front.processIdentifier != getpid()) {
            previous_app_ = front;
        }
    }

    // One-shot screenshot of a display, without this app's own windows.
    // CGDisplayCreateImage is gone from the macOS 15 SDK, so this goes through
    // ScreenCaptureKit (macOS 14+) and waits for its async callback. Returns a +1
    // CGImageRef or nullptr.
    static CGImageRef capture_display_image(CGDirectDisplayID wanted) {
        if (@available(macOS 14.0, *)) {
            __block CGImageRef result = nullptr;
            dispatch_semaphore_t sem = dispatch_semaphore_create(0);
            [SCShareableContent getShareableContentExcludingDesktopWindows:NO
                                                      onScreenWindowsOnly:YES
                                                        completionHandler:^(SCShareableContent* content, NSError* err) {
                SCDisplay* display = nil;
                if (!err) {
                    for (SCDisplay* d in content.displays) {
                        if (d.displayID == wanted) {
                            display = d;
                            break;
                        }
                    }
                    if (!display) {
                        display = content.displays.firstObject;
                    }
                }
                if (!display) {
                    dispatch_semaphore_signal(sem);
                    return;
                }
                // Leave out the overlays themselves, whether or not they are hidden yet.
                NSMutableArray<SCRunningApplication*>* self_apps = [NSMutableArray array];
                for (SCRunningApplication* app in content.applications) {
                    if (app.processID == getpid()) [self_apps addObject:app];
                }
                SCContentFilter* filter = [[SCContentFilter alloc] initWithDisplay:display
                                                             excludingApplications:self_apps
                                                                  exceptingWindows:@[]];
                SCStreamConfiguration* config = [[SCStreamConfiguration alloc] init];
                const CGFloat scale = filter.pointPixelScale;
                config.width = static_cast<size_t>(filter.contentRect.size.width * scale);
                config.height = static_cast<size_t>(filter.contentRect.size.height * scale);
                config.pixelFormat = kCVPixelFormatType_32BGRA;
                config.showsCursor = NO;
                [SCScreenshotManager captureImageWithFilter:filter
                                              configuration:config
                                          completionHandler:^(CGImageRef image, NSError* capErr) {
                    if (!capErr && image) {
                        result = CGImageRetain(image);
                    }
                    dispatch_semaphore_signal(sem);
                }];
            }];
            dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC));
            return result;
        }
        return nullptr;
    }

    static CGEventRef event_tap_callback(CGEventTapProxy proxy,
                                         CGEventType type,
                                         CGEventRef event,
                                         void* refcon) {
        (void)proxy;
        if (type == kCGEventKeyDown && refcon) {
            auto* self = static_cast<MacPlatform*>(refcon);
            CGEventFlags flags = CGEventGetFlags(event);
            const bool ctrl_alt = (flags & kCGEventFlagMaskControl) && (flags & kCGEventFlagMaskAlternate);
            if (ctrl_alt) {
                CGKeyCode code = static_cast<CGKeyCode>(
                    CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode));
                std::lock_guard<std::mutex> lock(self->hotkey_mutex_);
                if (code == 2) {
                    self->hotkey_queue_.push(HotkeyAction::TOGGLE_DRAW);
                } else if (code == 6) {
                    self->hotkey_queue_.push(HotkeyAction::TOGGLE_ZOOM);
                }
            }
        }
        return event;
    }

    CFMachPortRef event_tap_ = nullptr;
    int ipc_fd_ = -1;
    NSRunningApplication* previous_app_ = nil;
    CGDirectDisplayID capture_display_ = 0;
    std::mutex hotkey_mutex_;
    std::queue<HotkeyAction> hotkey_queue_;

    std::mutex frame_mutex_;
    CaptureFrame latest_frame_;
    bool has_new_frame_ = false;

    SCStream* sc_stream_ = nil;
    ScreenInkStreamOutput* stream_output_ = nil;
};

} // namespace

std::unique_ptr<IPlatform> create_platform() {
    return std::make_unique<MacPlatform>();
}

} // namespace screen_ink
