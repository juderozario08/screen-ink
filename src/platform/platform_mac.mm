#include "platform/platform.hpp"

#import <Carbon/Carbon.h>
#import <Cocoa/Cocoa.h>
#import <CoreGraphics/CoreGraphics.h>
#import <CoreVideo/CoreVideo.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>

#include <SDL3/SDL.h>

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <dlfcn.h>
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

// Which Space a monitor shows. macOS has no public API for this; these private
// SkyLight/CoreGraphics functions are what window managers (yabai, AltTab,
// Rectangle) use. Looked up at runtime: if a macOS release drops them, every
// desktop just shares one drawing.
class SpaceQuery {
public:
    SpaceQuery() {
        main_connection_ = reinterpret_cast<MainConnectionFn>(dlsym(RTLD_DEFAULT, "CGSMainConnectionID"));
        display_space_ = reinterpret_cast<DisplaySpaceFn>(dlsym(RTLD_DEFAULT, "CGSManagedDisplayGetCurrentSpace"));
        active_space_ = reinterpret_cast<ActiveSpaceFn>(dlsym(RTLD_DEFAULT, "CGSGetActiveSpace"));
        display_uuid_ = reinterpret_cast<DisplayUuidFn>(dlsym(RTLD_DEFAULT, "CGDisplayCreateUUIDFromDisplayID"));
    }

    // The current Space on `display`, or 0 if it can't be told.
    std::uint64_t space_for_display(CGDirectDisplayID display) const {
        if (!main_connection_) {
            return 0;
        }
        const int cid = main_connection_();
        std::uint64_t space = 0;
        // With "Displays have separate Spaces" (the default) each monitor has
        // its own current Space, named by the display's UUID.
        if (display_space_ && display_uuid_ && display != 0) {
            if (CFUUIDRef uuid = display_uuid_(display)) {
                if (CFStringRef name = CFUUIDCreateString(kCFAllocatorDefault, uuid)) {
                    space = display_space_(cid, name);
                    CFRelease(name);
                }
                CFRelease(uuid);
            }
        }
        if (space == 0 && active_space_) {
            space = active_space_(cid);
        }
        return space;
    }

private:
    using MainConnectionFn = int (*)();
    using DisplaySpaceFn = std::uint64_t (*)(int, CFStringRef);
    using ActiveSpaceFn = std::uint64_t (*)(int);
    using DisplayUuidFn = CFUUIDRef (*)(CGDirectDisplayID);
    MainConnectionFn main_connection_ = nullptr;
    DisplaySpaceFn display_space_ = nullptr;
    ActiveSpaceFn active_space_ = nullptr;
    DisplayUuidFn display_uuid_ = nullptr;
};

class MacPlatform final : public IPlatform {
public:
    // Created before SDL starts (and activates this app), so this is the app
    // the user was in when screen-ink was started.
    MacPlatform() {
        remember_frontmost_app();
        // Keep track of the app the user is in, so Esc gives keyboard focus back
        // to the app they last used, not the one in front when the toolbar showed.
        activate_observer_ = [[[NSWorkspace sharedWorkspace] notificationCenter]
            addObserverForName:NSWorkspaceDidActivateApplicationNotification
                        object:nil
                         queue:nil
                    usingBlock:^(NSNotification* note) {
                        NSRunningApplication* app = note.userInfo[NSWorkspaceApplicationKey];
                        if (app && app.processIdentifier != getpid()) {
                            previous_app_ = app;
                        }
                    }];
        // Delivered on the main thread when any monitor switches Space
        // (desktops and full-screen apps alike).
        std::atomic<bool>* flag = &space_changed_;
        space_observer_ = [[[NSWorkspace sharedWorkspace] notificationCenter]
            addObserverForName:NSWorkspaceActiveSpaceDidChangeNotification
                        object:nil
                         queue:nil
                    usingBlock:^(NSNotification*) {
                        flag->store(true);
                    }];
    }

    ~MacPlatform() override {
        set_escape_hotkey(false);
        if (escape_handler_) RemoveEventHandler(escape_handler_);
        for (id observer : {space_observer_, activate_observer_}) {
            if (observer) [[[NSWorkspace sharedWorkspace] notificationCenter] removeObserver:observer];
        }
        stop_live_capture();
        if (ipc_fd_ >= 0) {
            ::close(ipc_fd_);
            ::unlink(ipc_socket_path().c_str());
        }
    }

    void configure_overlay_window(void* native_handle) override {
        NSWindow* nsWindow = resolve_ns_window(native_handle);
        if (!nsWindow) {
            return;
        }
        // An accessory app (no Dock icon or menu bar, like other overlays): its
        // windows may sit on top of other apps' full-screen Spaces, and starting
        // or activating it doesn't switch Spaces. It can still take keyboard focus.
        if (NSApp.activationPolicy != NSApplicationActivationPolicyAccessory) {
            [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        }
        [nsWindow setLevel:NSScreenSaverWindowLevel];
        [nsWindow setOpaque:NO];
        [nsWindow setBackgroundColor:[NSColor clearColor]];
        // On every Space, including full-screen ones, and left in place by
        // Mission Control and Cmd+` window cycling.
        [nsWindow setCollectionBehavior:
            NSWindowCollectionBehaviorCanJoinAllSpaces |
            NSWindowCollectionBehaviorFullScreenAuxiliary |
            NSWindowCollectionBehaviorStationary |
            NSWindowCollectionBehaviorIgnoresCycle];
        [nsWindow setHidesOnDeactivate:NO];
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
            // Drop the shape. (SDL_SetWindowShape(win, nullptr) fails without
            // removing it, which left the window ignoring every click.)
            SDL_ClearProperty(SDL_GetWindowProperties(sdl_win), SDL_PROP_WINDOW_SHAPE_POINTER);
            remember_frontmost_app();
        }
        [nsWindow setIgnoresMouseEvents:enabled];
        if (!enabled && nsWindow.visible) {
            // Take keyboard focus back from the app Esc handed it to. macOS may
            // refuse this; then the first click on the overlay does it (and,
            // with click-through enabled, also draws).
            if (@available(macOS 14.0, *)) {
                [NSApp activate];
            } else {
                [NSApp activateIgnoringOtherApps:YES];
            }
            [nsWindow makeKeyAndOrderFront:nil];
        }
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

    std::uint64_t current_space(void* native_handle) override {
        NSWindow* nsWindow = resolve_ns_window(native_handle);
        NSScreen* screen = nsWindow ? nsWindow.screen : nil;
        if (!screen) screen = [NSScreen mainScreen];
        NSNumber* number = screen.deviceDescription[@"NSScreenNumber"];
        return spaces_.space_for_display(number ? number.unsignedIntValue : 0);
    }

    bool take_space_changed() override {
        return space_changed_.exchange(false);
    }

    void set_escape_hotkey(bool enabled) override {
        if (enabled == (escape_hotkey_ != nullptr)) {
            return;
        }
        if (!enabled) {
            UnregisterEventHotKey(escape_hotkey_);
            escape_hotkey_ = nullptr;
            return;
        }
        if (!escape_handler_) {
            EventTypeSpec spec{kEventClassKeyboard, kEventHotKeyPressed};
            InstallEventHandler(GetApplicationEventTarget(), &MacPlatform::on_escape_hotkey, 1, &spec, this,
                                &escape_handler_);
        }
        // Carbon hot keys need no Accessibility permission. Esc is only taken
        // while the toolbar shows (the overlay covers the screen then anyway).
        const EventHotKeyID hk_id{'SIEs', 1};
        if (RegisterEventHotKey(kVK_Escape, 0, hk_id, GetApplicationEventTarget(), 0, &escape_hotkey_) != noErr) {
            escape_hotkey_ = nullptr; // Esc still works while the overlay has focus
        }
    }

    bool register_hotkeys() override {
        return true; // commands arrive over the IPC socket (start_ipc_server)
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
        if (!pending_.empty()) {
            const HotkeyAction act = pending_.front();
            pending_.pop();
            return act;
        }
        if (ipc_fd_ >= 0) {
            const int client = ::accept(ipc_fd_, nullptr, nullptr);
            if (client >= 0) {
                char buf[128]{};
                const ssize_t n = ::read(client, buf, sizeof(buf) - 1);
                ::close(client);
                const std::string cmd = n > 0 ? std::string(buf, static_cast<std::size_t>(n)) : "";
                if (cmd.find("--show-hide") != std::string::npos) return HotkeyAction::TOGGLE_DRAW;
                if (cmd.find("--quit") != std::string::npos) return HotkeyAction::QUIT;
                if (cmd.find("--zoom") != std::string::npos) return HotkeyAction::TOGGLE_ZOOM;
                if (cmd.find("--toggle") != std::string::npos) return HotkeyAction::TOGGLE_DRAW;
            }
        }
        return HotkeyAction::NONE;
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
    static OSStatus on_escape_hotkey(EventHandlerCallRef, EventRef event, void* userdata) {
        EventHotKeyID id{};
        if (GetEventParameter(event, kEventParamDirectObject, typeEventHotKeyID, nullptr, sizeof(id), nullptr,
                              &id) != noErr || id.signature != 'SIEs') {
            return eventNotHandledErr;
        }
        static_cast<MacPlatform*>(userdata)->pending_.push(HotkeyAction::ESCAPE);
        return noErr;
    }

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

    int ipc_fd_ = -1;
    NSRunningApplication* previous_app_ = nil;
    SpaceQuery spaces_;
    std::atomic<bool> space_changed_{false};
    id space_observer_ = nil;
    id activate_observer_ = nil;
    EventHotKeyRef escape_hotkey_ = nullptr;
    EventHandlerRef escape_handler_ = nullptr;
    std::queue<HotkeyAction> pending_; // Esc presses from the hot key, main thread only
    CGDirectDisplayID capture_display_ = 0;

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
