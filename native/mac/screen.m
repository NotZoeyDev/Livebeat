// The output in a window of its own, or full screen on a projector. It shows copies of finished frames and
// draws on its own thread, so nothing that happens to it can hold up the show.
#import "../viz.h"

#import <Cocoa/Cocoa.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#import <pthread.h>

static const double CURSOR_HIDES_AFTER = 2.0;

@interface VizScreenView : NSView
@end

@interface VizScreen : NSObject <NSWindowDelegate, CAMetalDisplayLinkDelegate> {
@public
    NSWindow *window;
    CAMetalLayer *layer;
    id<MTLCommandQueue> queue;
    id<NSObject> awake; // keeps the display from going to sleep
    NSThread *thread;
    dispatch_semaphore_t finished;
    _Atomic bool closing;
}
@end

static VizScreen *screen; // main thread only

static bool is_full(void) { return screen && (screen->window.styleMask & NSWindowStyleMaskFullScreen); }

@implementation VizScreenView
- (BOOL)acceptsFirstResponder { return YES; }
- (CALayer *)makeBackingLayer { return screen->layer; }
- (void)fit {
    double scale = self.window.backingScaleFactor ?: 2.0;
    screen->layer.contentsScale = scale;
    screen->layer.drawableSize = CGSizeMake(MAX(self.bounds.size.width * scale, 1.0), MAX(self.bounds.size.height * scale, 1.0));
}
- (void)setFrameSize:(NSSize)size {
    [super setFrameSize:size];
    if (screen) [self fit];
}
- (void)viewDidChangeBackingProperties {
    [super viewDidChangeBackingProperties];
    if (screen) [self fit];
}
- (void)hideCursor {
    if (is_full()) [NSCursor setHiddenUntilMouseMoves:YES];
}
- (void)mouseMoved:(NSEvent *)event {
    [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(hideCursor) object:nil];
    [self performSelector:@selector(hideCursor) withObject:nil afterDelay:CURSOR_HIDES_AFTER];
}
- (void)mouseDown:(NSEvent *)event {
    if (event.clickCount == 2) [self.window toggleFullScreen:nil];
}
- (void)keyDown:(NSEvent *)event {
    if (event.keyCode == 53) { // Esc
        if (is_full()) [self.window toggleFullScreen:nil];
        return;
    }
    // Shortcuts mean the app's own window, so scenes change by key from here too.
    if (!(event.modifierFlags & NSEventModifierFlagCommand)) return;
    for (NSWindow *other in NSApp.orderedWindows) {
        if (other == self.window || !other.canBecomeMainWindow) continue;
        NSEvent *same = [NSEvent keyEventWithType:event.type location:NSZeroPoint modifierFlags:event.modifierFlags timestamp:event.timestamp windowNumber:other.windowNumber context:nil
                                       characters:event.characters charactersIgnoringModifiers:event.charactersIgnoringModifiers isARepeat:event.isARepeat keyCode:event.keyCode];
        [NSApp postEvent:same atStart:NO];
        return;
    }
}
@end

@implementation VizScreen
- (NSSize)window:(NSWindow *)w willUseFullScreenContentSize:(NSSize)size { return size; }
// On top of everything else, but full screen has a space of its own.
- (void)windowWillEnterFullScreen:(NSNotification *)note { window.level = NSNormalWindowLevel; }
- (void)windowDidExitFullScreen:(NSNotification *)note { window.level = NSFloatingWindowLevel; }
- (void)windowDidFailToEnterFullScreen:(NSWindow *)w { w.level = NSFloatingWindowLevel; }
- (void)windowDidEnterFullScreen:(NSNotification *)note { [(VizScreenView *)window.contentView mouseMoved:NSApp.currentEvent]; }
- (void)windowWillClose:(NSNotification *)note { viz_screen_show(0); }

- (void)run {
    pthread_setname_np("livebeat window");
    @autoreleasepool {
        CAMetalDisplayLink *link = [[CAMetalDisplayLink alloc] initWithMetalLayer:layer];
        link.delegate = self;
        [link addToRunLoop:NSRunLoop.currentRunLoop forMode:NSDefaultRunLoopMode];
        while (!closing) @autoreleasepool { [NSRunLoop.currentRunLoop runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.1]]; }
        [link invalidate];
    }
    dispatch_semaphore_signal(finished);
}

- (void)metalDisplayLink:(CAMetalDisplayLink *)link needsUpdate:(CAMetalDisplayLinkUpdate *)update {
    id<CAMetalDrawable> drawable = update.drawable;
    id<MTLTexture> frame = viz_screen_texture();
    if (!drawable || closing) return;
    id<MTLCommandBuffer> commands = [queue commandBuffer];
    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = drawable.texture;
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 1);
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> encoder = [commands renderCommandEncoderWithDescriptor:pass];
    if (frame) {
        // The whole picture, with black beside it where the screen has another shape.
        double w = drawable.texture.width, h = drawable.texture.height, scale = MIN(w / frame.width, h / frame.height);
        double shown_w = round(frame.width * scale), shown_h = round(frame.height * scale);
        [encoder setViewport:(MTLViewport){floor((w - shown_w) / 2), floor((h - shown_h) / 2), shown_w, shown_h, 0, 1}];
        [encoder setRenderPipelineState:viz_show_pipeline()];
        [encoder setFragmentTexture:frame atIndex:0];
        [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    }
    [encoder endEncoding];
    [commands presentDrawable:drawable];
    [commands addCompletedHandler:^(id<MTLCommandBuffer> done) { (void)frame; }];
    [commands commit];
}
@end

static void open_screen(NSScreen *on) {
    screen = [VizScreen new];
    CAMetalLayer *layer = [CAMetalLayer layer];
    layer.device = viz_device();
    layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
    layer.framebufferOnly = YES;
    CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    layer.colorspace = srgb;
    CGColorSpaceRelease(srgb);
    screen->layer = layer;
    screen->queue = [viz_device() newCommandQueue];
    screen->finished = dispatch_semaphore_create(0);

    NSRect room = on.visibleFrame, content = NSMakeRect(0, 0, 960, 540);
    content.origin = NSMakePoint(NSMidX(room) - 480, NSMidY(room) - 270);
    NSWindowStyleMask style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable;
    NSWindow *window = [[NSWindow alloc] initWithContentRect:content styleMask:style backing:NSBackingStoreBuffered defer:NO];
    screen->window = window;
    window.title = @"Livebeat output";
    window.releasedWhenClosed = NO;
    window.level = NSFloatingWindowLevel;
    window.collectionBehavior = NSWindowCollectionBehaviorFullScreenPrimary;
    window.contentAspectRatio = NSMakeSize(16, 9);
    window.contentMinSize = NSMakeSize(320, 180);
    window.backgroundColor = NSColor.blackColor;
    window.acceptsMouseMovedEvents = YES;
    VizScreenView *view = [[VizScreenView alloc] initWithFrame:NSMakeRect(0, 0, 960, 540)];
    view.wantsLayer = YES;
    window.contentView = view;
    window.delegate = screen;
    [view fit];
    [window makeFirstResponder:view];
    [window makeKeyAndOrderFront:nil];

    screen->awake = [NSProcessInfo.processInfo beginActivityWithOptions:NSActivityUserInitiated | NSActivityIdleDisplaySleepDisabled reason:@"Showing live visuals"];
    screen->thread = [[NSThread alloc] initWithTarget:screen selector:@selector(run) object:nil];
    screen->thread.qualityOfService = NSQualityOfServiceUserInteractive;
    [screen->thread start];
}

void viz_wear_icon(void) {
    static const uint8_t picture[] = {
#embed "../icon.png"
    };
    @autoreleasepool {
        NSApp.applicationIconImage = [[NSImage alloc] initWithData:[NSData dataWithBytesNoCopy:(void *)picture length:sizeof picture freeWhenDone:NO]];
    }
}

// The content reaches up behind the title bar and gets its clicks, so what a double click does there is done here.
void viz_mind_title_bar(void) {
    enum { WINDOW_BUTTONS = 80, MODE_BUTTONS = 200 }; // the second are ours, see mode_view.blood
    NSWindow *window = NSApp.mainWindow ?: NSApp.windows.firstObject;
    static id monitor;
    if (monitor || !window) return;
    monitor = [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskLeftMouseDown handler:^NSEvent *(NSEvent *event) {
        NSPoint at = event.locationInWindow;
        bool in_bar = at.y >= NSMaxY(window.contentLayoutRect) && at.x >= WINDOW_BUTTONS && at.x < NSWidth(window.frame) - MODE_BUTTONS;
        if (event.window != window || event.clickCount != 2 || !in_bar || window.styleMask & NSWindowStyleMaskFullScreen) return event;
        // As set in System Settings, under Desktop & Dock.
        NSString *wanted = [NSUserDefaults.standardUserDefaults stringForKey:@"AppleActionOnDoubleClick"];
        dispatch_async(dispatch_get_main_queue(), ^{
            if ([wanted isEqualToString:@"Minimize"]) [window miniaturize:nil];
            else if (![wanted isEqualToString:@"None"]) [window zoom:nil];
        });
        return nil;
    }];
}

static NSCursor *diagonal(bool falls) {
    return [NSCursor frameResizeCursorFromPosition:falls ? NSCursorFrameResizePositionTopLeft : NSCursorFrameResizePositionTopRight inDirections:NSCursorFrameResizeDirectionsAll];
}

void viz_show_pointer(uint32_t which) {
    static uint32_t shown;
    if (which == 0 && shown == 0) return;
    shown = which;
    // Said again each time, as the system may have put its arrow back in between.
    [(which == 1 ? NSCursor.openHandCursor : which == 2 ? NSCursor.closedHandCursor : which >= 3 ? diagonal(which == 3) : NSCursor.arrowCursor) set];
}

uint32_t viz_screen_is_open(void) { return screen != nil; }

void viz_screen_show(uint32_t open) {
    @autoreleasepool {
        if (!open) {
            VizScreen *old = screen;
            if (!old) return;
            old->closing = true;
            dispatch_semaphore_wait(old->finished, DISPATCH_TIME_FOREVER);
            old->window.delegate = nil;
            screen = nil;
            [old->window close];
            [NSProcessInfo.processInfo endActivity:old->awake];
            viz_screen_stop_copies();
            return;
        }
        if (!screen) open_screen(NSApp.mainWindow.screen ?: NSScreen.mainScreen);
    }
}
