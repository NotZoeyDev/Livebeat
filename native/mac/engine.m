// Metal renderer, frame clock and Syphon output.
#import "../viz.h"
#import "../model.h"
#import "../ndi.h"

#import <Cocoa/Cocoa.h>
#import <CoreText/CoreText.h>
#import <ImageIO/ImageIO.h>
#import <Metal/Metal.h>
#import <Syphon/SyphonServerBase.h>
#import <Syphon/SyphonServerDirectory.h>
#import <Syphon/SyphonSubclassing.h>
#import <mach/mach.h>
#import <mach/mach_time.h>
#import <mach/thread_policy.h>
#import <os/lock.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#import <pthread.h>
#import <stdatomic.h>

// --- Errors -------------------------------------------------------------------------------

static _Thread_local char last_error[4096];

void viz_fail(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vsnprintf(last_error, sizeof last_error, fmt, args);
    va_end(args);
}

uint64_t viz_last_error(uint8_t *out, size_t cap) {
    size_t len = strlen(last_error);
    memcpy(out, last_error, len < cap ? len : cap);
    return len;
}

// --- Syphon output ------------------------------------------------------------------------

// Syphon's own Metal server loads a compiled metallib from its framework bundle; this subclass keeps the
// app a single binary. Syphon pictures start with their bottom row, as in OpenGL, and ours with the top one.
@interface VizSyphonServer : SyphonServerBase
- (instancetype)initWithName:(NSString *)name width:(NSUInteger)width height:(NSUInteger)height device:(id<MTLDevice>)device;
- (BOOL)resizeToWidth:(NSUInteger)width height:(NSUInteger)height device:(id<MTLDevice>)device;
- (void)publishTexture:(id<MTLTexture>)texture turnedBy:(id<MTLRenderPipelineState>)turn onCommandBuffer:(id<MTLCommandBuffer>)commands;
@end

@implementation VizSyphonServer {
    id<MTLTexture> _shared;
}

- (instancetype)initWithName:(NSString *)name width:(NSUInteger)width height:(NSUInteger)height device:(id<MTLDevice>)device {
    self = [super initWithName:name options:nil];
    return self && [self resizeToWidth:width height:height device:device] ? self : nil;
}

// Those who receive it hear of the new surface with the next picture.
- (BOOL)resizeToWidth:(NSUInteger)width height:(NSUInteger)height device:(id<MTLDevice>)device {
    IOSurfaceRef surface = [self newSurfaceForWidth:width height:height options:nil];
    if (!surface) return NO;
    MTLTextureDescriptor *descriptor = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:width height:height mipmapped:NO];
    descriptor.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    descriptor.storageMode = MTLStorageModeShared;
    id<MTLTexture> shared = [device newTextureWithDescriptor:descriptor iosurface:surface plane:0];
    CFRelease(surface);
    if (shared) _shared = shared;
    return shared != nil;
}

- (void)publishTexture:(id<MTLTexture>)texture turnedBy:(id<MTLRenderPipelineState>)turn onCommandBuffer:(id<MTLCommandBuffer>)commands {
    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = _shared;
    pass.colorAttachments[0].loadAction = MTLLoadActionDontCare;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> encoder = [commands renderCommandEncoderWithDescriptor:pass];
    [encoder setRenderPipelineState:turn];
    [encoder setFragmentTexture:texture atIndex:0];
    [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [encoder endEncoding];
    [commands addCompletedHandler:^(id<MTLCommandBuffer> done) {
        if (done.status == MTLCommandBufferStatusCompleted) [self publish];
    }];
}
@end

// --- State --------------------------------------------------------------------------------

enum { OF_OUTPUT, OF_CUE, OF_ROOM, FOR_SCREEN, COPIES }; // the last one in full size
enum { PREVIEWS = 4 };
enum { FRAMES_IN_FLIGHT = 3, GPU_SAMPLES = 4096, SOUND_WIDTH = 512, BLOOM_LEVELS = 6, GLOW_LEVELS = 4, PICTURE_LIFE = 1800, MAX_RUNS = 512, BAND_SEGMENTS = 48 };

static const float FRAME_BUDGET = 0.93f; // of the time a frame lasts

static const MTLPixelFormat SCENE_FORMAT = MTLPixelFormatRGBA16Float;

static struct {
    id<MTLDevice> device;
    id<MTLCommandQueue> queue;
    id<MTLFunction> screen_vertex, skin_vertex;
    id<MTLComputePipelineState> stir;
    id<MTLRenderPipelineState> solids, solid_lines, shades, cutouts, sparks, quads, bands, shrink, stretch, copy, show, turn, effects[VIZ_KINDS];
    id<MTLTexture> pictures[VIZ_PICTURES]; // made when a pass first needs them
    uint32_t picture_used[VIZ_PICTURES]; // the last frame that did
    id<MTLTexture> bloom[BLOOM_LEVELS];
    id<MTLBuffer> clouds[VIZ_CLOUDS]; // particles, made when a node first has some
    id<MTLDepthStencilState> nearest, all; // which of the bodies in a pixel show: the nearest, or all in front of that
    id<MTLTexture> skins[2], skin_depth; // what shaders paint on the body that comes next: its colour and depth, and what it is made of
    id<MTLTexture> shadow; // how far the light of a lamp gets, made when one first throws a shadow
    id<MTLTexture> many, many_depth; // several bodies before their edges are smoothed, made when there first are
    id<MTLTexture> low; // shaders at less than full size draw here first
    id<MTLTexture> sound[FRAMES_IN_FLIGHT][VIZ_EARS];
    id<MTLTexture> target; // made anew when the size changes; other threads read it under `lock`
    id<MTLTexture> cue; // the scene being prepared, made when there first is one
    id<MTLTexture> room; // a 3D scene as someone looks around in it, the same
    id<MTLTexture> black, clear, letters;
    id<MTLSamplerState> sampler;
    id<MTLBuffer> shapes[FRAMES_IN_FLIGHT];
    uint32_t max_shapes;
    VizSyphonServer *server;
    dispatch_semaphore_t slots;
    id<NSObject> activity;
    dispatch_source_t signals[2];
    uint32_t frame; // render thread only

    os_unfair_lock lock; // guards everything below
    id<MTLRenderPipelineState> shaders[VIZ_SHADERS];
    NSString *shader_sources[VIZ_SHADERS];
    id<MTLTexture> images[VIZ_IMAGES];
    NSString *image_paths[VIZ_IMAGES];
    id<MTLTexture> previews[COPIES][PREVIEWS];      // drawn into
    id<MTLTexture> preview_views[COPIES][PREVIEWS]; // the same pixels, read as sRGB
    uint32_t preview_shown[COPIES];                 // finished last
    float gpu_ms[GPU_SAMPLES];
    size_t gpu_count;
    CFTimeInterval gpu_end;
    float shape_count, screens, pass_count;
    uint32_t cue_slow; // frames in a row with a cue that took the GPU too long
} viz = {.lock = OS_UNFAIR_LOCK_INIT};

static atomic_bool stop_requested;
static atomic_ullong gpu_errors;

NSString *viz_string(const uint8_t *bytes, size_t len) {
    return [[NSString alloc] initWithBytes:bytes length:len encoding:NSUTF8StringEncoding];
}

// --- Lifecycle ----------------------------------------------------------------------------

static const char scene_source[] =
#include "scene.metal.inc"
#include "solid.metal.inc"
    ;

id<MTLDevice> viz_device(void) { return viz.device; }
// Window thread only. The pixels on their way from the GPU.
static struct {
    id<MTLBuffer> pixels;
    id<MTLCommandBuffer> commands;
    uint32_t which;
    CFTimeInterval at;
} asked;

bool viz_is_preview(void) { return !viz.server; }
NSString *viz_server_uuid(void) { return viz.server.serverDescription[SyphonServerDescriptionUUIDKey]; }

id<MTLTexture> viz_make_texture(MTLPixelFormat format, NSUInteger width, NSUInteger height, MTLStorageMode storage, bool mips) {
    MTLTextureDescriptor *descriptor = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format width:width height:height mipmapped:mips];
    descriptor.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    descriptor.storageMode = storage;
    return [viz.device newTextureWithDescriptor:descriptor];
}

void viz_fill_mips(id<MTLTexture> texture) {
    id<MTLCommandBuffer> commands = [viz.queue commandBuffer];
    id<MTLBlitCommandEncoder> blit = [commands blitCommandEncoder];
    [blit generateMipmapsForTexture:texture];
    [blit endEncoding];
    [commands commit];
    [commands waitUntilCompleted];
}

enum { SOLID_SAMPLES = 4 };

static id<MTLRenderPipelineState> make_pipeline(id<MTLLibrary> library, NSString *vertex, NSString *fragment, MTLPixelFormat format, bool blend) {
    MTLRenderPipelineDescriptor *descriptor = [MTLRenderPipelineDescriptor new];
    if ([vertex isEqualToString:@"solid_vertex"]) {
        descriptor.rasterSampleCount = SOLID_SAMPLES;
        descriptor.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
    }
    descriptor.vertexFunction = [library newFunctionWithName:vertex];
    descriptor.fragmentFunction = [library newFunctionWithName:fragment];
    MTLRenderPipelineColorAttachmentDescriptor *color = descriptor.colorAttachments[0];
    color.pixelFormat = format;
    if (blend) { // premultiplied, so one pipeline both covers and adds light
        color.blendingEnabled = YES;
        color.sourceRGBBlendFactor = color.sourceAlphaBlendFactor = MTLBlendFactorOne;
        color.destinationRGBBlendFactor = color.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
    }
    NSError *error = nil;
    id<MTLRenderPipelineState> pipeline = [viz.device newRenderPipelineStateWithDescriptor:descriptor error:&error];
    if (!pipeline) viz_fail("Metal pipeline: %s", error.localizedDescription.UTF8String);
    return pipeline;
}

// Printable ASCII from `!` in one row of cells, white on black. A cell is two letters wide with the
// letter in its middle, so wide ones never show up beside their neighbours.
static id<MTLTexture> make_letters(void) {
    enum { FIRST = 33, COUNT = 94, SIZE = 128 };
    const CGFloat advance = SIZE * 0.602; // stage.GLYPH_ADVANCE
    const size_t width = (size_t)ceil(2.0 * advance * COUNT);
    NSMutableData *pixels = [NSMutableData dataWithLength:width * SIZE];
    CGColorSpaceRef gray = CGColorSpaceCreateDeviceGray();
    CGContextRef context = CGBitmapContextCreate(pixels.mutableBytes, width, SIZE, 8, width, gray, kCGImageAlphaNone);
    CGContextSetGrayFillColor(context, 1.0, 1.0);
    CTFontRef font = CTFontCreateWithName(CFSTR("Menlo-Bold"), SIZE * 0.98, NULL);
    for (int i = 0; i < COUNT; i++) {
        UniChar letter = (UniChar)(FIRST + i);
        CGGlyph glyph;
        CGPoint at = CGPointMake((i + 0.25) * width / (double)COUNT, SIZE * 0.24);
        if (CTFontGetGlyphsForCharacters(font, &letter, &glyph, 1)) CTFontDrawGlyphs(font, &glyph, &at, 1, context);
    }
    CFRelease(font);
    CGContextRelease(context);
    CGColorSpaceRelease(gray);
    id<MTLTexture> letters = viz_make_texture(MTLPixelFormatR8Unorm, width, SIZE, MTLStorageModeShared, true);
    [letters replaceRegion:MTLRegionMake2D(0, 0, width, SIZE) mipmapLevel:0 withBytes:pixels.bytes bytesPerRow:width];
    viz_fill_mips(letters);
    return letters;
}

// --- NDI output ---------------------------------------------------------------------------

// Copies of the output for the processor: one is sent, one waits, and the others are on their way through the GPU.
enum { NDI_COPIES = 5 };
static id<MTLBuffer> ndi_copies[NDI_COPIES]; // render thread only
static atomic_bool ndi_used[NDI_COPIES];

static void ndi_done(void *context) { atomic_store(&ndi_used[(uintptr_t)context], false); }

static void copy_for_ndi(id<MTLCommandBuffer> commands, id<MTLTexture> from, uint32_t fps) {
    uintptr_t at = 0;
    while (at < NDI_COPIES && atomic_load(&ndi_used[at])) at++;
    if (at == NDI_COPIES) return; // sending takes longer than drawing, so this frame is left out
    const uint32_t width = (uint32_t)from.width, height = (uint32_t)from.height;
    const size_t stride = (size_t)width * 4;
    if (ndi_copies[at].length != stride * height) ndi_copies[at] = [viz.device newBufferWithLength:stride * height options:MTLResourceStorageModeShared];
    id<MTLBuffer> to = ndi_copies[at];
    if (!to) return;
    atomic_store(&ndi_used[at], true);
    id<MTLBlitCommandEncoder> blit = [commands blitCommandEncoder];
    [blit copyFromTexture:from sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(width, height, 1)
                 toBuffer:to destinationOffset:0 destinationBytesPerRow:stride destinationBytesPerImage:stride * height];
    [blit endEncoding];
    [commands addCompletedHandler:^(id<MTLCommandBuffer> done) {
        if (done.status != MTLCommandBufferStatusCompleted) return ndi_done((void *)at);
        ndi_give((NdiFrame){.pixels = to.contents, .stride = stride, .width = width, .height = height, .fps = fps, .done = ndi_done, .context = (void *)at});
    }];
}

static bool make_resources(NSString *name, uint32_t width, uint32_t height) {
    viz.device = MTLCreateSystemDefaultDevice();
    if (!viz.device) {
        viz_fail("no Metal device");
        return false;
    }
    viz.queue = [viz.device newCommandQueue];

    NSError *error = nil;
    id<MTLLibrary> library = [viz.device newLibraryWithSource:@(scene_source) options:nil error:&error];
    if (!library) {
        viz_fail("scene shaders: %s", error.localizedDescription.UTF8String);
        return false;
    }
    viz.screen_vertex = [library newFunctionWithName:@"screen_vertex"];
    viz.skin_vertex = [library newFunctionWithName:@"skin_vertex"];
    viz.quads = make_pipeline(library, @"shape_vertex", @"shape_fragment", SCENE_FORMAT, true);
    viz.bands = make_pipeline(library, @"band_vertex", @"shape_fragment", SCENE_FORMAT, true);
    viz.shrink = make_pipeline(library, @"screen_vertex", @"shrink_fragment", SCENE_FORMAT, false);
    viz.stretch = make_pipeline(library, @"screen_vertex", @"stretch_fragment", SCENE_FORMAT, false);
    viz.copy = make_pipeline(library, @"screen_vertex", @"shrink_fragment", MTLPixelFormatBGRA8Unorm, false);
    viz.sparks = make_pipeline(library, @"spark_vertex", @"spark_fragment", SCENE_FORMAT, true);
    viz.stir = [viz.device newComputePipelineStateWithFunction:[library newFunctionWithName:@"stir"] error:&error];
    if (!viz.stir) {
        viz_fail("particle shader: %s", error.localizedDescription.UTF8String);
        return false;
    }
    viz.solids = make_pipeline(library, @"solid_vertex", @"solid_fragment", SCENE_FORMAT, false);
    viz.solid_lines = make_pipeline(library, @"solid_vertex", @"solid_fragment", SCENE_FORMAT, true);
    if (!viz.solids || !viz.solid_lines) return false;
    // Only how deep things are.
    MTLRenderPipelineDescriptor *shades = [MTLRenderPipelineDescriptor new];
    shades.vertexFunction = [library newFunctionWithName:@"solid_vertex"];
    shades.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
    viz.shades = [viz.device newRenderPipelineStateWithDescriptor:shades error:&error];
    shades.fragmentFunction = [library newFunctionWithName:@"cutout_fragment"];
    viz.cutouts = [viz.device newRenderPipelineStateWithDescriptor:shades error:&error];
    if (!viz.shades || !viz.cutouts) {
        viz_fail("shadows: %s", error.localizedDescription.UTF8String);
        return false;
    }
    MTLDepthStencilDescriptor *depth = [MTLDepthStencilDescriptor new];
    depth.depthCompareFunction = MTLCompareFunctionLess;
    viz.all = [viz.device newDepthStencilStateWithDescriptor:depth];
    depth.depthWriteEnabled = YES;
    viz.nearest = [viz.device newDepthStencilStateWithDescriptor:depth];
    viz.show = make_pipeline(library, @"screen_vertex", @"show_fragment", MTLPixelFormatBGRA8Unorm, false);
    viz.turn = make_pipeline(library, @"screen_vertex", @"turn_fragment", MTLPixelFormatBGRA8Unorm, false);
    if (!viz.show || !viz.turn || !viz.sparks || !viz.quads || !viz.bands || !viz.shrink || !viz.stretch || !viz.copy) return false;
    static NSString *const names[VIZ_KINDS] = {
        [VIZ_TRAILS] = @"trail_fragment", [VIZ_GLOW] = @"glow_fragment", [VIZ_VIGNETTE] = @"vignette_fragment", [VIZ_MASK] = @"mask_fragment",
        [VIZ_FINISH] = @"finish_fragment", [VIZ_BLEND] = @"blend_fragment", [VIZ_COLOUR] = @"colour_fragment",
        [VIZ_KALEIDOSCOPE] = @"kaleidoscope_fragment", [VIZ_BLUR] = @"blur_fragment", [VIZ_SPLIT] = @"split_fragment",
        [VIZ_MIRROR] = @"mirror_fragment", [VIZ_GLITCH] = @"glitch_fragment", [VIZ_GRADIENT] = @"gradient_fragment",
        [VIZ_TUNNEL] = @"tunnel_fragment",
        [VIZ_PIXELATE] = @"pixelate_fragment",
        [VIZ_HALFTONE] = @"halftone_fragment",
        [VIZ_ASCII] = @"ascii_fragment",
        [VIZ_EDGES] = @"edges_fragment",
        [VIZ_POSTERIZE] = @"posterize_fragment",
        [VIZ_RECOLOUR] = @"recolour_fragment",
        [VIZ_WARP] = @"warp_fragment",
        [VIZ_DISPLACE] = @"displace_fragment",
        [VIZ_TILES] = @"tiles_fragment",
        [VIZ_TV] = @"tv_fragment",
        [VIZ_RAYS] = @"rays_fragment",
        [VIZ_CUT] = @"cut_fragment", [VIZ_FEEDBACK] = @"feedback_fragment",
    };
    for (int i = 0; i < VIZ_KINDS; i++) {
        if (!names[i]) continue;
        viz.effects[i] = make_pipeline(library, @"screen_vertex", names[i], i == VIZ_FINISH ? MTLPixelFormatBGRA8Unorm : SCENE_FORMAT, false);
        if (!viz.effects[i]) return false;
    }

    bool ok = true;
    // These go by the canvas and not by the output's size, so light spreads as far in any.
    for (int i = 0; i < BLOOM_LEVELS; i++) {
        ok &= (viz.bloom[i] = viz_make_texture(SCENE_FORMAT, CANVAS_WIDTH >> (i + 1), CANVAS_HEIGHT >> (i + 1), MTLStorageModePrivate, false)) != nil;
    }
    for (int i = 0; i < FRAMES_IN_FLIGHT; i++) {
        ok &= (viz.shapes[i] = [viz.device newBufferWithLength:viz.max_shapes * sizeof(VizShape) options:MTLResourceStorageModeShared]) != nil;
        for (int e = 0; e < VIZ_EARS; e++) ok &= (viz.sound[i][e] = viz_make_texture(MTLPixelFormatR8Unorm, SOUND_WIDTH, 2, MTLStorageModeShared, false)) != nil;
    }
    ok &= (viz.target = viz_make_texture(MTLPixelFormatBGRA8Unorm, width, height, MTLStorageModePrivate, false)) != nil;
    ok &= (viz.letters = make_letters()) != nil;
    ok &= (viz.black = viz_make_texture(MTLPixelFormatRGBA8Unorm, 1, 1, MTLStorageModeShared, false)) != nil;
    ok &= (viz.clear = viz_make_texture(MTLPixelFormatRGBA8Unorm, 1, 1, MTLStorageModeShared, false)) != nil;
    if (!ok) {
        viz_fail("not enough GPU memory for %ux%u", width, height);
        return false;
    }
    const uint8_t opaque_black[4] = {0, 0, 0, 255};
    [viz.black replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:opaque_black bytesPerRow:4];
    const uint8_t nothing[4] = {0};
    [viz.clear replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:nothing bytesPerRow:4];
    MTLSamplerDescriptor *sampler = [MTLSamplerDescriptor new];
    sampler.minFilter = sampler.magFilter = MTLSamplerMinMagFilterLinear;
    sampler.sAddressMode = sampler.tAddressMode = MTLSamplerAddressModeRepeat;
    viz.sampler = [viz.device newSamplerStateWithDescriptor:sampler];

    if (name.length > 0) {
        viz.server = [[VizSyphonServer alloc] initWithName:name width:width height:height device:viz.device];
        if (!viz.server) {
            viz_fail("could not start the Syphon server \"%s\"", name.UTF8String);
            return false;
        }
    }
    return true;
}

uint64_t viz_open(const uint8_t *name, size_t name_len, uint32_t width, uint32_t height, uint32_t max_shapes) {
    @autoreleasepool {
        if (viz.device) {
            viz_fail("the output is already open");
            return 0;
        }
        NSString *title = viz_string(name, name_len);
        if (!title) {
            viz_fail("the Syphon name is not UTF-8");
            return 0;
        }
        viz.max_shapes = max_shapes;
        if (!make_resources(title, width, height)) {
            viz_close();
            return 0;
        }
        viz.slots = dispatch_semaphore_create(FRAMES_IN_FLIGHT);
        // Keeps App Nap and timer coalescing away while the window is hidden or the lid is shut.
        viz.activity = [NSProcessInfo.processInfo beginActivityWithOptions:NSActivityUserInitiated | NSActivityLatencyCritical
                                                                    reason:@"Rendering live visuals"];
        const int numbers[2] = {SIGINT, SIGTERM};
        for (int i = 0; i < 2; i++) {
            signal(numbers[i], SIG_IGN);
            viz.signals[i] = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, (uintptr_t)numbers[i], 0, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0));
            dispatch_source_set_event_handler(viz.signals[i], ^{ viz_request_stop(); });
            dispatch_resume(viz.signals[i]);
        }
        return 1;
    }
}

uint64_t viz_resize(uint32_t width, uint32_t height) {
    @autoreleasepool {
        id<MTLTexture> target = viz_make_texture(MTLPixelFormatBGRA8Unorm, width, height, MTLStorageModePrivate, false);
        if (!target || (viz.server && ![viz.server resizeToWidth:width height:height device:viz.device])) return 0;
        os_unfair_lock_lock(&viz.lock);
        viz.target = target;
        os_unfair_lock_unlock(&viz.lock);
        // Frames on the GPU keep what they use, and the rest is made again when a frame needs it.
        for (int i = 0; i < VIZ_PICTURES; i++) viz.pictures[i] = nil;
        viz.low = viz.cue = viz.room = nil;
        return 1;
    }
}

// The output's picture, for other threads than the one that draws.
static id<MTLTexture> output_picture(void) {
    os_unfair_lock_lock(&viz.lock);
    id<MTLTexture> target = viz.target;
    os_unfair_lock_unlock(&viz.lock);
    return target;
}

void viz_close(void) {
    @autoreleasepool {
        viz_screen_show(0);
        if (viz.slots) {
            // Completion handlers touch this state, so wait for every frame to land first.
            for (int i = 0; i < FRAMES_IN_FLIGHT; i++) dispatch_semaphore_wait(viz.slots, DISPATCH_TIME_FOREVER);
            for (int i = 0; i < FRAMES_IN_FLIGHT; i++) dispatch_semaphore_signal(viz.slots);
        }
        ndi_stop();
        for (int i = 0; i < NDI_COPIES; i++) ndi_copies[i] = nil;
        [viz.server stop];
        if (viz.activity) [NSProcessInfo.processInfo endActivity:viz.activity];
        for (int i = 0; i < 2; i++) {
            if (viz.signals[i]) dispatch_source_cancel(viz.signals[i]);
            viz.signals[i] = nil;
        }
        viz.server = nil;
        viz.activity = nil;
        viz_media_keep(0);
        viz.stir = nil;
        for (int i = 0; i < VIZ_CLOUDS; i++) viz.clouds[i] = nil;
        viz.nearest = viz.all = nil;
        viz.many = viz.many_depth = viz.shadow = viz.skins[0] = viz.skins[1] = viz.skin_depth = nil;
        viz_model_keep(0);
        viz.solids = viz.solid_lines = viz.cutouts = viz.shades = viz.sparks = viz.quads = viz.bands = viz.shrink = viz.stretch = viz.copy = viz.show = viz.turn = nil;
        for (int i = 0; i < VIZ_KINDS; i++) viz.effects[i] = nil;
        for (int i = 0; i < VIZ_SHADERS; i++) {
            viz.shaders[i] = nil;
            viz.shader_sources[i] = nil;
        }
        for (int i = 0; i < PREVIEWS; i++) {
            for (int which = 0; which < COPIES; which++) viz.previews[which][i] = viz.preview_views[which][i] = nil;
        }
        asked.pixels = nil;
        asked.commands = nil;
        for (int i = 0; i < VIZ_PICTURES; i++) viz.pictures[i] = nil;
        for (int i = 0; i < VIZ_IMAGES; i++) {
            viz.images[i] = nil;
            viz.image_paths[i] = nil;
        }
        for (int i = 0; i < BLOOM_LEVELS; i++) viz.bloom[i] = nil;
        for (int i = 0; i < FRAMES_IN_FLIGHT; i++) {
            viz.shapes[i] = nil;
            for (int e = 0; e < VIZ_EARS; e++) viz.sound[i][e] = nil;
        }
        viz.target = viz.cue = viz.room = viz.low = viz.clear = viz.black = viz.letters = nil;
        viz.sampler = nil;
        viz.screen_vertex = nil;
        viz.queue = nil;
        viz.slots = nil;
        viz.device = nil;
    }
}

// --- Sources ------------------------------------------------------------------------------

float viz_image_aspect(uint64_t slot) {
    os_unfair_lock_lock(&viz.lock);
    id<MTLTexture> image = slot < VIZ_IMAGES ? viz.images[slot] : nil;
    os_unfair_lock_unlock(&viz.lock);
    return image ? (float)image.height / (float)image.width : 1.0f;
}

uint64_t viz_image_load(const uint8_t *path, size_t path_len) {
    @autoreleasepool {
        NSString *file = viz_string(path, path_len).stringByExpandingTildeInPath;
        if (file.length == 0) {
            viz_fail("no file chosen");
            return UINT64_MAX;
        }
        // Only the window thread loads images, so a free slot stays free until it is filled below.
        uint64_t slot = UINT64_MAX;
        for (int i = VIZ_IMAGES - 1; i >= 0; i--) {
            if ([viz.image_paths[i] isEqualToString:file]) return (uint64_t)i;
            if (!viz.image_paths[i]) slot = (uint64_t)i;
        }
        if (slot == UINT64_MAX) {
            viz_fail("%d images are loaded already; remove one first", VIZ_IMAGES);
            return UINT64_MAX;
        }
        id<MTLTexture> made = viz_read_image(file, 0);
        if (!made) return UINT64_MAX;
        os_unfair_lock_lock(&viz.lock);
        viz.images[slot] = made;
        viz.image_paths[slot] = file;
        os_unfair_lock_unlock(&viz.lock);
        return slot;
    }
}

uint64_t viz_image_put(const char *key, const uint8_t *rgba, uint32_t width, uint32_t height) {
    @autoreleasepool {
        NSString *name = @(key);
        uint64_t slot = UINT64_MAX;
        for (int i = VIZ_IMAGES - 1; i >= 0; i--) {
            if ([viz.image_paths[i] isEqualToString:name]) return (uint64_t)i;
            if (!viz.image_paths[i]) slot = (uint64_t)i;
        }
        if (!rgba) return UINT64_MAX;
        if (slot == UINT64_MAX) {
            viz_fail("%d images are loaded already; remove one first", VIZ_IMAGES);
            return UINT64_MAX;
        }
        id<MTLTexture> made = viz_make_texture(MTLPixelFormatRGBA8Unorm, width, height, MTLStorageModeShared, true);
        if (!made) {
            viz_fail("there is no memory for the letters");
            return UINT64_MAX;
        }
        [made replaceRegion:MTLRegionMake2D(0, 0, width, height) mipmapLevel:0 withBytes:rgba bytesPerRow:width * 4];
        viz_fill_mips(made);
        os_unfair_lock_lock(&viz.lock);
        viz.images[slot] = made;
        viz.image_paths[slot] = name;
        os_unfair_lock_unlock(&viz.lock);
        return slot;
    }
}

uint64_t viz_shader_load(const uint8_t *glsl, size_t glsl_len, uint32_t on_body) {
    @autoreleasepool {
        NSString *source = viz_string(glsl, glsl_len);
        if (!source) {
            viz_fail("the shader is not UTF-8");
            return UINT64_MAX;
        }
        // Only the window thread loads shaders.
        uint64_t place = UINT64_MAX;
        for (int i = VIZ_SHADERS - 1; i >= 0; i--) {
            if ([viz.shader_sources[i] isEqualToString:source]) return (uint64_t)i;
            if (!viz.shader_sources[i]) place = (uint64_t)i;
        }
        if (place == UINT64_MAX) {
            viz_fail("%d shaders are loaded already; remove one first", VIZ_SHADERS);
            return UINT64_MAX;
        }
        char *msl = viz_translate(source.UTF8String);
        if (!msl) return UINT64_MAX;
        NSString *metal = @(msl);
        free(msl);

        NSError *error = nil;
        id<MTLLibrary> library = [viz.device newLibraryWithSource:metal options:nil error:&error];
        if (!library) {
            viz_fail("Metal: %s", error.localizedDescription.UTF8String);
            return UINT64_MAX;
        }
        MTLRenderPipelineDescriptor *descriptor = [MTLRenderPipelineDescriptor new];
        descriptor.vertexFunction = on_body ? viz.skin_vertex : viz.screen_vertex;
        descriptor.fragmentFunction = [library newFunctionWithName:@"viz_fragment"];
        descriptor.colorAttachments[0].pixelFormat = SCENE_FORMAT;
        if (on_body) {
            descriptor.colorAttachments[1].pixelFormat = SCENE_FORMAT;
            descriptor.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
        }
        id<MTLRenderPipelineState> pipeline = [viz.device newRenderPipelineStateWithDescriptor:descriptor error:&error];
        if (!pipeline) {
            viz_fail("Metal pipeline: %s", error.localizedDescription.UTF8String);
            return UINT64_MAX;
        }
        os_unfair_lock_lock(&viz.lock);
        viz.shaders[place] = pipeline;
        viz.shader_sources[place] = source;
        os_unfair_lock_unlock(&viz.lock);
        return place;
    }
}

void viz_shader_keep(uint64_t places) {
    os_unfair_lock_lock(&viz.lock);
    for (int i = 0; i < VIZ_SHADERS; i++) {
        if (places >> i & 1) continue;
        viz.shaders[i] = nil;
        viz.shader_sources[i] = nil;
    }
    os_unfair_lock_unlock(&viz.lock);
}

// --- Clock --------------------------------------------------------------------------------

static struct {
    mach_timebase_info_data_t base;
    uint64_t start;
    uint64_t tick;
    uint32_t fps;
} frame_clock = {.fps = 60}; // for pictures drawn without it

static uint64_t to_mach(uint64_t nanoseconds) {
    return (uint64_t)((__uint128_t)nanoseconds * frame_clock.base.denom / frame_clock.base.numer);
}

static uint64_t since_start(void) {
    return (uint64_t)((__uint128_t)(mach_absolute_time() - frame_clock.start) * frame_clock.base.numer / frame_clock.base.denom);
}

void viz_clock_start(uint32_t fps) {
    mach_timebase_info(&frame_clock.base);
    frame_clock.fps = fps;
    frame_clock.tick = 0;
    // Audio-style scheduling: each period this thread needs a little CPU soon after its deadline.
    const uint64_t period = NSEC_PER_SEC / fps;
    thread_time_constraint_policy_data_t policy = {
        .period = (uint32_t)to_mach(period),
        .computation = (uint32_t)to_mach(period / 8),
        .constraint = (uint32_t)to_mach(period / 4),
        .preemptible = 1,
    };
    thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_TIME_CONSTRAINT_POLICY, (thread_policy_t)&policy, THREAD_TIME_CONSTRAINT_POLICY_COUNT);
    frame_clock.start = mach_absolute_time();
}

uint64_t viz_clock_wait(void) {
    if (atomic_load(&stop_requested)) return VIZ_CLOCK_STOPPED;
    // Each deadline comes from the start time, so rounding never accumulates into drift.
    uint64_t due = (uint64_t)((__uint128_t)since_start() * frame_clock.fps / NSEC_PER_SEC);
    uint64_t next = due > frame_clock.tick ? due : frame_clock.tick + 1;
    frame_clock.tick = next;
    mach_wait_until(frame_clock.start + to_mach((uint64_t)((__uint128_t)next * NSEC_PER_SEC / frame_clock.fps)));
    return atomic_load(&stop_requested) ? VIZ_CLOCK_STOPPED : next;
}

// --- Frame --------------------------------------------------------------------------------

// Shaders count frames of a sixtieth of a second, so what flickers and flows does so as fast at any rate.
static uint32_t frame_of_60(void) { return (uint32_t)((uint64_t)viz.frame * 60 / frame_clock.fps); }

static void frame_finished(id<MTLCommandBuffer> done, bool has_cue) {
    if (done.status == MTLCommandBufferStatusCompleted) {
        os_unfair_lock_lock(&viz.lock);
        // Queued frames overlap on the GPU's clock; count only the time since the last one ended.
        CFTimeInterval start = MAX(done.GPUStartTime, viz.gpu_end);
        viz.gpu_end = done.GPUEndTime;
        float took = (float)((done.GPUEndTime - start) * 1000.0);
        if (viz.gpu_count < GPU_SAMPLES) viz.gpu_ms[viz.gpu_count++] = took;
        viz.cue_slow = has_cue && took > FRAME_BUDGET * 1000.0f / (float)frame_clock.fps ? viz.cue_slow + 1 : 0;
        os_unfair_lock_unlock(&viz.lock);
    } else {
        atomic_fetch_add(&gpu_errors, 1);
    }
    dispatch_semaphore_signal(viz.slots);
}

typedef struct { uint32_t first, count; bool band; } Run;

// Splits the shapes, in order, into runs drawn as quads or as hollow bands, and measures the area
// they cover. Broken numbers would spread through trails and bloom forever, so those shapes go.
static uint32_t plan_runs(VizShape *shapes, uint32_t count, Run *runs, float *screens) {
    uint32_t made = 0;
    float area = 0.0f;
    for (uint32_t i = 0; i < count; i++) {
        VizShape *s = &shapes[i];
        const float *f = &s->x;
        float zero = 0.0f;
        for (int k = 0; k < 15; k++) zero += f[k] * 0.0f;
        if (zero != 0.0f || s->kind > 6 || s->w <= 0.0f || s->h <= 0.0f) *s = (VizShape){0};

        float reach = s->stroke * 0.5f + s->glowing + 1.0f;
        bool round = s->kind == 0 || (s->kind >= 2 && s->kind <= 4);
        bool band = made < MAX_RUNS - 1 && round && s->stroke > 0.0f && s->w > 3.0f * reach && s->w > 40.0f;
        area += band ? 12.6f * s->w * reach : 4.0f * (s->w + reach) * (s->h + reach);
        if (made == 0 || runs[made - 1].band != band) runs[made++] = (Run){i, 0, band};
        runs[made - 1].count++;
    }
    *screens = area / ((float)CANVAS_WIDTH * CANVAS_HEIGHT);
    return made;
}

static id<MTLRenderCommandEncoder> begin_pass(id<MTLCommandBuffer> commands, id<MTLTexture> target, MTLLoadAction load) {
    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = target;
    pass.colorAttachments[0].loadAction = load;
    pass.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0);
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    return [commands renderCommandEncoderWithDescriptor:pass];
}

static void draw_screen(id<MTLRenderCommandEncoder> encoder, id<MTLRenderPipelineState> pipeline) {
    [encoder setRenderPipelineState:pipeline];
    [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
}

// Everything one frame's passes share.
typedef struct {
    id<MTLCommandBuffer> commands;
    id<MTLBuffer> shapes;
    __unsafe_unretained id<MTLTexture> sound[VIZ_EARS];
    __unsafe_unretained id<MTLRenderPipelineState> shaders[VIZ_SHADERS];
    __unsafe_unretained id<MTLTexture> slots[VIZ_SLOTS];
    float screens;
    float more[MORE_FLOATS]; // of the last VIZ_MORE, and of those before
    uint64_t parts; // of the last VIZ_PARTS
    float stretch[8]; // of the last VIZ_STRETCH
    Deforming deform; // of the last VIZ_DEFORM
    float view[ROOM_FLOATS]; // the room bodies are in now, `ViewSettings` in the shader
    float dark[ROOM_FLOATS]; // the same room as the lamp with a shadow sees it
    bool in_room, shadow_begun; // whether one is in it already, and in the shadow
} Frame;

static bool make_picture(uint32_t index) {
    viz.picture_used[index] = viz.frame;
    if (viz.pictures[index]) return true;
    viz.pictures[index] = viz_make_texture(SCENE_FORMAT, viz.target.width, viz.target.height, MTLStorageModePrivate, false);
    if (!viz.pictures[index]) return false;
    id<MTLCommandBuffer> commands = [viz.queue commandBuffer];
    [begin_pass(commands, viz.pictures[index], MTLLoadActionClear) endEncoding];
    [commands commit];
    return true;
}

static void draw_shapes(Frame *frame, const VizPass *pass, id<MTLTexture> target) {
    Run runs[MAX_RUNS];
    float screens = 0.0f;
    uint32_t count = plan_runs((VizShape *)frame->shapes.contents + pass->first, pass->count, runs, &screens);
    frame->screens += screens;

    // A picture cannot be read while it is drawn into.
    __unsafe_unretained id<MTLTexture> readable[VIZ_SLOTS];
    memcpy(readable, frame->slots, sizeof readable);
    readable[pass->target] = viz.clear;
    id<MTLRenderCommandEncoder> encoder = begin_pass(frame->commands, target, MTLLoadActionClear);
    [encoder setVertexBuffer:frame->shapes offset:0 atIndex:0];
    [encoder setFragmentBuffer:frame->shapes offset:0 atIndex:0];
    [encoder setFragmentTexture:viz.letters atIndex:0];
    [encoder setFragmentTextures:readable withRange:NSMakeRange(1, VIZ_SLOTS)];
    for (uint32_t i = 0; i < count; i++) {
        [encoder setRenderPipelineState:runs[i].band ? viz.bands : viz.quads];
        [encoder drawPrimitives:MTLPrimitiveTypeTriangleStrip
                    vertexStart:0
                    vertexCount:runs[i].band ? 2 * (BAND_SEGMENTS + 1) : 4
                  instanceCount:runs[i].count
                   baseInstance:pass->first + runs[i].first];
    }
    [encoder endEncoding];
}

static void shrink(Frame *frame, id<MTLTexture> from, int levels) {
    for (int i = 0; i < levels; i++) {
        id<MTLRenderCommandEncoder> encoder = begin_pass(frame->commands, viz.bloom[i], MTLLoadActionDontCare);
        [encoder setFragmentTexture:from atIndex:0];
        draw_screen(encoder, viz.shrink);
        [encoder endEncoding];
        from = viz.bloom[i];
    }
}

// Settings: seconds, seconds since the last frame, share of the full size.
static void run_shader(Frame *frame, const VizPass *pass, id<MTLTexture> target) {
    id<MTLRenderPipelineState> shader = pass->first < VIZ_SHADERS ? frame->shaders[pass->first] : nil;
    double scale = shader ? MIN(MAX(pass->set[2], 0.05), 1.0) : 1.0;
    if (scale < 1.0 && !viz.low) viz.low = viz_make_texture(SCENE_FORMAT, target.width, target.height, MTLStorageModePrivate, false);
    double width = round((double)target.width * scale), height = round((double)target.height * scale);
    id<MTLRenderCommandEncoder> encoder = begin_pass(frame->commands, scale < 1.0 ? viz.low : target, MTLLoadActionClear);
    if (shader) {
        [encoder setViewport:(MTLViewport){0, 0, width, height, 0, 1}];
        VizFrame uniforms = {
            .resolution = {(float)width, (float)height, 1.0f, 0.0f},
            .time = pass->set[0],
            .time_delta = pass->set[1],
            .frame = (int32_t)viz.frame,
            .sample_rate = 48000.0f,
        };
        // Channel 0 is the picture that comes in, or else what Shadertoy gives for music. With both that goes to channel 1.
        id<MTLTexture> heard = frame->sound[pass->second ? MIN(pass->second, VIZ_EARS) - 1 : 0], first = pass->count ? frame->slots[pass->source] : heard;
        for (int i = 0; i < VIZ_CHANNELS; i++) {
            id<MTLTexture> channel = i == 0 ? first : i == 1 && pass->count && pass->second ? heard : viz.black;
            uniforms.channel_resolution[i][0] = (float)channel.width;
            uniforms.channel_resolution[i][1] = (float)channel.height;
            uniforms.channel_resolution[i][2] = 1.0f;
            [encoder setFragmentTexture:channel atIndex:(NSUInteger)i];
            [encoder setFragmentSamplerState:viz.sampler atIndex:(NSUInteger)i];
        }
        [encoder setFragmentBytes:&uniforms length:sizeof uniforms atIndex:VIZ_UNIFORM_BINDING];
        draw_screen(encoder, shader);
    }
    [encoder endEncoding];
    if (scale == 1.0) return;
    encoder = begin_pass(frame->commands, target, MTLLoadActionDontCare);
    const float used[2] = {(float)(width / (double)target.width), (float)(height / (double)target.height)};
    [encoder setFragmentBytes:used length:sizeof used atIndex:0];
    [encoder setFragmentTexture:viz.low atIndex:0];
    draw_screen(encoder, viz.stretch);
    [encoder endEncoding];
}

// Settings: how many, how fast they start, push, swirl, currents, fall, seconds of life, seconds since the last frame.
static void stir(Frame *frame, const VizPass *pass) {
    if (pass->first >= VIZ_CLOUDS) return;
    bool anew = pass->second;
    if (!viz.clouds[pass->first]) {
        viz.clouds[pass->first] = [viz.device newBufferWithLength:VIZ_CLOUD_SIZE * sizeof(VizSpark) options:MTLResourceStorageModePrivate];
        anew = true;
    }
    if (!viz.clouds[pass->first]) return;
    const uint32_t plan[3] = {pass->count, anew, frame_of_60()};
    id<MTLComputeCommandEncoder> encoder = [frame->commands computeCommandEncoder];
    [encoder setComputePipelineState:viz.stir];
    [encoder setBuffer:viz.clouds[pass->first] offset:0 atIndex:0];
    [encoder setBytes:pass->set length:sizeof pass->set atIndex:1];
    [encoder setBytes:plan length:sizeof plan atIndex:2];
    [encoder setTexture:frame->slots[pass->source] atIndex:0];
    [encoder dispatchThreads:MTLSizeMake(VIZ_CLOUD_SIZE, 1, 1) threadsPerThreadgroup:MTLSizeMake(viz.stir.threadExecutionWidth, 1, 1)];
    [encoder endEncoding];
}

// Settings: size, hue, colour, light, and 1 for the colours of the drawing they come from.
static void draw_sparks(Frame *frame, const VizPass *pass, id<MTLTexture> target) {
    id<MTLRenderCommandEncoder> encoder = begin_pass(frame->commands, target, MTLLoadActionClear);
    if (pass->first < VIZ_CLOUDS && viz.clouds[pass->first]) {
        [encoder setRenderPipelineState:viz.sparks];
        [encoder setVertexBuffer:viz.clouds[pass->first] offset:0 atIndex:0];
        [encoder setVertexBytes:pass->set length:sizeof pass->set atIndex:1];
        [encoder drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4 instanceCount:VIZ_CLOUD_SIZE];
    }
    [encoder endEncoding];
}

// The bones of a model at this moment, or nil when it has none. The pose is `at` floats into what came before.
static id<MTLBuffer> bones_of(Frame *frame, VizBody *body, const VizPass *pass, int at, VizBody *other) {
    static const float still[8] = {-1, 0, -1};
    const Model *own = body.model, *theirs = other ? other.model : NULL;
    if (!(own && own->bone_count) && !(theirs && theirs->bone_count)) return nil;
    id<MTLBuffer> bones = [viz.device newBufferWithLength:ALL_BONES * BONE_FLOATS * sizeof(float) options:MTLResourceStorageModeShared];
    if (bones) all_bones(own, pass->second & HAS_POSE ? frame->more + at : still, theirs, frame->deform.has_pose ? frame->deform.pose : still, bones.contents);
    return bones;
}

// What a body turns into, if anything.
static VizBody *deform_of(Frame *frame, const VizPass *pass, float *set) {
    if (!(pass->second & DEFORMED)) return nil;
    set_deform(set, &frame->deform);
    return set[DEFORM_AT + 15] > 0 && frame->deform.other != UINT32_MAX ? viz_body(frame->deform.other) : nil;
}

static uint32_t corner_count(VizBody *body) { return body ? (uint32_t)(body.corners.length / sizeof(VizCorner)) : 0; }

// Draws a body or a part of it. The vertices count from where it begins, as they do on the other systems.
static void draw_body(id<MTLRenderCommandEncoder> encoder, float *set, VizBody *body, const ModelPart *part, VizBody *other, uint32_t copies) {
    const uint32_t all = corner_count(body), first = part ? part->first : 0;
    const uint32_t count = set_share(set, first, part ? part->count : all, all, corner_count(other));
    [encoder setVertexBuffer:body.corners offset:first * sizeof(VizCorner) atIndex:0];
    [encoder setVertexBuffer:other ? other.corners : body.corners offset:0 atIndex:4];
    [encoder setVertexBytes:set length:BODY_FLOATS * sizeof(float) atIndex:2];
    [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:count instanceCount:copies];
}

// Begins the shadow of a lamp anew.
static void begin_shadow(Frame *frame, const VizPass *pass) {
    if (!viz.shadow) {
        MTLTextureDescriptor *wanted = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float width:SHADOW_SIZE height:SHADOW_SIZE mipmapped:NO];
        wanted.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        wanted.storageMode = MTLStorageModePrivate;
        viz.shadow = [viz.device newTextureWithDescriptor:wanted];
        if (!viz.shadow) return;
    }
    room_from_lamp(frame->dark, pass->set, frame->more);
    memcpy(frame->view + SHADOW_AT, frame->more + 8, 8 * sizeof(float));
    memcpy(frame->view + SHADOW_AT + 8, frame->more, 8 * sizeof(float));
    frame->shadow_begun = false;
}

// Draws how far a body is from the lamp, and nothing else.
static void draw_shadow(Frame *frame, const VizPass *pass) {
    if (frame->view[SHADOW_LAMP] < 0) return;
    VizBody *body = viz_body(pass->first);
    MTLRenderPassDescriptor *descriptor = [MTLRenderPassDescriptor renderPassDescriptor];
    descriptor.depthAttachment.texture = viz.shadow;
    descriptor.depthAttachment.loadAction = frame->shadow_begun ? MTLLoadActionLoad : MTLLoadActionClear;
    descriptor.depthAttachment.clearDepth = 1.0;
    descriptor.depthAttachment.storeAction = MTLStoreActionStore;
    frame->shadow_begun = true;
    id<MTLRenderCommandEncoder> encoder = [frame->commands renderCommandEncoderWithDescriptor:descriptor];
    if (body && pass->count > 0) {
        float set[BODY_FLOATS] = {0};
        memcpy(set, pass->set, sizeof pass->set);
        set[ARRANGED] = (float)(pass->second >> 2 & 7);
        set_stretch(set, pass->second, frame->stretch);
        VizBody *other = deform_of(frame, pass, set);
        id<MTLBuffer> bones = bones_of(frame, body, pass, 8, other);
        set[IS_POSED] = bones != nil;
        set_picture(set, pass->second, frame->view);
        memcpy(frame->dark + PLACE_AT, frame->more, sizeof pass->set);
        [encoder setRenderPipelineState:set[AS_PICTURE] > 0 ? viz.cutouts : viz.shades];
        if (set[AS_PICTURE] > 0) {
            [encoder setFragmentTexture:frame->slots[pass->source] atIndex:0];
            [encoder setFragmentBytes:set length:sizeof set atIndex:2];
        }
        [encoder setDepthStencilState:viz.nearest];
        [encoder setVertexBuffer:body.corners offset:0 atIndex:0];
        [encoder setVertexBuffer:bones ? bones : body.corners offset:0 atIndex:3];
        [encoder setVertexBytes:frame->dark length:sizeof frame->dark atIndex:1];
        [encoder setVertexBytes:set length:sizeof set atIndex:2];
        draw_body(encoder, set, body, NULL, other, pass->count);
    }
    [encoder endEncoding];
}

// The settings are `ViewSettings` in the shader, gathered from the passes before. Its own: hue, rainbow, colour, light, width of the lines, look, how many, stagger.
// Lets a shader, by its place in `target`, paint the body that comes next, as the camera sees it.
static void draw_skin(Frame *frame, const VizPass *pass) {
    const NSUInteger width = viz.target.width, height = viz.target.height;
    if (viz.skins[0].width != width || viz.skins[0].height != height) {
        for (int i = 0; i < 2; i++) viz.skins[i] = viz_make_texture(SCENE_FORMAT, width, height, MTLStorageModePrivate, false);
        MTLTextureDescriptor *wanted = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float width:width height:height mipmapped:NO];
        wanted.usage = MTLTextureUsageRenderTarget;
        wanted.storageMode = MTLStorageModePrivate;
        viz.skin_depth = [viz.device newTextureWithDescriptor:wanted];
        if (!viz.skins[0] || !viz.skins[1]) viz.skin_depth = nil;
    }
    if (!viz.skin_depth) return;
    VizBody *body = viz_body(pass->first);
    id<MTLRenderPipelineState> shader = pass->target < VIZ_SHADERS ? frame->shaders[pass->target] : nil;
    MTLRenderPassDescriptor *descriptor = [MTLRenderPassDescriptor renderPassDescriptor];
    for (NSUInteger i = 0; i < 2; i++) {
        descriptor.colorAttachments[i].texture = viz.skins[i];
        descriptor.colorAttachments[i].loadAction = MTLLoadActionClear;
        descriptor.colorAttachments[i].clearColor = MTLClearColorMake(0, 0, 0, 0);
        descriptor.colorAttachments[i].storeAction = MTLStoreActionStore;
    }
    descriptor.depthAttachment.texture = viz.skin_depth;
    descriptor.depthAttachment.loadAction = MTLLoadActionClear;
    descriptor.depthAttachment.clearDepth = 1.0;
    descriptor.depthAttachment.storeAction = MTLStoreActionDontCare;
    id<MTLRenderCommandEncoder> encoder = [frame->commands renderCommandEncoderWithDescriptor:descriptor];
    if (body && shader && pass->count > 0) {
        float set[BODY_FLOATS] = {0}, skin[SKIN_FLOATS];
        memcpy(set, pass->set, sizeof pass->set);
        set[ARRANGED] = (float)(pass->second >> 2 & 7);
        set_stretch(set, pass->second, frame->stretch);
        VizBody *other = deform_of(frame, pass, set);
        id<MTLBuffer> bones = bones_of(frame, body, pass, SKIN_POSE, other);
        set[IS_POSED] = bones != nil;
        memcpy(frame->view + PLACE_AT, frame->more, sizeof pass->set);
        [encoder setRenderPipelineState:shader];
        [encoder setDepthStencilState:viz.nearest];
        [encoder setVertexBuffer:body.corners offset:0 atIndex:0];
        [encoder setVertexBuffer:bones ? bones : body.corners offset:0 atIndex:3];
        [encoder setVertexBytes:frame->view length:sizeof frame->view atIndex:1];
        [encoder setVertexBytes:set length:sizeof set atIndex:2];
        [encoder setFragmentSamplerState:viz.sampler atIndex:SKIN_BINDING + 1];
        const bool taken = pass->second & 1;
        const Model *model = !body.model || body.model->part_count == 0 || pass->second & IN_KNOB_COLOURS ? NULL : body.model;
        for (uint32_t i = 0; i < (model ? model->part_count : 1); i++) {
            const ModelPart *part = model ? &model->parts[i] : NULL;
            if (part && pass->second & SOME_PARTS && !(frame->parts >> part->material & 1)) continue;
            set_skin(skin, body.model, part, set, frame->more + 8, taken);
            [encoder setFragmentBytes:skin length:sizeof skin atIndex:SKIN_BINDING];
            [encoder setFragmentTexture:taken ? frame->slots[pass->source] : skin[SKIN_HAS] > 0 ? body.textures[(NSUInteger)part->textures[OF_COLOR]] : viz.black atIndex:SKIN_BINDING + 1];
            draw_body(encoder, set, body, part, other, pass->count);
        }
    }
    [encoder endEncoding];
}

static void draw_solids(Frame *frame, const VizPass *pass, id<MTLTexture> target) {
    VizBody *body = viz_body(pass->first);
    float set[BODY_FLOATS] = {0};
    memcpy(set, pass->set, sizeof pass->set);
    set[IS_TAKEN] = (float)(pass->second & 1);
    set[PIXEL_IN_POINTS] = (float)CANVAS_HEIGHT / (float)target.height;
    set[ARRANGED] = (float)(pass->second >> 2 & 7);
    set_stretch(set, pass->second, frame->stretch);
    set_picture(set, pass->second, frame->view);
    set[PAINTED] = pass->second & IS_PAINTED && viz.skin_depth ? 1 : 0;
    memcpy(frame->view + PLACE_AT, frame->more, sizeof pass->set);
    memcpy(frame->view + MATERIAL_AT, frame->more + 8, 7 * sizeof(float));
    const bool goes_on = frame->in_room, last = pass->second & 2;
    frame->in_room = true;
    // Lines and clear bodies hide nothing behind them.
    bool lines_only = pass->set[5] == 1.0f || is_clear(frame->view);
    // One body alone only needs the GPU's own tile memory. With more, what is there has to stay for the next.
    const bool alone = !goes_on && last;
    MTLTextureDescriptor *many = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:SCENE_FORMAT width:target.width height:target.height mipmapped:NO];
    many.textureType = MTLTextureType2DMultisample;
    many.sampleCount = SOLID_SAMPLES;
    many.usage = MTLTextureUsageRenderTarget;
    many.storageMode = alone ? MTLStorageModeMemoryless : MTLStorageModePrivate;
    if (!alone && (viz.many.width != target.width || viz.many.height != target.height)) {
        viz.many = [viz.device newTextureWithDescriptor:many];
        many.pixelFormat = MTLPixelFormatDepth32Float;
        viz.many_depth = [viz.device newTextureWithDescriptor:many];
        many.pixelFormat = SCENE_FORMAT;
    }
    MTLRenderPassDescriptor *descriptor = [MTLRenderPassDescriptor renderPassDescriptor];
    descriptor.colorAttachments[0].texture = alone ? [viz.device newTextureWithDescriptor:many] : viz.many;
    if (last) descriptor.colorAttachments[0].resolveTexture = target;
    descriptor.colorAttachments[0].loadAction = goes_on ? MTLLoadActionLoad : MTLLoadActionClear;
    descriptor.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0);
    descriptor.colorAttachments[0].storeAction = last ? MTLStoreActionMultisampleResolve : MTLStoreActionStore;
    many.pixelFormat = MTLPixelFormatDepth32Float;
    descriptor.depthAttachment.texture = alone ? [viz.device newTextureWithDescriptor:many] : viz.many_depth;
    descriptor.depthAttachment.loadAction = goes_on ? MTLLoadActionLoad : MTLLoadActionClear;
    descriptor.depthAttachment.clearDepth = 1.0;
    descriptor.depthAttachment.storeAction = last ? MTLStoreActionDontCare : MTLStoreActionStore;
    id<MTLRenderCommandEncoder> encoder = [frame->commands renderCommandEncoderWithDescriptor:descriptor];
    if (body && pass->count > 0) {
        VizBody *other = deform_of(frame, pass, set);
        id<MTLBuffer> bones = bones_of(frame, body, pass, 16, other);
        set[IS_POSED] = bones != nil;
        [encoder setVertexBuffer:body.corners offset:0 atIndex:0];
        [encoder setVertexBuffer:bones ? bones : body.corners offset:0 atIndex:3];
        [encoder setVertexBytes:frame->view length:sizeof frame->view atIndex:1];
        [encoder setFragmentBytes:frame->view length:sizeof frame->view atIndex:1];
        [encoder setFragmentTexture:frame->slots[pass->source] atIndex:0];
        [encoder setFragmentTexture:viz.shadow ? viz.shadow : viz.black atIndex:1];
        for (NSUInteger k = 2; k < 5; k++) [encoder setFragmentTexture:viz.black atIndex:k];
        for (NSUInteger k = 0; k < 2; k++) [encoder setFragmentTexture:set[PAINTED] > 0 ? viz.skins[k] : viz.black atIndex:5 + k];
        const Model *model = !body.model || body.model->part_count == 0 || pass->second & IN_KNOB_COLOURS ? NULL : body.model;
        // Glass and the like after what one sees through it.
        for (int clear = 0; clear < (model || set[AS_PICTURE] > 0 ? 2 : 1); clear++) {
            set[PART_OF_PICTURE] = (float)(clear + 1);
            const bool over = lines_only || clear;
            [encoder setRenderPipelineState:over ? viz.solid_lines : viz.solids];
            [encoder setDepthStencilState:over ? viz.all : viz.nearest];
            for (uint32_t i = 0; i < (model ? model->part_count : 1); i++) {
                const ModelPart *part = model ? &model->parts[i] : NULL;
            if (part && pass->second & SOME_PARTS && !(frame->parts >> part->material & 1)) continue;
                if (part && (part->clear != (clear == 1) || (pass->second & SOME_PARTS && !(frame->parts >> part->material & 1)))) continue;
                if (part) {
                    set_part(set, part, set[IS_TAKEN] > 0);
                    for (int k = 0; k < KINDS_OF_TEXTURE; k++) if (part->textures[k] >= 0 && (k != OF_COLOR || set[IS_TAKEN] == 0)) [encoder setFragmentTexture:body.textures[(NSUInteger)part->textures[k]] atIndex:k == OF_COLOR ? 0 : (NSUInteger)k + 1];
                }
                [encoder setFragmentBytes:set length:sizeof set atIndex:2];
                draw_body(encoder, set, body, part, other, pass->count);
            }
        }
    }
    [encoder endEncoding];
}

static void run_pass(Frame *frame, const VizPass *pass) {
    bool finishing = pass->kind == VIZ_FINISH;
    if (pass->kind >= VIZ_KINDS || pass->source >= VIZ_SLOTS || (pass->second >= VIZ_SLOTS && pass->kind != VIZ_SOLID && pass->kind != VIZ_SKIN && pass->kind != VIZ_SHADE)) return;
    if (finishing && pass->target && !(pass->target == 1 ? viz.cue : viz.room)) return;
    if (pass->kind == VIZ_STIR) return stir(frame, pass);
    if (pass->kind == VIZ_MORE) {
        memmove(frame->more + 8, frame->more, sizeof frame->more - sizeof pass->set);
        memcpy(frame->more, pass->set, sizeof pass->set);
        return;
    }
    if (pass->kind == VIZ_SPACE) {
        memcpy(frame->view, pass->set, sizeof pass->set);
        memcpy(frame->view + 8, frame->more, sizeof pass->set);
        frame->view[LAMP_COUNT] = 0;
        frame->view[SHADOW_LAMP] = -1;
        frame->in_room = false;
        return;
    }
    if (pass->kind == VIZ_LAMP) {
        const int n = (int)frame->view[LAMP_COUNT];
        if (n >= MOST_LAMPS) return;
        memcpy(frame->view + LAMPS + n * 16, pass->set, sizeof pass->set);
        memcpy(frame->view + LAMPS + n * 16 + 8, frame->more, sizeof pass->set);
        frame->view[LAMP_COUNT] = (float)(n + 1);
        return;
    }
    if (pass->kind == VIZ_DARK) return begin_shadow(frame, pass);
    if (pass->kind == VIZ_PARTS) {
        frame->parts = pass->first | (uint64_t)pass->count << 32;
        return;
    }
    if (pass->kind == VIZ_STRETCH) {
        memcpy(frame->stretch, pass->set, sizeof pass->set);
        return;
    }
    if (pass->kind == VIZ_DEFORM) {
        take_deform(&frame->deform, pass, frame->more);
        return;
    }
    if (pass->kind == VIZ_SHADE) return draw_shadow(frame, pass);
    if (pass->kind == VIZ_SKIN) return draw_skin(frame, pass);
    if (!finishing && (pass->target < VIZ_FIRST_PICTURE || pass->target >= VIZ_SLOTS)) return;
    id<MTLTexture> target = finishing ? (pass->target == 1 ? viz.cue : pass->target ? viz.room : viz.target) : viz.pictures[pass->target - VIZ_FIRST_PICTURE];
    if (pass->kind == VIZ_DRAW) return draw_shapes(frame, pass, target);
    if (pass->kind == VIZ_SHADER) return run_shader(frame, pass, target);
    if (pass->kind == VIZ_SPARKS) return draw_sparks(frame, pass, target);
    if (pass->kind == VIZ_SOLID) return draw_solids(frame, pass, target);

    id<MTLTexture> source = frame->slots[pass->source], second = frame->slots[pass->second];
    // These also read smaller copies of the picture.
    bool in_cells = pass->kind == VIZ_PIXELATE || pass->kind == VIZ_HALFTONE || pass->kind == VIZ_ASCII;
    bool soft = pass->kind == VIZ_GLOW || pass->kind == VIZ_BLUR || pass->kind == VIZ_RAYS || in_cells;
    // The same count as in `mean` in scene.metal.inc.
    int copies = in_cells ? (int)MIN(MAX(floorf(log2f(MAX(pass->set[0], 1.0f) * 0.25f)), 0.0f), (float)BLOOM_LEVELS)
               : pass->kind == VIZ_RAYS ? 2 : pass->kind == VIZ_GLOW ? GLOW_LEVELS : BLOOM_LEVELS;
    if (soft) shrink(frame, source, copies);
    id<MTLRenderCommandEncoder> encoder = begin_pass(frame->commands, target, MTLLoadActionDontCare);
    [encoder setFragmentBytes:pass->set length:sizeof pass->set atIndex:0];
    if (pass->kind == VIZ_TUNNEL) {
        [encoder setFragmentBytes:frame->more length:sizeof frame->more atIndex:1];
        [encoder setFragmentBytes:pass->set length:sizeof pass->set atIndex:2];
    } else {
        const uint32_t frame_number = frame_of_60();
        [encoder setFragmentBytes:&frame_number length:sizeof frame_number atIndex:1];
    }
    [encoder setFragmentTexture:source atIndex:0];
    if (soft) {
        for (int i = 0; i < BLOOM_LEVELS; i++) [encoder setFragmentTexture:viz.bloom[i] atIndex:(NSUInteger)i + 1];
    } else {
        [encoder setFragmentTexture:second atIndex:1];
    }
    draw_screen(encoder, viz.effects[pass->kind]);
    [encoder endEncoding];
}

// The picture Shadertoy shaders expect of music: pitches in the first row, the wave in the second.
static void write_sound(id<MTLTexture> texture, const float *sound, size_t len) {
    uint8_t rows[2][SOUND_WIDTH] = {0};
    if (len >= VIZ_BARS + VIZ_WAVE) {
        for (int x = 0; x < SOUND_WIDTH; x++) {
            float at = (float)x / SOUND_WIDTH * (VIZ_BARS - 1), part = at - floorf(at);
            float bar = sound[(int)at] * (1.0f - part) + sound[(int)at + 1] * part;
            rows[0][x] = (uint8_t)(MIN(MAX(bar, 0.0f), 1.0f) * 255.0f);
            rows[1][x] = (uint8_t)(MIN(MAX(sound[VIZ_BARS + x * VIZ_WAVE / SOUND_WIDTH] * 0.5f + 0.5f, 0.0f), 1.0f) * 255.0f);
        }
    }
    [texture replaceRegion:MTLRegionMake2D(0, 0, SOUND_WIDTH, 2) mipmapLevel:0 withBytes:rows bytesPerRow:SOUND_WIDTH];
}

// Copies a finished picture for the window, which gets to see it once the GPU is done.
static void copy_preview(id<MTLCommandBuffer> commands, id<MTLTexture> from, uint32_t which) {
    uint32_t place = viz.frame % PREVIEWS;
    os_unfair_lock_lock(&viz.lock);
    id<MTLTexture> target = viz.previews[which][place];
    os_unfair_lock_unlock(&viz.lock);
    if (!target) return;
    // From before the output changed its size: its window asks for new ones by itself.
    if (which == FOR_SCREEN && target.height != from.height) return viz_screen_stop_copies();
    id<MTLRenderCommandEncoder> encoder = begin_pass(commands, target, MTLLoadActionDontCare);
    [encoder setFragmentTexture:from atIndex:0];
    draw_screen(encoder, which == FOR_SCREEN ? viz.show : viz.copy);
    [encoder endEncoding];
    [commands addCompletedHandler:^(id<MTLCommandBuffer> done) {
        os_unfair_lock_lock(&viz.lock);
        if (viz.previews[which][place] == target) viz.preview_shown[which] = place;
        os_unfair_lock_unlock(&viz.lock);
    }];
}

uint64_t viz_render(const VizShape *shapes, size_t shape_count, const VizPass *passes,
                    size_t pass_count, const float *sound, size_t sound_len) {
    @autoreleasepool {
        if (dispatch_semaphore_wait(viz.slots, DISPATCH_TIME_NOW) != 0) return 0;
        bool has_cue = false, has_room = false;
        for (size_t i = 0; i < pass_count; i++) {
            if (passes[i].kind == VIZ_FINISH && passes[i].target) *(passes[i].target == 1 ? &has_cue : &has_room) = true;
            uint32_t slots[3] = {passes[i].target, passes[i].source, passes[i].second};
            for (int k = 0; k < 3; k++) {
                if (slots[k] >= VIZ_FIRST_PICTURE && slots[k] < VIZ_SLOTS && !make_picture(slots[k] - VIZ_FIRST_PICTURE)) {
                    atomic_fetch_add(&gpu_errors, 1);
                    dispatch_semaphore_signal(viz.slots);
                    return 0;
                }
            }
        }
        if (has_cue && !viz.cue) viz.cue = viz_make_texture(MTLPixelFormatBGRA8Unorm, viz.target.width, viz.target.height, MTLStorageModePrivate, false);
        has_cue = has_cue && viz.cue;
        if (has_room && !viz.room) viz.room = viz_make_texture(MTLPixelFormatBGRA8Unorm, viz.target.width, viz.target.height, MTLStorageModePrivate, false);
        has_room = has_room && viz.room;
        // Each frame in flight owns one buffer, so the GPU never reads this one.
        Frame frame = {.shapes = viz.shapes[viz.frame % FRAMES_IN_FLIGHT]};
        for (size_t e = 0; e < VIZ_EARS; e++) {
            const size_t at = e * (VIZ_BARS + VIZ_WAVE);
            frame.sound[e] = viz.sound[viz.frame % FRAMES_IN_FLIGHT][e];
            if (e == 0 || at < sound_len) write_sound(frame.sound[e], sound + at, sound_len - at);
        }
        if (shape_count > viz.max_shapes) shape_count = viz.max_shapes;
        memcpy(frame.shapes.contents, shapes, shape_count * sizeof *shapes);
        os_unfair_lock_lock(&viz.lock);
        for (int i = 0; i < VIZ_SHADERS; i++) frame.shaders[i] = viz.shaders[i];
        for (int i = 0; i < VIZ_IMAGES; i++) frame.slots[i] = viz.images[i] ?: viz.clear;
        os_unfair_lock_unlock(&viz.lock);
        NSMutableArray *held = [NSMutableArray array];
        for (int i = 0; i < VIZ_MEDIA; i++) frame.slots[VIZ_IMAGES + i] = viz_media_texture(i, held) ?: viz.clear;
        for (int i = 0; i < VIZ_PICTURES; i++) {
            // Memory of effects that are long gone goes back; frames on the GPU keep what they use.
            if (viz.frame - viz.picture_used[i] > PICTURE_LIFE) viz.pictures[i] = nil;
            frame.slots[VIZ_FIRST_PICTURE + i] = viz.pictures[i] ?: viz.clear;
        }

        frame.commands = [viz.queue commandBuffer];
        for (size_t i = 0; i < pass_count; i++) {
            if (passes[i].kind != VIZ_DRAW || (size_t)passes[i].first + passes[i].count <= shape_count) run_pass(&frame, &passes[i]);
        }
        copy_preview(frame.commands, viz.target, OF_OUTPUT);
        copy_preview(frame.commands, viz.target, FOR_SCREEN);
        if (has_cue) copy_preview(frame.commands, viz.cue, OF_CUE);
        if (has_room) copy_preview(frame.commands, viz.room, OF_ROOM);
        [viz.server publishTexture:viz.target turnedBy:viz.turn onCommandBuffer:frame.commands];
        if (ndi_wants()) copy_for_ndi(frame.commands, viz.target, frame_clock.fps);
        [frame.commands addCompletedHandler:^(id<MTLCommandBuffer> done) {
            (void)held.count;
            frame_finished(done, has_cue);
        }];
        [frame.commands commit];
        viz.frame++;
        os_unfair_lock_lock(&viz.lock);
        viz.shape_count = (float)shape_count;
        viz.screens = frame.screens;
        viz.pass_count = (float)pass_count;
        os_unfair_lock_unlock(&viz.lock);
        return 1;
    }
}

void viz_load(float *out, size_t cap) {
    if (cap < 3) return;
    os_unfair_lock_lock(&viz.lock);
    out[0] = viz.shape_count;
    out[1] = viz.screens;
    out[2] = viz.pass_count;
    os_unfair_lock_unlock(&viz.lock);
}

// Makes the copies of one kind if there are none yet.
static bool make_copies(uint32_t which, NSUInteger width, NSUInteger height) {
    os_unfair_lock_lock(&viz.lock);
    bool there = viz.previews[which][0];
    os_unfair_lock_unlock(&viz.lock);
    if (there || !viz.device) return there;
    id<MTLTexture> made[PREVIEWS], views[PREVIEWS];
    MTLTextureDescriptor *descriptor = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:width height:height mipmapped:NO];
    descriptor.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead | MTLTextureUsagePixelFormatView;
    descriptor.storageMode = MTLStorageModePrivate;
    for (int i = 0; i < PREVIEWS; i++) {
        made[i] = [viz.device newTextureWithDescriptor:descriptor];
        views[i] = [made[i] newTextureViewWithPixelFormat:MTLPixelFormatBGRA8Unorm_sRGB];
        if (!views[i]) return false;
    }
    os_unfair_lock_lock(&viz.lock);
    for (int i = 0; i < PREVIEWS; i++) {
        viz.previews[which][i] = made[i];
        viz.preview_views[which][i] = views[i];
    }
    viz.preview_shown[which] = PREVIEWS;
    os_unfair_lock_unlock(&viz.lock);
    return true;
}

uint64_t viz_preview_texture(uint32_t which) {
    if (which > OF_ROOM) return 0;
    @autoreleasepool {
        if (!make_copies(which, VIZ_PANE_WIDTH, VIZ_PANE_HEIGHT)) return 0;
        os_unfair_lock_lock(&viz.lock);
        uint64_t shown = (uint64_t)(uintptr_t)(__bridge void *)viz.preview_views[which][viz.preview_shown[which] % PREVIEWS];
        os_unfair_lock_unlock(&viz.lock);
        return shown;
    }
}

uint64_t viz_preview_pixels(uint32_t which, uint8_t *out, size_t cap) {
    enum { STRIDE = VIZ_PANE_WIDTH * 4, BYTES = STRIDE * VIZ_PANE_HEIGHT };
    if (which > OF_ROOM || cap < BYTES) return 0;
    @autoreleasepool {
        if (!make_copies(which, VIZ_PANE_WIDTH, VIZ_PANE_HEIGHT)) return 0;
        const CFTimeInterval now = CACurrentMediaTime();
        if (asked.commands) {
            const MTLCommandBufferStatus status = asked.commands.status;
            if (status < MTLCommandBufferStatusCompleted) return 0;
            asked.commands = nil;
            // What nobody came for in time shows something else by now.
            if (status == MTLCommandBufferStatusCompleted && asked.which == which && now - asked.at < 0.25) {
                memcpy(out, asked.pixels.contents, BYTES);
                return 1;
            }
        }
        os_unfair_lock_lock(&viz.lock);
        const uint32_t shown = viz.preview_shown[which];
        id<MTLTexture> from = shown < PREVIEWS ? viz.previews[which][shown] : nil; // none is finished yet
        os_unfair_lock_unlock(&viz.lock);
        if (!from) return 0;
        if (!asked.pixels) asked.pixels = [viz.device newBufferWithLength:BYTES options:MTLResourceStorageModeShared];
        id<MTLCommandBuffer> commands = [viz.queue commandBuffer];
        if (!asked.pixels || !commands) return 0;
        id<MTLBlitCommandEncoder> encoder = [commands blitCommandEncoder];
        [encoder copyFromTexture:from sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(VIZ_PANE_WIDTH, VIZ_PANE_HEIGHT, 1)
                        toBuffer:asked.pixels destinationOffset:0 destinationBytesPerRow:STRIDE destinationBytesPerImage:BYTES];
        [encoder endEncoding];
        [commands commit];
        asked.commands = commands;
        asked.which = which;
        asked.at = now;
        return 0;
    }
}

id<MTLTexture> viz_screen_texture(void) {
    id<MTLTexture> target = output_picture();
    if (!target || !make_copies(FOR_SCREEN, target.width, target.height)) return nil;
    os_unfair_lock_lock(&viz.lock);
    uint32_t shown = viz.preview_shown[FOR_SCREEN];
    id<MTLTexture> frame = shown < PREVIEWS ? viz.previews[FOR_SCREEN][shown] : nil; // none is finished yet
    os_unfair_lock_unlock(&viz.lock);
    return frame;
}

void viz_screen_stop_copies(void) {
    os_unfair_lock_lock(&viz.lock);
    for (int i = 0; i < PREVIEWS; i++) viz.previews[FOR_SCREEN][i] = viz.preview_views[FOR_SCREEN][i] = nil;
    os_unfair_lock_unlock(&viz.lock);
}

id<MTLRenderPipelineState> viz_show_pipeline(void) { return viz.show; }

// --- Pictures -----------------------------------------------------------------------------

bool viz_write_picture(id<MTLTexture> texture, NSString *path, uint32_t width, bool bottom_first) {
    size_t stride = texture.width * 4;
    NSMutableData *pixels = [NSMutableData dataWithLength:stride * texture.height];
    [texture getBytes:pixels.mutableBytes bytesPerRow:stride fromRegion:MTLRegionMake2D(0, 0, texture.width, texture.height) mipmapLevel:0];
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef context = CGBitmapContextCreate(pixels.mutableBytes, texture.width, texture.height, 8, stride, space, (uint32_t)kCGImageAlphaNoneSkipFirst | (uint32_t)kCGBitmapByteOrder32Little);
    if (bottom_first) {
        NSMutableData *row = [NSMutableData dataWithLength:stride];
        for (size_t top = 0, low = texture.height - 1; top < low; top++, low--) {
            uint8_t *a = (uint8_t *)pixels.mutableBytes + top * stride, *b = (uint8_t *)pixels.mutableBytes + low * stride;
            memcpy(row.mutableBytes, a, stride), memcpy(a, b, stride), memcpy(b, row.bytes, stride);
        }
    }
    CGImageRef image = CGBitmapContextCreateImage(context);
    if (width > 0 && width < texture.width) {
        size_t height = texture.height * width / texture.width;
        CGContextRef small = CGBitmapContextCreate(NULL, width, height, 8, 0, space, (uint32_t)kCGImageAlphaNoneSkipFirst | (uint32_t)kCGBitmapByteOrder32Little);
        CGContextSetInterpolationQuality(small, kCGInterpolationHigh);
        CGContextDrawImage(small, CGRectMake(0, 0, width, height), image);
        CGImageRelease(image);
        image = CGBitmapContextCreateImage(small);
        CGContextRelease(small);
    }
    UTType *type = [path.pathExtension isEqualToString:@"jpg"] ? UTTypeJPEG : UTTypePNG;
    CGImageDestinationRef file = CGImageDestinationCreateWithURL((__bridge CFURLRef)[NSURL fileURLWithPath:path], (__bridge CFStringRef)type.identifier, 1, NULL);
    bool ok = false;
    if (file) {
        CGImageDestinationAddImage(file, image, NULL);
        ok = CGImageDestinationFinalize(file);
        CFRelease(file);
    }
    CGImageRelease(image);
    CGContextRelease(context);
    CGColorSpaceRelease(space);
    return ok;
}

uint64_t viz_snapshot(const uint8_t *path, size_t path_len, uint32_t width) {
    @autoreleasepool {
        NSString *file = viz_string(path, path_len);
        id<MTLTexture> target = output_picture();
        id<MTLTexture> copy = viz_make_texture(MTLPixelFormatBGRA8Unorm, target.width, target.height, MTLStorageModeShared, false);
        id<MTLCommandBuffer> commands = [viz.queue commandBuffer];
        id<MTLBlitCommandEncoder> blit = [commands blitCommandEncoder];
        [blit copyFromTexture:target toTexture:copy];
        [blit endEncoding];
        [commands commit];
        [commands waitUntilCompleted];
        if (file && viz_write_picture(copy, file, width, false)) return 1;
        viz_fail("could not write %s", file.UTF8String);
        return 0;
    }
}

// --- Status -------------------------------------------------------------------------------

uint64_t viz_take_gpu_ms(float *out, size_t cap) {
    os_unfair_lock_lock(&viz.lock);
    size_t count = viz.gpu_count < cap ? viz.gpu_count : cap;
    memcpy(out, viz.gpu_ms, count * sizeof *out);
    viz.gpu_count = 0;
    os_unfair_lock_unlock(&viz.lock);
    return count;
}

uint64_t viz_cue_slow(void) {
    os_unfair_lock_lock(&viz.lock);
    uint64_t slow = viz.cue_slow;
    os_unfair_lock_unlock(&viz.lock);
    return slow;
}

uint64_t viz_gpu_errors(void) { return atomic_load(&gpu_errors); }
uint64_t viz_has_clients(void) { return viz.server.hasClients; }
uint64_t viz_thermal_state(void) { return (uint64_t)NSProcessInfo.processInfo.thermalState; }

void viz_pump(uint32_t milliseconds) {
    @autoreleasepool {
        // A run loop with no sources returns at once; sleep so callers never spin.
        if (CFRunLoopRunInMode(kCFRunLoopDefaultMode, milliseconds / 1000.0, false) == kCFRunLoopRunFinished) {
            usleep(milliseconds * 1000);
        }
    }
}

void viz_image_keep(uint64_t slots) {
    os_unfair_lock_lock(&viz.lock);
    for (int i = 0; i < VIZ_IMAGES; i++) {
        if (slots >> i & 1) continue;
        // A frame still on the GPU holds on to the texture itself.
        viz.images[i] = nil;
        viz.image_paths[i] = nil;
    }
    os_unfair_lock_unlock(&viz.lock);
}

void viz_show_link(const uint8_t *link, size_t len) {
    @autoreleasepool {
        NSString *asked = viz_string(link, len);
        [NSWorkspace.sharedWorkspace openURL:[asked hasPrefix:@"https://"] ? [NSURL URLWithString:asked] : [NSURL fileURLWithPath:asked]];
    }
}

void viz_clipboard_write(const uint8_t *text, size_t len) {
    @autoreleasepool {
        [NSPasteboard.generalPasteboard clearContents];
        [NSPasteboard.generalPasteboard setString:viz_string(text, len) ?: @"" forType:NSPasteboardTypeString];
    }
}

uint64_t viz_clipboard_read(uint8_t *out, size_t cap) {
    @autoreleasepool {
        NSData *text = [[NSPasteboard.generalPasteboard stringForType:NSPasteboardTypeString] dataUsingEncoding:NSUTF8StringEncoding];
        if (text.length <= cap) memcpy(out, text.bytes, text.length);
        return text.length;
    }
}

uint64_t viz_ask_file(uint32_t what, const uint8_t *title, size_t title_len, const uint8_t *folder, size_t folder_len, uint8_t *out, size_t cap) {
    @autoreleasepool {
        bool saving = what == VIZ_SAVE_PROJECT;
        NSSavePanel *panel = saving ? [NSSavePanel savePanel] : [NSOpenPanel openPanel];
        panel.message = viz_string(title, title_len);
        if (folder_len > 0) panel.directoryURL = [NSURL fileURLWithPath:viz_string(folder, folder_len).stringByExpandingTildeInPath isDirectory:YES];
        switch (what) {
            case VIZ_PICK_IMAGE: panel.allowedContentTypes = @[ UTTypeImage ]; break;
            case VIZ_PICK_VIDEO: panel.allowedContentTypes = @[ UTTypeMovie ]; break;
            case VIZ_PICK_MODEL: {
                NSMutableArray *types = [NSMutableArray array];
                for (NSString *end in @[ @"fbx", @"gltf", @"glb", @"obj", @"stl", @"ply", @"usdz", @"usda", @"usdc", @"usd", @"abc" ]) {
                    UTType *type = [UTType typeWithFilenameExtension:end];
                    if (type) [types addObject:type];
                }
                panel.allowedContentTypes = types;
                break;
            }
            case VIZ_PICK_SOUND: panel.allowedContentTypes = @[ UTTypeAudio ]; break;
            case VIZ_PICK_FONT: panel.allowedContentTypes = @[ UTTypeFont ]; break;
            case VIZ_PICK_MOVES: break; // macOS does not know what an .anim is
            case VIZ_PICK_SHADER: break; // people save them under any extension
            case VIZ_PICK_FOLDER:
                ((NSOpenPanel *)panel).canChooseDirectories = YES;
                ((NSOpenPanel *)panel).canChooseFiles = NO;
                break;
            default: panel.allowedContentTypes = @[ UTTypeJSON ]; break;
        }
        if (saving) panel.nameFieldStringValue = @"Untitled";
        if ([panel runModal] != NSModalResponseOK) return 0;
        const char *path = panel.URL.fileSystemRepresentation;
        size_t len = strlen(path);
        if (len > cap) return 0;
        memcpy(out, path, len);
        return len;
    }
}

uint64_t viz_ask(const uint8_t *question, size_t question_len, const uint8_t *more, size_t more_len, const uint8_t *yes, size_t yes_len, const uint8_t *no, size_t no_len) {
    @autoreleasepool {
        NSAlert *alert = [NSAlert new];
        alert.messageText = viz_string(question, question_len);
        alert.informativeText = viz_string(more, more_len);
        [alert addButtonWithTitle:viz_string(yes, yes_len)];
        // The second button counts as no, so without one Cancel takes its place.
        if (no_len > 0) [alert addButtonWithTitle:viz_string(no, no_len)];
        [alert addButtonWithTitle:@"Cancel"].keyEquivalent = @"\033";
        const NSModalResponse answer = [alert runModal];
        if (answer == NSAlertFirstButtonReturn) return 1;
        return no_len > 0 && answer == NSAlertSecondButtonReturn ? 2 : 0;
    }
}

uint64_t viz_take_pinch(float *out, size_t cap) {
    static id monitor;
    static float factor = 1.0f, x, y;
    if (!monitor) {
        monitor = [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskMagnify
                                                        handler:^NSEvent *(NSEvent *event) {
                                                            NSPoint at = event.locationInWindow;
                                                            factor *= 1.0f + (float)event.magnification;
                                                            x = (float)at.x;
                                                            y = (float)(event.window.contentView.bounds.size.height - at.y);
                                                            return event;
                                                        }];
    }
    if (factor == 1.0f || cap < 3) return 0;
    out[0] = factor;
    out[1] = x;
    out[2] = y;
    factor = 1.0f;
    return 1;
}

void viz_request_stop(void) { atomic_store(&stop_requested, true); }
uint64_t viz_stop_requested(void) { return atomic_load(&stop_requested); }
