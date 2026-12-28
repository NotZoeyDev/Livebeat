// The File menu. What is picked in it waits for the window's loop, which has the project.
#import "../viz.h"

#import <Cocoa/Cocoa.h>

@interface VizFileMenu : NSObject <NSMenuItemValidation>
@end

static VizFileMenu *owner;
static NSMenu *recents;
static uint64_t picked; // main thread only, like the menu itself

@implementation VizFileMenu
- (void)pick:(NSMenuItem *)item { picked = (uint64_t)item.tag; }
- (BOOL)validateMenuItem:(NSMenuItem *)item { return item.tag != 0; }
@end

static NSMenuItem *add(NSMenu *menu, NSString *title, NSInteger tag, NSString *key) {
    NSMenuItem *item = [menu addItemWithTitle:title action:@selector(pick:) keyEquivalent:key];
    item.target = owner;
    item.tag = tag;
    return item;
}

void viz_menu_make(void) {
    @autoreleasepool {
        if (owner || !NSApp.mainMenu) return;
        owner = [VizFileMenu new];
        NSMenu *file = [[NSMenu alloc] initWithTitle:@"File"];
        add(file, @"New Project…", VIZ_MENU_NEW, @"n");
        add(file, @"Open…", VIZ_MENU_OPEN, @"o");
        recents = [[NSMenu alloc] initWithTitle:@"Open Recent"];
        [file addItemWithTitle:@"Open Recent" action:nil keyEquivalent:@""].submenu = recents;
        [file addItem:NSMenuItem.separatorItem];
        add(file, @"Save", VIZ_MENU_SAVE, @"s");
        add(file, @"Save As…", VIZ_MENU_SAVE_AS, @"s").keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagShift;
        NSMenuItem *top = [NSMenuItem new];
        top.submenu = file;
        // Right after the app's own.
        [NSApp.mainMenu insertItem:top atIndex:1];
        viz_menu_recent(NULL, 0);
    }
}

void viz_menu_recent(const uint8_t *paths, size_t len) {
    @autoreleasepool {
        if (!recents) return;
        [recents removeAllItems];
        NSArray<NSString *> *all = len > 0 ? [viz_string(paths, len) componentsSeparatedByString:@"\n"] : @[];
        NSCountedSet *names = [NSCountedSet set];
        for (NSString *path in all) [names addObject:path.lastPathComponent.stringByDeletingPathExtension];
        for (NSUInteger i = 0; i < all.count; i++) {
            NSString *whole = [NSURL fileURLWithPath:all[i]].path, *name = all[i].lastPathComponent.stringByDeletingPathExtension;
            // Two of one name are told apart by their folder.
            NSString *title = [names countForObject:name] > 1 ? [NSString stringWithFormat:@"%@ — %@", name, whole.stringByDeletingLastPathComponent.lastPathComponent] : name;
            add(recents, title, (NSInteger)(VIZ_MENU_RECENT + i), @"").toolTip = whole.stringByAbbreviatingWithTildeInPath;
        }
        if (all.count > 0) [recents addItem:NSMenuItem.separatorItem];
        add(recents, @"Clear Menu", all.count > 0 ? VIZ_MENU_CLEAR : 0, @"");
    }
}

uint64_t viz_menu_take(void) {
    uint64_t one = picked;
    picked = 0;
    return one;
}
