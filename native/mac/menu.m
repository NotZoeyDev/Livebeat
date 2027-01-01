// The app's menus. What is picked in them waits for the window's loop, which has the project.
#import "../viz.h"

#import <Cocoa/Cocoa.h>

@interface VizMenus : NSObject <NSMenuItemValidation>
@end

static VizMenus *owner;
static NSMenu *recents, *examples;
static uint64_t picked, off, on; // main thread only, like the menus themselves

@implementation VizMenus
- (void)pick:(NSMenuItem *)item { picked = (uint64_t)item.tag; }
- (BOOL)validateMenuItem:(NSMenuItem *)item {
    if (item.tag >= VIZ_MENU_COUNT) return YES;
    const bool is_on = on >> item.tag & 1;
    if (item.tag == VIZ_MENU_PREVIEW) item.title = is_on ? @"Close Preview" : @"Open Preview";
    else item.state = is_on ? NSControlStateValueOn : NSControlStateValueOff;
    return item.tag != 0 && !(off >> item.tag & 1);
}
@end

static NSMenuItem *put(NSMenu *menu, NSInteger place, NSString *title, NSInteger tag, NSString *key) {
    NSMenuItem *item = [menu insertItemWithTitle:title action:@selector(pick:) keyEquivalent:key atIndex:place];
    item.target = owner;
    item.tag = tag;
    return item;
}

static NSMenuItem *add(NSMenu *menu, NSString *title, NSInteger tag, NSString *key) { return put(menu, menu.numberOfItems, title, tag, key); }

static void add_shifted(NSMenu *menu, NSString *title, NSInteger tag, NSString *key) {
    add(menu, title, tag, key).keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagShift;
}

// One of the menus `ui` made, or a new one with that title in its place in the bar.
static NSMenu *menu_named(NSString *title, NSInteger place) {
    for (NSMenuItem *item in NSApp.mainMenu.itemArray) if ([item.submenu.title isEqualToString:title]) return item.submenu;
    NSMenuItem *top = [NSMenuItem new];
    top.submenu = [[NSMenu alloc] initWithTitle:title];
    [NSApp.mainMenu insertItem:top atIndex:MIN(place, NSApp.mainMenu.numberOfItems)];
    return top.submenu;
}

void viz_menu_state(uint64_t now_off, uint64_t now_on) {
    off = now_off;
    on = now_on;
}

void viz_menu_make(void) {
    @autoreleasepool {
        if (owner || !NSApp.mainMenu) return;
        owner = [VizMenus new];
        // At the top of the app's own, where every Mac app has its settings. `ui` puts no About there.
        NSMenu *app = NSApp.mainMenu.itemArray.firstObject.submenu;
        if (app) {
            put(app, 0, @"Settings…", VIZ_MENU_SETTINGS, @",");
            put(app, 1, @"Shortcuts", VIZ_MENU_HELP, @"");
            [app insertItem:NSMenuItem.separatorItem atIndex:2];
        }
        // Right after the app's own.
        NSMenu *file = menu_named(@"File", 1);
        add(file, @"New Project…", VIZ_MENU_NEW, @"n");
        add(file, @"Open…", VIZ_MENU_OPEN, @"o");
        recents = [[NSMenu alloc] initWithTitle:@"Open Recent"];
        [file addItemWithTitle:@"Open Recent" action:nil keyEquivalent:@""].submenu = recents;
        add(file, @"Save", VIZ_MENU_SAVE, @"s");
        add_shifted(file, @"Save As…", VIZ_MENU_SAVE_AS, @"s");
        // `ui` has Undo, Redo, Cut, Copy, Paste and Select All in this one, and macOS adds its own at the end. These two go
        // in between. Delete goes without its key, which text fields need.
        NSMenu *edit = menu_named(@"Edit", 2);
        const NSInteger all = [edit indexOfItemWithTarget:nil andAction:@selector(selectAll:)], place = all < 0 ? edit.numberOfItems : all;
        put(edit, place, @"Duplicate", VIZ_MENU_DUPLICATE, @"d");
        put(edit, place + 1, @"Delete", VIZ_MENU_DELETE, @"");
        NSMenu *nodes = menu_named(@"Nodes", 3);
        add(nodes, @"Group", VIZ_MENU_GROUP, @"g");
        add_shifted(nodes, @"Ungroup", VIZ_MENU_UNGROUP, @"g");
        add(nodes, @"Frame", VIZ_MENU_FRAME, @"r");
        add(nodes, @"Skip", VIZ_MENU_SKIP, @"b");
        [nodes addItem:NSMenuItem.separatorItem];
        add(nodes, @"Tidy Up", VIZ_MENU_TIDY, @"l");
        add_shifted(nodes, @"Tidy Up Selection", VIZ_MENU_TIDY_SELECTION, @"l");
        add(nodes, @"Minimize Selection", VIZ_MENU_MINIMIZE, @"e");
        add_shifted(nodes, @"Expand Selection", VIZ_MENU_EXPAND, @"e");
        add(nodes, @"Minimize All", VIZ_MENU_MINIMIZE_ALL, @"");
        add(nodes, @"Expand All", VIZ_MENU_EXPAND_ALL, @"");
        [nodes addItem:NSMenuItem.separatorItem];
        add(nodes, @"Reload Nodes", VIZ_MENU_RELOAD, @"");
        NSMenu *scenes = menu_named(@"Scenes", 4);
        add(scenes, @"New Scene", VIZ_MENU_NEW_SCENE, @"t");
        add(scenes, @"Duplicate Scene", VIZ_MENU_COPY_SCENE, @"");
        // Free for this because the window opens as `tabbed`, which moves closing it to Shift-Command-W.
        add(scenes, @"Delete Scene", VIZ_MENU_DELETE_SCENE, @"w");
        add(scenes, @"Move Left", VIZ_MENU_SCENE_LEFT, @"");
        add(scenes, @"Move Right", VIZ_MENU_SCENE_RIGHT, @"");
        [scenes addItem:NSMenuItem.separatorItem];
        add(scenes, @"Cue", VIZ_MENU_CUE, @"");
        add(scenes, @"Go Live", VIZ_MENU_GO_LIVE, @"\r");
        add(scenes, @"Change Automatically", VIZ_MENU_AUTO, @"");
        // This one has full screen from `ui`, which goes with the first two.
        NSMenu *view = menu_named(@"View", 5);
        put(view, 0, @"VJ Mode", VIZ_MENU_VJ, @"j");
        put(view, 1, @"Open Preview", VIZ_MENU_PREVIEW, @"");
        [view addItem:NSMenuItem.separatorItem];
        add(view, @"Left Side Bar", VIZ_MENU_LEFT_BAR, @"");
        add(view, @"Right Side Bar", VIZ_MENU_RIGHT_BAR, @"");
        add_shifted(view, @"Only the Canvas", VIZ_MENU_ONLY_CANVAS, @"f");
        [view addItem:NSMenuItem.separatorItem];
        add(view, @"Zoom In", VIZ_MENU_ZOOM_IN, @"=");
        add(view, @"Zoom Out", VIZ_MENU_ZOOM_OUT, @"-");
        add(view, @"Fit Everything", VIZ_MENU_FIT, @"0");
        examples = menu_named(@"Examples", 6);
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

void viz_menu_examples(const uint8_t *names, size_t len) {
    @autoreleasepool {
        if (!examples) return;
        [examples removeAllItems];
        NSArray<NSString *> *all = len > 0 ? [viz_string(names, len) componentsSeparatedByString:@"\n"] : @[];
        for (NSUInteger i = 0; i < all.count; i++) add(examples, all[i], (NSInteger)(VIZ_MENU_EXAMPLE + i), @"");
    }
}

uint64_t viz_menu_take(void) {
    uint64_t one = picked;
    picked = 0;
    return one;
}
