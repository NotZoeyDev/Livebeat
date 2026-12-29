// Finds fonts by their name, for ../font.c.
#import "../viz.h"

#import <CoreText/CoreText.h>
#import <Foundation/Foundation.h>

bool viz_font_find(const char *family, uint32_t style, VizFontFile *found) {
    @autoreleasepool {
        const CTFontSymbolicTraits traits = (style & 1 ? kCTFontTraitBold : 0) | (style & 2 ? kCTFontTraitItalic : 0);
        NSDictionary *wanted = @{
            (__bridge NSString *)kCTFontFamilyNameAttribute : @(family) ?: @"",
            (__bridge NSString *)kCTFontTraitsAttribute : @{(__bridge NSString *)kCTFontSymbolicTrait : @(traits)},
        };
        CTFontDescriptorRef asked = CTFontDescriptorCreateWithAttributes((__bridge CFDictionaryRef)wanted);
        // The family has to be right, the style only when there is such a one.
        NSSet *must = [NSSet setWithObject:(__bridge NSString *)kCTFontFamilyNameAttribute];
        CTFontDescriptorRef match = CTFontDescriptorCreateMatchingFontDescriptor(asked, (__bridge CFSetRef)must);
        CFRelease(asked);
        if (!match) return false;
        NSURL *file = CFBridgingRelease(CTFontDescriptorCopyAttribute(match, kCTFontURLAttribute));
        NSString *name = CFBridgingRelease(CTFontDescriptorCopyAttribute(match, kCTFontNameAttribute));
        CFRelease(match);
        if (!file.fileSystemRepresentation) return false;
        found->path = strdup(file.fileSystemRepresentation);
        strlcpy(found->post, name.UTF8String ?: "", sizeof found->post);
        return found->path != NULL;
    }
}

uint64_t viz_font_names(uint8_t *out, size_t cap) {
    @autoreleasepool {
        NSArray<NSString *> *all = CFBridgingRelease(CTFontManagerCopyAvailableFontFamilyNames());
        NSMutableArray<NSString *> *shown = [NSMutableArray array];
        for (NSString *name in all) if (![name hasPrefix:@"."]) [shown addObject:name]; // those are the system's own
        NSData *text = [[shown componentsJoinedByString:@"\n"] dataUsingEncoding:NSUTF8StringEncoding];
        if (text.length > cap) return 0;
        memcpy(out, text.bytes, text.length);
        return text.length;
    }
}
