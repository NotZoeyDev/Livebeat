// Pictures from elsewhere: still images, folders of them, videos decoded by the media engine, cameras,
// and other apps through Syphon.
#import "../viz.h"
#import "../ndi.h"

#import <AVFoundation/AVFoundation.h>
#import <CoreVideo/CoreVideo.h>
#import <Syphon/SyphonMetalClient.h>
#import <Syphon/SyphonServerDirectory.h>
#import <dlfcn.h>
#import <libproc.h>
#import <ImageIO/ImageIO.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#import <VideoToolbox/VideoToolbox.h>
#import <os/lock.h>
#import <pthread.h>

enum { QUEUED_FRAMES = 8, LARGEST_FOLDER_IMAGE = 2560 };

// --- Still images -------------------------------------------------------------------------

id<MTLTexture> viz_read_image(NSString *file, int largest) {
    CGImageSourceRef source = CGImageSourceCreateWithURL((__bridge CFURLRef)[NSURL fileURLWithPath:file], NULL);
    CGImageRef image = NULL;
    if (source && largest > 0) {
        NSDictionary *options = @{
            (__bridge NSString *)kCGImageSourceCreateThumbnailFromImageAlways : @YES,
            (__bridge NSString *)kCGImageSourceCreateThumbnailWithTransform : @YES,
            (__bridge NSString *)kCGImageSourceThumbnailMaxPixelSize : @(largest),
        };
        image = CGImageSourceCreateThumbnailAtIndex(source, 0, (__bridge CFDictionaryRef)options);
    } else if (source) {
        image = CGImageSourceCreateImageAtIndex(source, 0, NULL);
    }
    if (source) CFRelease(source);
    if (!image) {
        viz_fail("could not read %s", file.UTF8String);
        return nil;
    }
    size_t w = CGImageGetWidth(image), h = CGImageGetHeight(image);
    NSMutableData *pixels = [NSMutableData dataWithLength:w * h * 4];
    CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef context = CGBitmapContextCreate(pixels.mutableBytes, w, h, 8, w * 4, srgb, (uint32_t)kCGImageAlphaPremultipliedLast);
    CGContextDrawImage(context, CGRectMake(0, 0, w, h), image);
    CGContextRelease(context);
    CGColorSpaceRelease(srgb);
    CGImageRelease(image);

    // Premultiplied linear light, so filtering never drags a dark fringe around the edge.
    NSMutableData *linear = [NSMutableData dataWithLength:w * h * 4 * sizeof(__fp16)];
    float table[256];
    for (int i = 0; i < 256; i++) table[i] = i <= 10 ? i / 255.0f / 12.92f : powf((i / 255.0f + 0.055f) / 1.055f, 2.4f);
    const uint8_t *from = pixels.bytes;
    __fp16 *to = linear.mutableBytes;
    for (size_t i = 0; i < w * h * 4; i += 4) {
        uint32_t alpha = from[i + 3];
        for (int c = 0; c < 3; c++) {
            uint32_t value = alpha == 255 ? from[i + c] : alpha ? MIN((from[i + c] * 255u + alpha / 2) / alpha, 255u) : 0;
            to[i + c] = (__fp16)(table[value] * (float)alpha / 255.0f);
        }
        to[i + 3] = (__fp16)((float)alpha / 255.0f);
    }
    id<MTLTexture> made = viz_make_texture(MTLPixelFormatRGBA16Float, w, h, MTLStorageModeShared, true);
    if (!made) {
        viz_fail("the image is too large: %zux%zu", w, h);
        return nil;
    }
    [made replaceRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0 withBytes:linear.bytes bytesPerRow:w * 4 * sizeof(__fp16)];
    viz_fill_mips(made);
    return made;
}

// --- Media --------------------------------------------------------------------------------

// One decoded frame. `backing` keeps the decoder from reusing its memory.
@interface VizPicture : NSObject {
@public
    id<MTLTexture> texture;
    id backing;
    double place; // on a line that runs on through every repeat
}
@end
@implementation VizPicture
@end

// Gives the texture of a picture back once nobody shows it, for the next one.
@interface VizLoan : NSObject {
@public
    NSMutableArray<id<MTLTexture>> *pool;
    id<MTLTexture> texture;
}
@end
@implementation VizLoan
- (void)dealloc {
    enum { SPARES = 4 };
    @synchronized(pool) {
        if (pool.count < SPARES) [pool addObject:texture];
    }
}
@end

@class VizCamera;

@interface VizMedia : NSObject {
@public
    uint64_t owner;
    NSString *path;
    pthread_mutex_t lock;
    pthread_cond_t changed;
    VizPicture *shown;
    float aspect;
    int quarter;
    double duration;
    bool closed;
    // Video
    AVAsset *asset;
    AVAssetTrack *track;
    NSMutableArray<VizPicture *> *queue;
    double start;
    bool jump, landed, broken; // `landed`: a picture came since the last jump
    // Folder
    NSArray<NSString *> *files;
    NSMutableDictionary<NSNumber *, VizPicture *> *loaded;
    NSMutableSet<NSNumber *> *loading;
    NSUInteger now;
    dispatch_queue_t loader;
    // Camera, Syphon or NDI source, by the name the user picked. Tended on the main thread.
    NSString *wanted;
    uint32_t kind; // VIZ_LIVE_...
    CFTimeInterval since; // it was started
    AVCaptureSession *session;
    VizCamera *camera;
    SyphonMetalClient *client; // used by the render thread too, so changed with the lock held
    id<MTLTexture> received;
    NdiInput *ndi;
    NSMutableArray<id<MTLTexture>> *spare; // what its pictures were in
}
@end
@implementation VizMedia
- (instancetype)init {
    self = [super init];
    pthread_mutex_init(&lock, NULL);
    pthread_cond_init(&changed, NULL);
    aspect = 1.0f;
    return self;
}
- (void)dealloc {
    pthread_mutex_destroy(&lock);
    pthread_cond_destroy(&changed);
}
@end

static void stop_live(VizMedia *m);

static VizMedia *media[VIZ_MEDIA];
static os_unfair_lock media_lock = OS_UNFAIR_LOCK_INIT; // guards the table, not what is in it

static VizMedia *media_at(uint64_t slot) {
    if (slot < VIZ_IMAGES || slot >= VIZ_IMAGES + VIZ_MEDIA) return nil;
    os_unfair_lock_lock(&media_lock);
    VizMedia *m = media[slot - VIZ_IMAGES];
    os_unfair_lock_unlock(&media_lock);
    return m;
}

// Until the wanted picture is there, wait for it: only previews do, as the show must go on.
static void wait_for_change(VizMedia *m) {
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += 2;
    pthread_cond_timedwait(&m->changed, &m->lock, &until);
}

// Reads the video from `m->start` to its end into the queue. Returns when it ends, when another
// place is wanted, or when the video goes away. `repeat` is how often it played through before.
static void read_through(VizMedia *m, CVMetalTextureCacheRef cache, double repeat, double from) {
    NSError *error = nil;
    AVAssetReader *reader = [AVAssetReader assetReaderWithAsset:m->asset error:&error];
    NSDictionary *format = @{(id)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_32BGRA), (id)kCVPixelBufferMetalCompatibilityKey : @YES};
    AVAssetReaderTrackOutput *output = [AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:m->track outputSettings:format];
    output.alwaysCopiesSampleData = NO;
    bool ready = reader && [reader canAddOutput:output];
    if (ready) {
        [reader addOutput:output];
        reader.timeRange = CMTimeRangeMake(CMTimeMakeWithSeconds(from, 90000), kCMTimePositiveInfinity);
        ready = [reader startReading];
    }
    uint32_t frames = 0;
    while (ready) {
        @autoreleasepool {
            CMSampleBufferRef sample = [output copyNextSampleBuffer];
            if (!sample) break;
            CVImageBufferRef pixels = CMSampleBufferGetImageBuffer(sample);
            CVMetalTextureRef texture = NULL;
            if (pixels) {
                CVMetalTextureCacheCreateTextureFromImage(NULL, cache, pixels, NULL, MTLPixelFormatBGRA8Unorm_sRGB, CVPixelBufferGetWidth(pixels), CVPixelBufferGetHeight(pixels), 0, &texture);
            }
            VizPicture *picture = nil;
            if (texture) {
                picture = [VizPicture new];
                picture->texture = CVMetalTextureGetTexture(texture);
                picture->backing = CFBridgingRelease(texture);
                picture->place = repeat * m->duration + MAX(CMTimeGetSeconds(CMSampleBufferGetPresentationTimeStamp(sample)), 0.0);
                frames++;
            }
            CFRelease(sample);
            if (!picture) continue;
            pthread_mutex_lock(&m->lock);
            while (m->queue.count >= QUEUED_FRAMES && !m->closed && !m->jump) pthread_cond_wait(&m->changed, &m->lock);
            bool stop = m->closed || m->jump;
            if (!stop) {
                [m->queue addObject:picture];
                m->landed = true;
                pthread_cond_broadcast(&m->changed);
            }
            pthread_mutex_unlock(&m->lock);
            if (stop) {
                [reader cancelReading];
                return;
            }
        }
    }
    // Nothing at all from the start means it never will.
    if (frames == 0 && from == 0.0) {
        pthread_mutex_lock(&m->lock);
        m->broken = true;
        pthread_cond_broadcast(&m->changed);
        while (!m->closed) pthread_cond_wait(&m->changed, &m->lock);
        pthread_mutex_unlock(&m->lock);
    }
}

static void *decode(void *context) {
    VizMedia *m = CFBridgingRelease(context);
    pthread_setname_np("livebeat video");
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INITIATED, 0);
    CVMetalTextureCacheRef cache = NULL;
    CVMetalTextureCacheCreate(NULL, NULL, viz_device(), NULL, &cache);
    pthread_mutex_lock(&m->lock);
    while (!m->closed && cache) {
        double repeat = floor(m->start / m->duration), from = m->start - repeat * m->duration;
        m->jump = false;
        pthread_mutex_unlock(&m->lock);
        @autoreleasepool { read_through(m, cache, repeat, from); }
        CVMetalTextureCacheFlush(cache, 0);
        pthread_mutex_lock(&m->lock);
        // On to the next repeat without a gap, unless somewhere else was asked for.
        if (!m->jump) m->start = (repeat + 1.0) * m->duration;
    }
    pthread_mutex_unlock(&m->lock);
    if (cache) CFRelease(cache);
    return NULL;
}

// The slot for a new medium, or that of the same one opened before.
static uint64_t place_for(uint64_t owner, NSString *path, bool *known) {
    uint64_t slot = UINT64_MAX;
    *known = false;
    os_unfair_lock_lock(&media_lock);
    for (int i = VIZ_MEDIA - 1; i >= 0; i--) {
        if (media[i] && media[i]->owner == owner && [media[i]->path isEqualToString:path]) {
            *known = true;
            slot = (uint64_t)i + VIZ_IMAGES;
            break;
        }
        if (!media[i]) slot = (uint64_t)i + VIZ_IMAGES;
    }
    os_unfair_lock_unlock(&media_lock);
    if (slot == UINT64_MAX) viz_fail("%d videos, folders and live inputs are open already; remove one first", VIZ_MEDIA);
    return slot;
}

static uint64_t give(uint64_t slot, VizMedia *m) {
    os_unfair_lock_lock(&media_lock);
    media[slot - VIZ_IMAGES] = m;
    os_unfair_lock_unlock(&media_lock);
    return slot;
}

uint64_t viz_video_open(uint64_t owner, const uint8_t *path, size_t path_len) {
    @autoreleasepool {
        NSString *file = viz_string(path, path_len).stringByExpandingTildeInPath;
        BOOL folder = NO;
        if (file.length == 0 || ![NSFileManager.defaultManager fileExistsAtPath:file isDirectory:&folder] || folder) {
            viz_fail(file.length ? "there is no video at %s" : "no video chosen", file.UTF8String);
            return UINT64_MAX;
        }
        bool known;
        uint64_t slot = place_for(owner, file, &known);
        if (known || slot == UINT64_MAX) return slot;

        // macOS only offers this decoder to those who ask.
        VTRegisterSupplementalVideoDecoderIfAvailable(kCMVideoCodecType_VP9);
        VizMedia *m = [VizMedia new];
        m->owner = owner;
        m->path = file;
        m->asset = [AVURLAsset URLAssetWithURL:[NSURL fileURLWithPath:file] options:@{AVURLAssetPreferPreciseDurationAndTimingKey : @YES}];
        __block NSArray<AVAssetTrack *> *tracks = nil;
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        [m->asset loadTracksWithMediaType:AVMediaTypeVideo completionHandler:^(NSArray<AVAssetTrack *> *found, NSError *error) {
            tracks = found;
            dispatch_semaphore_signal(done);
        }];
        if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC)) != 0 || tracks.count == 0 || !tracks[0].decodable) {
            viz_fail("macOS cannot play the video in %s", file.lastPathComponent.UTF8String);
            return UINT64_MAX;
        }
        m->track = tracks[0];
        m->duration = CMTimeGetSeconds(CMTimeRangeGetEnd(m->track.timeRange));
        CGSize size = m->track.naturalSize;
        if (!(m->duration > 0.0) || size.width < 1 || size.height < 1) {
            viz_fail("%s has no picture", file.lastPathComponent.UTF8String);
            return UINT64_MAX;
        }
        // Phones film sideways and note how to turn it.
        CGAffineTransform t = m->track.preferredTransform;
        m->quarter = ((int)lround(atan2(t.b, t.a) / M_PI_2) + 4) % 4;
        m->aspect = (float)(m->quarter % 2 ? size.width / size.height : size.height / size.width);
        m->queue = [NSMutableArray array];
        pthread_t thread;
        void *context = (void *)CFBridgingRetain(m);
        if (pthread_create(&thread, NULL, decode, context) != 0) {
            CFRelease(context);
            viz_fail("could not start decoding");
            return UINT64_MAX;
        }
        pthread_detach(thread);
        return give(slot, m);
    }
}

void viz_video_want(uint64_t slot, double place) {
    VizMedia *m = media_at(slot);
    if (!m || !m->queue || !isfinite(place) || place < 0.0) return;
    pthread_mutex_lock(&m->lock);
    for (;;) {
        double newest = m->queue.count ? m->queue.lastObject->place : m->start;
        // Back in time, or so far ahead that decoding up to there would take longer than a jump.
        bool behind = m->shown && place < m->shown->place - 0.05;
        // One jump ends before the next begins, and what it found is shown even if the place moved on since. Dragged or
        // played backwards, the picture would otherwise never change.
        if (!m->jump && (m->landed || !m->shown) && (behind || place > newest + 1.5)) {
            if (m->queue.count && floor(m->queue[0]->place / m->duration) == floor(place / m->duration)) m->shown = m->queue[0];
            m->landed = false;
            [m->queue removeAllObjects];
            m->start = place;
            m->jump = true;
            if (m->shown) m->shown->place = place;
        }
        bool moved = false;
        while (m->queue.count && m->queue[0]->place <= place + 0.001) {
            m->shown = m->queue[0];
            [m->queue removeObjectAtIndex:0];
            moved = true;
        }
        if (moved || m->jump) pthread_cond_broadcast(&m->changed);
        // The one after the right one is known to be too late, or the right one is not there yet.
        bool ready = m->queue.count > 0 && m->shown && !m->jump;
        if (ready || m->broken || !viz_is_preview()) break;
        wait_for_change(m);
    }
    pthread_mutex_unlock(&m->lock);
}

uint64_t viz_folder_open(uint64_t owner, const uint8_t *path, size_t path_len) {
    @autoreleasepool {
        NSString *folder = viz_string(path, path_len).stringByExpandingTildeInPath;
        NSArray<NSString *> *names = folder.length ? [NSFileManager.defaultManager contentsOfDirectoryAtPath:folder error:NULL] : nil;
        if (!names) {
            viz_fail(folder.length ? "there is no folder at %s" : "no folder chosen", folder.UTF8String);
            return UINT64_MAX;
        }
        NSMutableArray<NSString *> *files = [NSMutableArray array];
        for (NSString *name in [names sortedArrayUsingSelector:@selector(localizedStandardCompare:)]) {
            UTType *type = [UTType typeWithFilenameExtension:name.pathExtension];
            if (![name hasPrefix:@"."] && [type conformsToType:UTTypeImage]) [files addObject:[folder stringByAppendingPathComponent:name]];
        }
        if (files.count == 0) {
            viz_fail("there are no pictures in %s", folder.UTF8String);
            return UINT64_MAX;
        }
        bool known;
        uint64_t slot = place_for(owner, folder, &known);
        if (slot == UINT64_MAX) return slot;
        // The same folder may have gained pictures since.
        if (known && [media_at(slot)->files isEqualToArray:files]) return slot;
        VizMedia *m = [VizMedia new];
        m->owner = owner;
        m->path = folder;
        m->files = files;
        m->loaded = [NSMutableDictionary dictionary];
        m->loading = [NSMutableSet set];
        m->loader = dispatch_queue_create("livebeat pictures", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_UTILITY, 0));
        return give(slot, m);
    }
}

// Call with the lock held.
static void load_picture(VizMedia *m, NSUInteger index) {
    NSNumber *key = @(index);
    if (m->loaded[key] || [m->loading containsObject:key]) return;
    [m->loading addObject:key];
    dispatch_async(m->loader, ^{
        VizPicture *picture = [VizPicture new];
        picture->texture = viz_read_image(m->files[index], LARGEST_FOLDER_IMAGE);
        pthread_mutex_lock(&m->lock);
        [m->loading removeObject:key];
        m->loaded[key] = picture; // without a texture when it cannot be read, so it is not tried again
        pthread_cond_broadcast(&m->changed);
        pthread_mutex_unlock(&m->lock);
    });
}

void viz_folder_want(uint64_t slot, uint64_t now, uint64_t next) {
    @autoreleasepool {
        VizMedia *m = media_at(slot);
        if (!m || !m->files) return;
        pthread_mutex_lock(&m->lock);
        NSUInteger count = m->files.count;
        now %= count;
        next %= count;
        load_picture(m, now);
        load_picture(m, next);
        while (!m->loaded[@(now)] && viz_is_preview()) wait_for_change(m);
        VizPicture *ready = m->loaded[@(now)];
        // Until it is loaded, and for one that cannot be read, the one before stays.
        if (ready && ready->texture && ready != m->shown) {
            m->shown = ready;
            m->aspect = (float)ready->texture.height / (float)ready->texture.width;
        }
        if (m->now != now) {
            m->now = now;
            for (NSNumber *key in m->loaded.allKeys) {
                if (key.unsignedIntegerValue != now && key.unsignedIntegerValue != next) [m->loaded removeObjectForKey:key];
            }
        }
        pthread_mutex_unlock(&m->lock);
    }
}

void viz_media_info(uint64_t slot, float *out, size_t cap) {
    VizMedia *m = media_at(slot);
    if (cap < 4) return;
    memset(out, 0, 4 * sizeof *out);
    if (!m) return;
    pthread_mutex_lock(&m->lock);
    out[0] = m->shown ? m->aspect : 0.0f;
    out[1] = (float)m->quarter;
    out[2] = (float)m->duration;
    out[3] = (float)m->files.count;
    pthread_mutex_unlock(&m->lock);
}

void viz_media_keep(uint64_t slots) {
    for (int i = 0; i < VIZ_MEDIA; i++) {
        if (slots >> (i + VIZ_IMAGES) & 1) continue;
        os_unfair_lock_lock(&media_lock);
        VizMedia *m = media[i];
        media[i] = nil;
        os_unfair_lock_unlock(&media_lock);
        if (!m) continue;
        pthread_mutex_lock(&m->lock);
        m->closed = true;
        pthread_cond_broadcast(&m->changed);
        pthread_mutex_unlock(&m->lock);
        if (m->wanted) stop_live(m);
    }
}

// --- Live input ---------------------------------------------------------------------------

// Call on the render thread. The source draws into one surface over and over, so there is only a
// new texture to make when it changes size.
static void receive(VizMedia *m) {
    pthread_mutex_lock(&m->lock);
    SyphonMetalClient *client = m->client;
    pthread_mutex_unlock(&m->lock);
    if (!client) return;
    id<MTLTexture> frame = [client newFrameImage];
    if (!frame || frame == m->received) return;
    m->received = frame;
    VizPicture *picture = [VizPicture new];
    // The same pixels, read as the sRGB they are.
    picture->texture = [frame newTextureViewWithPixelFormat:MTLPixelFormatBGRA8Unorm_sRGB];
    picture->backing = frame;
    if (!picture->texture) return;
    pthread_mutex_lock(&m->lock);
    if (m->client == client) {
        m->shown = picture;
        m->aspect = (float)frame.height / (float)frame.width;
    }
    pthread_mutex_unlock(&m->lock);
}

@interface VizCamera : NSObject <AVCaptureVideoDataOutputSampleBufferDelegate> {
@public
    __weak VizMedia *media;
    CVMetalTextureCacheRef cache;
}
@end
@implementation VizCamera
- (void)dealloc {
    if (cache) CFRelease(cache);
}
- (void)captureOutput:(AVCaptureOutput *)output didOutputSampleBuffer:(CMSampleBufferRef)sample fromConnection:(AVCaptureConnection *)connection {
    VizMedia *m = media;
    CVImageBufferRef pixels = CMSampleBufferGetImageBuffer(sample);
    if (!m || !pixels || !cache) return;
    size_t width = CVPixelBufferGetWidth(pixels), height = CVPixelBufferGetHeight(pixels);
    CVMetalTextureRef texture = NULL;
    CVMetalTextureCacheCreateTextureFromImage(NULL, cache, pixels, NULL, MTLPixelFormatBGRA8Unorm_sRGB, width, height, 0, &texture);
    if (!texture) return;
    VizPicture *picture = [VizPicture new];
    picture->texture = CVMetalTextureGetTexture(texture);
    picture->backing = CFBridgingRelease(texture);
    pthread_mutex_lock(&m->lock);
    if (!m->closed && m->camera == self) {
        m->shown = picture;
        m->aspect = (float)height / (float)width;
    }
    pthread_mutex_unlock(&m->lock);
}
@end

static dispatch_queue_t camera_queue(void) {
    static dispatch_queue_t queue;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ queue = dispatch_queue_create("livebeat camera", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INITIATED, 0)); });
    return queue;
}

static NSArray<AVCaptureDevice *> *cameras(void) {
    static AVCaptureDeviceDiscoverySession *found; // keeps itself up to date
    if (!found) {
        NSArray *types = @[ AVCaptureDeviceTypeBuiltInWideAngleCamera, AVCaptureDeviceTypeExternal, AVCaptureDeviceTypeContinuityCamera ];
        found = [AVCaptureDeviceDiscoverySession discoverySessionWithDeviceTypes:types mediaType:AVMediaTypeVideo position:AVCaptureDevicePositionUnspecified];
    }
    return found.devices;
}

// macOS ends a program that asks for the camera without saying why. The reason is in the app that
// started this one, such as a terminal, so look there before asking.
static bool may_ask(void) {
    pid_t (*responsible)(pid_t) = (pid_t(*)(pid_t))dlsym(RTLD_DEFAULT, "responsibility_get_pid_responsible_for_pid");
    pid_t parent = responsible ? responsible(getpid()) : getpid();
    char path[PROC_PIDPATHINFO_MAXSIZE];
    if (proc_pidpath(parent, path, sizeof path) <= 0) return false;
    // It may be a helper inside the app.
    for (NSString *at = @(path); at.length > 1; at = at.stringByDeletingLastPathComponent) {
        if (![at.pathExtension isEqualToString:@"app"]) continue;
        NSBundle *app = [NSBundle bundleWithPath:at];
        if ([app.bundleIdentifier isEqualToString:@"com.apple.Terminal"]) return true; // asks on behalf of all it runs
        if ([app objectForInfoDictionaryKey:@"NSCameraUsageDescription"]) return true;
    }
    return false;
}

static NSString *start_camera(VizMedia *m, AVCaptureDevice *device) {
    NSError *error = nil;
    AVCaptureDeviceInput *input = [AVCaptureDeviceInput deviceInputWithDevice:device error:&error];
    AVCaptureSession *session = [AVCaptureSession new];
    if (!input || ![session canAddInput:input]) return [NSString stringWithFormat:@"%@ does not start: %@", m->wanted, error.localizedDescription ?: @"it takes no part in a session"];
    AVCaptureVideoDataOutput *output = [AVCaptureVideoDataOutput new];
    output.videoSettings = @{(id)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_32BGRA), (id)kCVPixelBufferMetalCompatibilityKey : @YES};
    output.alwaysDiscardsLateVideoFrames = YES;
    VizCamera *camera = [VizCamera new];
    camera->media = m;
    CVMetalTextureCacheCreate(NULL, NULL, viz_device(), NULL, &camera->cache);
    [output setSampleBufferDelegate:camera queue:camera_queue()];
    [session beginConfiguration];
    [session addInput:input];
    if ([session canAddOutput:output]) [session addOutput:output];
    if ([session canSetSessionPreset:AVCaptureSessionPresetHigh]) session.sessionPreset = AVCaptureSessionPresetHigh;
    [session commitConfiguration];
    pthread_mutex_lock(&m->lock);
    m->camera = camera;
    pthread_mutex_unlock(&m->lock);
    m->session = session;
    m->since = CACurrentMediaTime();
    dispatch_async(camera_queue(), ^{ [session startRunning]; });
    return nil;
}

// On NDI's thread.
static void got_ndi(void *context, const NdiPicture *p) {
    VizMedia *m = (__bridge VizMedia *)context;
    @autoreleasepool {
        id<MTLTexture> texture = nil;
        @synchronized(m->spare) {
            texture = m->spare.lastObject;
            if (texture) [m->spare removeLastObject];
        }
        if (texture.width != p->width || texture.height != p->height) {
            const size_t step = [viz_device() minimumLinearTextureAlignmentForPixelFormat:MTLPixelFormatBGRA8Unorm_sRGB], stride = ((size_t)p->width * 4 + step - 1) / step * step;
            MTLTextureDescriptor *descriptor = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm_sRGB width:p->width height:p->height mipmapped:NO];
            descriptor.storageMode = MTLStorageModeShared;
            texture = [[viz_device() newBufferWithLength:stride * p->height options:MTLResourceStorageModeShared] newTextureWithDescriptor:descriptor offset:0 bytesPerRow:stride];
        }
        if (!texture) return;
        ndi_copy(p, texture.buffer.contents, texture.bufferBytesPerRow);
        VizLoan *loan = [VizLoan new];
        loan->pool = m->spare;
        loan->texture = texture;
        VizPicture *picture = [VizPicture new];
        picture->texture = texture;
        picture->backing = loan;
        pthread_mutex_lock(&m->lock);
        m->shown = picture;
        m->aspect = p->aspect;
        pthread_mutex_unlock(&m->lock);
    }
}

static void stop_live(VizMedia *m) {
    ndi_shut(m->ndi); // first, as it shows pictures until then
    m->ndi = NULL;
    AVCaptureSession *session = m->session;
    SyphonMetalClient *client = m->client;
    m->session = nil;
    pthread_mutex_lock(&m->lock);
    m->camera = nil;
    m->client = nil;
    m->shown = nil;
    pthread_mutex_unlock(&m->lock);
    if (session) dispatch_async(camera_queue(), ^{ [session stopRunning]; });
    [client stop];
}

// Both return what is wrong, or nil.
static NSString *tend_camera(VizMedia *m) {
    AVCaptureDevice *device = nil;
    for (AVCaptureDevice *d in cameras()) if (!device && [d.localizedName isEqualToString:m->wanted]) device = d;
    if (!device) {
        if (m->session) stop_live(m);
        return [NSString stringWithFormat:@"%@ is not connected", m->wanted];
    }
    AVAuthorizationStatus allowed = [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeVideo];
    if (allowed == AVAuthorizationStatusNotDetermined) {
        static bool asked;
        if (!may_ask()) return @"the app Livebeat was started from cannot ask for the camera; start it from Terminal";
        if (!asked) [AVCaptureDevice requestAccessForMediaType:AVMediaTypeVideo completionHandler:^(BOOL granted) {}];
        asked = true;
        return @"macOS is asking whether the camera may be used";
    }
    if (allowed != AVAuthorizationStatusAuthorized) return @"macOS does not allow the camera; change that in System Settings under Privacy & Security, Camera, for Livebeat or the app you start it from, and start it again";
    if (!m->session) return start_camera(m, device);
    pthread_mutex_lock(&m->lock);
    bool silent = !m->shown;
    pthread_mutex_unlock(&m->lock);
    return silent && CACurrentMediaTime() - m->since > 4.0 ? [NSString stringWithFormat:@"%@ gives no picture; another app may hold it", m->wanted] : nil;
}

static NSString *source_name(NSDictionary *server) {
    NSString *app = server[SyphonServerDescriptionAppNameKey] ?: @"", *name = server[SyphonServerDescriptionNameKey] ?: @"";
    return name.length == 0 ? app : app.length == 0 ? name : [NSString stringWithFormat:@"%@: %@", app, name];
}

// Everything there is to receive but this app's own output, which would only show itself.
static NSArray<NSDictionary *> *sources(void) {
    NSMutableArray *all = [NSMutableArray array];
    for (NSDictionary *server in SyphonServerDirectory.sharedDirectory.servers) {
        if (![server[SyphonServerDescriptionUUIDKey] isEqual:viz_server_uuid()]) [all addObject:server];
    }
    return all;
}

static NSString *tend_syphon(VizMedia *m) {
    if (m->client && !m->client.isValid) stop_live(m);
    if (m->client) return nil;
    for (NSDictionary *server in sources()) {
        if (![source_name(server) isEqualToString:m->wanted]) continue;
        SyphonMetalClient *client = [[SyphonMetalClient alloc] initWithServerDescription:server device:viz_device() options:nil newFrameHandler:nil];
        if (!client.isValid) break;
        pthread_mutex_lock(&m->lock);
        m->client = client;
        pthread_mutex_unlock(&m->lock);
        return nil;
    }
    return [NSString stringWithFormat:@"%@ is not sending Syphon now", m->wanted];
}

static NSString *tend_ndi(VizMedia *m) {
    if (!m->ndi) {
        const char *missing = ndi_missing();
        if (missing) return @(missing);
        m->spare = [NSMutableArray array];
        m->ndi = ndi_open(m->wanted.UTF8String, got_ndi, (__bridge void *)m);
        return m->ndi ? nil : @"NDI does not start";
    }
    if (ndi_is_there(m->ndi)) return nil;
    pthread_mutex_lock(&m->lock);
    m->shown = nil;
    pthread_mutex_unlock(&m->lock);
    return [NSString stringWithFormat:@"%@ is not sending NDI now", m->wanted];
}

// Says what is wrong, or nil.
static NSString *tend(VizMedia *m) { return m->kind == VIZ_LIVE_CAMERA ? tend_camera(m) : m->kind == VIZ_LIVE_NDI ? tend_ndi(m) : tend_syphon(m); }

// A made-up face in front of a wall, for previews: they never touch the real thing.
static VizPicture *stand_in(void) {
    enum { W = 640, H = 360 };
    NSMutableData *pixels = [NSMutableData dataWithLength:W * H * 4];
    uint8_t *to = pixels.mutableBytes;
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++, to += 4) {
            float dx = (x - W / 2) / 62.0f, head = dx * dx + (y - 140) / 82.0f * ((y - 140) / 82.0f);
            float sx = (x - W / 2) / 170.0f, body = sx * sx + (y - H) / 130.0f * ((y - H) / 130.0f);
            float shade = 0.75f + 0.25f * (float)(W - x) / W;
            float r = 40, g = 44, b = 60;
            if (body < 1.0f) r = 70, g = 60, b = 130;
            if (head < 1.0f) r = 225, g = 170, b = 140;
            to[0] = (uint8_t)(b * shade), to[1] = (uint8_t)(g * shade), to[2] = (uint8_t)(r * shade), to[3] = 255;
        }
    }
    VizPicture *picture = [VizPicture new];
    picture->texture = viz_make_texture(MTLPixelFormatBGRA8Unorm_sRGB, W, H, MTLStorageModeShared, false);
    [picture->texture replaceRegion:MTLRegionMake2D(0, 0, W, H) mipmapLevel:0 withBytes:pixels.bytes bytesPerRow:W * 4];
    return picture;
}

uint64_t viz_live_open(uint32_t kind, const uint8_t *name, size_t name_len) {
    @autoreleasepool {
        NSString *wanted = viz_string(name, name_len);
        if (wanted.length == 0) {
            viz_fail(kind == VIZ_LIVE_CAMERA ? "no camera chosen" : "no source chosen");
            return UINT64_MAX;
        }
        // One for all the nodes that show it, whichever scene they are in.
        bool known;
        uint64_t slot = place_for(UINT64_MAX - kind, wanted, &known);
        if (known || slot == UINT64_MAX) return slot;
        VizMedia *m = [VizMedia new];
        m->owner = UINT64_MAX - kind;
        m->path = m->wanted = wanted;
        m->kind = kind;
        if (viz_is_preview()) {
            m->shown = stand_in();
            m->aspect = 360.0f / 640.0f;
        } else tend(m);
        return give(slot, m);
    }
}

uint64_t viz_live_tend(uint64_t slot, uint8_t *out, size_t cap) {
    @autoreleasepool {
        VizMedia *m = media_at(slot);
        if (!m || !m->wanted || viz_is_preview()) return 0;
        const char *why = tend(m).UTF8String;
        size_t len = why ? strlen(why) : 0;
        memcpy(out, why ?: "", len < cap ? len : cap);
        return len;
    }
}

uint64_t viz_live_names(uint32_t kind, uint8_t *out, size_t cap) {
    @autoreleasepool {
        if (kind == VIZ_LIVE_NDI) {
            char all[8192];
            ndi_names(all, MIN(sizeof all, cap));
            memcpy(out, all, strlen(all));
            return strlen(all);
        }
        NSMutableArray<NSString *> *names = [NSMutableArray array];
        if (kind == VIZ_LIVE_CAMERA) for (AVCaptureDevice *d in cameras()) [names addObject:d.localizedName];
        else for (NSDictionary *server in sources()) [names addObject:source_name(server)];
        NSData *text = [[names componentsJoinedByString:@"\n"] dataUsingEncoding:NSUTF8StringEncoding];
        memcpy(out, text.bytes, MIN(text.length, cap));
        return text.length;
    }
}

id<MTLTexture> viz_media_texture(int index, NSMutableArray *held) {
    VizMedia *m = media_at((uint64_t)index + VIZ_IMAGES);
    if (!m) return nil;
    if (m->wanted && m->kind == VIZ_LIVE_APP) receive(m);
    pthread_mutex_lock(&m->lock);
    VizPicture *shown = m->shown;
    pthread_mutex_unlock(&m->lock);
    if (shown) [held addObject:shown];
    return shown ? shown->texture : nil;
}
