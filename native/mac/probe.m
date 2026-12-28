// A Syphon client that measures what a receiver such as OBS actually gets.
#import "../viz.h"

#import <Cocoa/Cocoa.h>
#import <Metal/Metal.h>
#import <Syphon/SyphonMetalClient.h>
#import <Syphon/SyphonServerDirectory.h>
#import <os/lock.h>

uint64_t viz_probe(const uint8_t *name, size_t name_len, double seconds, const uint8_t *png,
                   size_t png_len, double *out, size_t out_len) {
    @autoreleasepool {
        if (out_len < 5) {
            viz_fail("viz_probe needs five results");
            return 0;
        }
        NSString *wanted = viz_string(name, name_len);
        NSString *path = viz_string(png, png_len);
        NSDictionary *server = nil;
        for (int i = 0; i < 30 && !server; i++) {
            viz_pump(100);
            server = [SyphonServerDirectory.sharedDirectory serversMatchingName:wanted appName:nil].firstObject;
        }
        if (!server) {
            viz_fail("no Syphon server named \"%s\"", wanted.UTF8String);
            return 0;
        }

        __block os_unfair_lock lock = OS_UNFAIR_LOCK_INIT;
        __block uint64_t frames = 0;
        __block CFTimeInterval first = 0, last = 0, longest = 0;
        SyphonMetalClient *client = [[SyphonMetalClient alloc]
            initWithServerDescription:server
                               device:MTLCreateSystemDefaultDevice()
                              options:nil
                      newFrameHandler:^(SyphonMetalClient *source) {
                          CFTimeInterval now = CACurrentMediaTime();
                          os_unfair_lock_lock(&lock);
                          if (frames++ == 0) first = now;
                          else longest = MAX(longest, now - last);
                          last = now;
                          os_unfair_lock_unlock(&lock);
                      }];
        CFTimeInterval end = CACurrentMediaTime() + seconds;
        while (CACurrentMediaTime() < end) viz_pump(50);

        id<MTLTexture> frame = [client newFrameImage];
        os_unfair_lock_lock(&lock);
        out[0] = (double)frames;
        out[1] = frames > 1 ? (double)(frames - 1) / (last - first) : 0.0;
        out[2] = longest * 1000.0;
        os_unfair_lock_unlock(&lock);
        out[3] = (double)frame.width;
        out[4] = (double)frame.height;
        bool wrote = frame && viz_write_picture(frame, path, 0, true);
        [client stop];
        if (!wrote) viz_fail(frame ? "could not write %s" : "the server sent no frame for %s", path.UTF8String);
        return wrote;
    }
}
