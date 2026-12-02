#include "platform/platform.hpp"

#import <Cocoa/Cocoa.h>
#import <CoreGraphics/CoreGraphics.h>
#import <CoreVideo/CoreVideo.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>

#include <SDL3/SDL.h>

#include <cstring>
#include <mutex>
#include <queue>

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
    ~MacPlatform() override {
        stop_live_capture();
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

    void set_click_through(void* native_handle, bool enabled) override {
        NSWindow* nsWindow = resolve_ns_window(native_handle);
        if (!nsWindow) {
            return;
        }
        [nsWindow setIgnoresMouseEvents:enabled];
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

    HotkeyAction poll_hotkey() override {
        std::lock_guard<std::mutex> lock(hotkey_mutex_);
        if (hotkey_queue_.empty()) {
            return HotkeyAction::NONE;
        }
        HotkeyAction act = hotkey_queue_.front();
        hotkey_queue_.pop();
        return act;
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
        CGImageRef img = capture_main_display_image();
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
    // One-shot screenshot of the main display. CGDisplayCreateImage is gone from
    // the macOS 15 SDK, so this goes through ScreenCaptureKit (macOS 14+) and
    // waits for its async callback. Returns a +1 CGImageRef or nullptr.
    static CGImageRef capture_main_display_image() {
        if (@available(macOS 14.0, *)) {
            __block CGImageRef result = nullptr;
            dispatch_semaphore_t sem = dispatch_semaphore_create(0);
            [SCShareableContent getShareableContentExcludingDesktopWindows:NO
                                                      onScreenWindowsOnly:YES
                                                        completionHandler:^(SCShareableContent* content, NSError* err) {
                SCDisplay* display = nil;
                if (!err) {
                    const CGDirectDisplayID mainId = CGMainDisplayID();
                    for (SCDisplay* d in content.displays) {
                        if (d.displayID == mainId) {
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
                SCContentFilter* filter = [[SCContentFilter alloc] initWithDisplay:display excludingWindows:@[]];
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
