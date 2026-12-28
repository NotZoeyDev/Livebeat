// Draws what is behind the icons in the window of the .dmg: dmg_picture OUT.tiff
// The places of the icons are also in scripts/dmg.py.
#import <Cocoa/Cocoa.h>

// Taller than the window, whose title bar is not equally high on every macOS.
enum { WIDTH = 640, HEIGHT = 440, APP_X = 170, FOLDER_X = 470, ICON_Y = 190, LABEL_Y = 270 };

static NSColor *rgb(uint32_t hex) {
    return [NSColor colorWithSRGBRed:(hex >> 16) / 255.0 green:(hex >> 8 & 255) / 255.0 blue:(hex & 255) / 255.0 alpha:1.0];
}

static void write_centred(NSString *text, CGFloat y, NSFont *font, NSColor *color) {
    NSDictionary *look = @{NSFontAttributeName : font, NSForegroundColorAttributeName : color};
    [text drawAtPoint:NSMakePoint((WIDTH - [text sizeWithAttributes:look].width) / 2.0, y) withAttributes:look];
}

static void draw(void) {
    [[[NSGradient alloc] initWithStartingColor:rgb(0x1c0a5c) endingColor:rgb(0x0a0330)] drawInRect:NSMakeRect(0, 0, WIDTH, HEIGHT) angle:90.0];
    write_centred(@"Drag Livebeat into Applications", 36, [NSFont systemFontOfSize:24 weight:NSFontWeightSemibold], rgb(0xe4d9ff));

    // Finder writes the names in black or white, depending on the Mac. Both can be read on this.
    [rgb(0x8b6fe0) setFill];
    for (int i = 0; i < 2; i++) {
        NSRect plate = NSMakeRect((i ? FOLDER_X : APP_X) - 56, LABEL_Y - 12, 112, 24);
        [[NSBezierPath bezierPathWithRoundedRect:plate xRadius:12 yRadius:12] fill];
    }

    NSBezierPath *arrow = [NSBezierPath bezierPath];
    CGFloat middle = (APP_X + FOLDER_X) / 2.0;
    [arrow moveToPoint:NSMakePoint(middle - 36, ICON_Y)];
    [arrow lineToPoint:NSMakePoint(middle + 36, ICON_Y)];
    [arrow moveToPoint:NSMakePoint(middle + 14, ICON_Y - 22)];
    [arrow lineToPoint:NSMakePoint(middle + 36, ICON_Y)];
    [arrow lineToPoint:NSMakePoint(middle + 14, ICON_Y + 22)];
    arrow.lineWidth = 7;
    arrow.lineCapStyle = NSLineCapStyleRound;
    arrow.lineJoinStyle = NSLineJoinStyleRound;
    NSShadow *glow = [NSShadow new];
    glow.shadowColor = rgb(0x4aa8ff);
    glow.shadowBlurRadius = 14;
    [glow set];
    [rgb(0x86e6ff) setStroke];
    [arrow stroke];
}

static NSBitmapImageRep *picture(int scale) {
    NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:WIDTH * scale pixelsHigh:HEIGHT * scale
        bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSCalibratedRGBColorSpace bytesPerRow:0 bitsPerPixel:0];
    rep = [rep bitmapImageRepByRetaggingWithColorSpace:NSColorSpace.sRGBColorSpace];
    CGContextRef context = [NSGraphicsContext graphicsContextWithBitmapImageRep:rep].CGContext;
    CGContextTranslateCTM(context, 0, HEIGHT * scale);
    CGContextScaleCTM(context, scale, -scale);
    NSGraphicsContext.currentContext = [NSGraphicsContext graphicsContextWithCGContext:context flipped:YES];
    draw();
    [NSGraphicsContext.currentContext flushGraphics];
    rep.size = NSMakeSize(WIDTH, HEIGHT); // twice the pixels in the same place, for Retina
    return rep;
}

int main(int count, char **words) {
    @autoreleasepool {
        if (count != 2) return 2;
        NSData *both = [NSBitmapImageRep TIFFRepresentationOfImageRepsInArray:@[ picture(1), picture(2) ] usingCompression:NSTIFFCompressionLZW factor:0];
        return [both writeToFile:@(words[1]) atomically:YES] ? 0 : 1;
    }
}
