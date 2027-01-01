// SPDX-License-Identifier: GPL-3.0-or-later
// The Mac side: the application, its window, keyboard, mouse, cursor, clipboard. Everything of AppKit runs on the main thread.
#import <AppKit/AppKit.h>
#import <CoreText/CoreText.h>
#import <QuartzCore/CAMetalLayer.h>
#include "win.h"

int scan_of(int vk);
static NSWindow *win; static NSView *view; static CAMetalLayer *layer;
static int gw = 1024, gh = 768; static bool full = true, shown_, hidden_cursor; static NSCursor *cursor; static volatile bool seen; static id busy;
bool mac_seen(void) { return seen; }
// A PNG, BMP or the like in memory as 32-bit BGRA. With o NULL: only its size.
bool mac_image(const unsigned char *d, unsigned n, unsigned *w, unsigned *h, unsigned char *o, unsigned stride, unsigned size) {
    @autoreleasepool {
        NSBitmapImageRep *r = d && n ? [NSBitmapImageRep imageRepWithData:[NSData dataWithBytes:d length:n]] : nil; CGImageRef i = r.CGImage; if (!i) return false;
        *w = (unsigned)CGImageGetWidth(i); *h = (unsigned)CGImageGetHeight(i); if (!o) return true;
        if (stride < *w * 4ull || (unsigned long long)stride * *h > size) return false;
        CGColorSpaceRef s = CGImageGetColorSpace(i), own = s && CGColorSpaceGetModel(s) == kCGColorSpaceModelRGB ? CGColorSpaceRetain(s) : CGColorSpaceCreateDeviceRGB();     // its numbers as they are
        memset(o, 0, (size_t)stride * *h); CGContextRef x = CGBitmapContextCreate(o, *w, *h, 8, stride, own, kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little); CGColorSpaceRelease(own); if (!x) return false;
        CGContextDrawImage(x, CGRectMake(0, 0, *w, *h), i); CGContextRelease(x); return true;
    }
}
static void on_main(void (^b)(void)) { if (NSThread.isMainThread) b(); else dispatch_async(dispatch_get_main_queue(), b); }
static double notch;               // full screen: the picture starts below the camera
void mac_screen(int *w, int *h) {                            // CIV_SCREEN=WxH, else the display in points, without the camera's strip
    static int sw, sh;
    if (!sw) { const char *e = env("CIV_SCREEN"); if (!e || sscanf(e, "%dx%d", &sw, &sh) != 2) {
        NSScreen *s = NSScreen.mainScreen; sw = s.frame.size.width; sh = s.frame.size.height - (env("CIV_WINDOW") ? 28 + s.frame.size.height - s.visibleFrame.size.height : s.safeAreaInsets.top); sw &= ~1; sh &= ~1; if (sw < 1024) sw = 1024; if (sh < 768) sh = 768; } }
    *w = sw; *h = sh;
}
static NSRect picture(void) {                                // where the game's picture lies in the view
    NSSize s = view.bounds.size; double t = full ? notch : 0; s.height -= t; double k = fmin(s.width / gw, s.height / gh), w = gw * k, h = gh * k;
    return NSMakeRect((s.width - w) / 2, t + (s.height - h) / 2, w, h);
}
void mac_picture(double *x, double *y, double *w, double *h) { NSSize s = layer.bounds.size; double t = full ? notch : 0, a = s.height - t, k = fmin(s.width / gw, a / gh); *w = gw * k / s.width; *h = gh * k / s.height; *x = (1 - *w) / 2; *y = (t + (a - gh * k) / 2) / s.height; }
static const u8 vkmap[128] = {[0] = 'A', 'S', 'D', 'F', 'H', 'G', 'Z', 'X', 'C', 'V', 0xc0, 'B', 'Q', 'W', 'E', 'R', 'Y', 'T', '1', '2', '3', '4', '6', '5', 0xbb, '9', '7', 0xbd, '8', '0', 0xdd, 'O', 'U', 0xdb, 'I', 'P', 13, 'L', 'J', 0xde, 'K', 0xba, 0xdc, 0xbc, 0xbf, 'N', 'M', 0xbe, 9, 32, 0xc0, 8,
    [53] = 27, [65] = 0x6e, [67] = 0x6a, [69] = 0x6b, [71] = 0x90, [75] = 0x6f, [76] = 13, [78] = 0x6d, [81] = 0xbb, [82] = 0x60, 0x61, 0x62, 0x63, 0x64, 0x65, 0x66, 0x67, [91] = 0x68, 0x69, [96] = 0x74, 0x75, 0x76, 0x72, 0x77, 0x78, [103] = 0x7a, [105] = 0x2c, [107] = 0x91, [109] = 0x79, [111] = 0x7b, [113] = 0x13, [114] = 0x2d, 0x24, 0x21, 0x2e, 0x73, 0x23, 0x71, 0x22, 0x70, 0x25, 0x27, 0x28, 0x26};
static bool down_[256];
static void key(int vk, bool on, bool ext, unichar ch) {
    static bool alt; if (vk == 0x12) alt = on;
    int sc = scan_of(vk); bool was = down_[vk]; down_[vk] = on;
    u32 lp = 1 | sc << 16 | (ext ? 1 << 24 : 0) | (alt ? 1 << 29 : 0) | (was ? 1 << 30 : 0) | (on ? 0 : 1u << 31);
    if (on) msg_input(0x102, ch, sc, 0, 0);
    msg_input(alt ? on ? 0x104 : 0x105 : on ? 0x100 : 0x101, vk, lp, 0, 0);
}
static NSEventModifierFlags mods;
static void modifiers(NSEventModifierFlags f) {
    bool c0 = mods & (NSEventModifierFlagControl | NSEventModifierFlagCommand), c1 = f & (NSEventModifierFlagControl | NSEventModifierFlagCommand);
    if (c0 != c1) key(0x11, c1, false, 0);
    if ((mods ^ f) & NSEventModifierFlagShift) key(0x10, f & NSEventModifierFlagShift, false, 0);
    if ((mods ^ f) & NSEventModifierFlagOption) key(0x12, f & NSEventModifierFlagOption, false, 0);
    if ((mods ^ f) & NSEventModifierFlagCapsLock) { key(0x14, true, false, 0); key(0x14, false, false, 0); }
    mods = f;
}
static void release_all(void) { modifiers(0); for (int k = 0; k < 256; k++) if (down_[k]) key(k, false, false, 0); }

@interface GameView : NSView <CALayerDelegate> @end
@implementation GameView
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent *)e { return YES; }
- (CALayer *)makeBackingLayer { return layer; }
- (BOOL)isFlipped { return YES; }
- (void)fit { NSSize s = [self convertSizeToBacking:self.bounds.size]; layer.contentsScale = self.window.backingScaleFactor; if (s.width > 0) layer.drawableSize = s; }
- (void)setFrameSize:(NSSize)s { [super setFrameSize:s]; [self fit]; }
- (void)viewDidChangeBackingProperties { [self fit]; }
- (void)resetCursorRects { [self addCursorRect:self.bounds cursor:cursor ?: NSCursor.arrowCursor]; }
- (void)updateTrackingAreas { for (NSTrackingArea *t in self.trackingAreas) [self removeTrackingArea:t]; [self addTrackingArea:[[NSTrackingArea alloc] initWithRect:self.bounds options:NSTrackingMouseMoved | NSTrackingActiveInKeyWindow | NSTrackingInVisibleRect | NSTrackingCursorUpdate owner:self userInfo:nil]]; [super updateTrackingAreas]; }
- (void)cursorUpdate:(NSEvent *)e { [(cursor ?: NSCursor.arrowCursor) set]; }
- (void)send:(u32)m event:(NSEvent *)e wheel:(int)w {
    modifiers(e.modifierFlags & NSEventModifierFlagDeviceIndependentFlagsMask);
    NSPoint p = [self convertPoint:e.locationInWindow fromView:nil]; NSRect r = picture();
    int x = floor((p.x - r.origin.x) * gw / r.size.width), y = floor((p.y - r.origin.y) * gh / r.size.height);
    x = x < 0 ? 0 : x >= gw ? gw - 1 : x; y = y < 0 ? 0 : y >= gh ? gh - 1 : y;
    NSUInteger b = NSEvent.pressedMouseButtons; u32 k = (b & 1 ? 1 : 0) | (b & 2 ? 2 : 0) | (b & 4 ? 16 : 0) | (mods & NSEventModifierFlagShift ? 4 : 0) | (mods & (NSEventModifierFlagControl | NSEventModifierFlagCommand) ? 8 : 0);
    msg_input(m, k | w << 16, y << 16 | x, x, y);
}
- (void)mouseMoved:(NSEvent *)e { [self send:0x200 event:e wheel:0]; }
- (void)mouseDragged:(NSEvent *)e { [self send:0x200 event:e wheel:0]; }
- (void)rightMouseDragged:(NSEvent *)e { [self send:0x200 event:e wheel:0]; }
- (void)otherMouseDragged:(NSEvent *)e { [self send:0x200 event:e wheel:0]; }
- (void)mouseDown:(NSEvent *)e { [self send:e.clickCount == 2 ? 0x203 : 0x201 event:e wheel:0]; }
- (void)mouseUp:(NSEvent *)e { [self send:0x202 event:e wheel:0]; }
- (void)rightMouseDown:(NSEvent *)e { [self send:e.clickCount == 2 ? 0x206 : 0x204 event:e wheel:0]; }
- (void)rightMouseUp:(NSEvent *)e { [self send:0x205 event:e wheel:0]; }
- (void)otherMouseDown:(NSEvent *)e { [self send:0x207 event:e wheel:0]; }
- (void)otherMouseUp:(NSEvent *)e { [self send:0x208 event:e wheel:0]; }
- (void)scrollWheel:(NSEvent *)e {
    static double sum; if (e.phase == NSEventPhaseBegan) sum = 0;
    sum += e.hasPreciseScrollingDeltas ? e.scrollingDeltaY / 30 : e.scrollingDeltaY > 0 ? 1 : e.scrollingDeltaY < 0 ? -1 : 0;
    int n = (int)sum; if (n) { sum -= n; [self send:0x20a event:e wheel:120 * n]; }
}
- (void)magnifyWithEvent:(NSEvent *)e {                      // a pinch zooms as the wheel does
    static double sum; if (e.phase == NSEventPhaseBegan) sum = 0;
    sum += e.magnification / 0.08;
    int n = (int)sum; if (n) { sum -= n; [self send:0x20a event:e wheel:120 * n]; }
}
- (void)keyDown:(NSEvent *)e {
    modifiers(e.modifierFlags & NSEventModifierFlagDeviceIndependentFlagsMask);
    int vk = e.keyCode < 128 ? vkmap[e.keyCode] : 0; if (!vk) return; unichar ch = 0;
    if (mods & (NSEventModifierFlagControl | NSEventModifierFlagCommand)) { if (vk >= 'A' && vk <= 'Z') ch = vk - 64; }
    else if (vk == 13 || vk == 27 || vk == 8 || vk == 9) ch = vk;
    else if (e.characters.length && [e.characters characterAtIndex:0] < 0xf700 && vk != 0x2e) ch = [e.characters characterAtIndex:0];
    key(vk, true, vk >= 0x21 && vk <= 0x2e, ch);
}
- (void)keyUp:(NSEvent *)e { int vk = e.keyCode < 128 ? vkmap[e.keyCode] : 0; if (vk && down_[vk]) key(vk, false, vk >= 0x21 && vk <= 0x2e, 0); }
- (void)flagsChanged:(NSEvent *)e { modifiers(e.modifierFlags & NSEventModifierFlagDeviceIndependentFlagsMask); }
- (BOOL)performKeyEquivalent:(NSEvent *)e {
    if (!(e.modifierFlags & NSEventModifierFlagCommand)) return NO;
    NSString *k = e.charactersIgnoringModifiers.lowercaseString;
    if ([k isEqual:@"q"] || [k isEqual:@"h"] || [k isEqual:@"m"]) return NO;
    if (e.type == NSEventTypeKeyDown) [self keyDown:e]; return YES;
}
@end
@interface GameWindow : NSWindow @end
@implementation GameWindow
- (BOOL)canBecomeKeyWindow { return YES; }
- (BOOL)canBecomeMainWindow { return YES; }
@end
// The games crash when their window is closed from outside (WM_CLOSE), on their way out, and ignore WM_QUIT.
// So they end when they next look for messages (user32.c), which is never in the middle of writing a save.
static void ask_quit(void) {
    static bool asking; if (asking) return; asking = true;
    if (win.isVisible && !env("CIV_NOASK")) {
        NSAlert *a = [NSAlert new]; a.messageText = [NSString stringWithFormat:@"Quit %@?", win.title.length ? win.title : @"the game"]; a.informativeText = @"Anything since your last save or autosave will be lost.";
        [a addButtonWithTitle:@"Quit"]; [a addButtonWithTitle:@"Cancel"]; release_all(); NSCursor *o = cursor; cursor = nil; [NSCursor.arrowCursor set];
        NSModalResponse r = [a runModal]; cursor = o; [win invalidateCursorRectsForView:view]; [win makeKeyAndOrderFront:nil]; if (r != NSAlertFirstButtonReturn) { asking = false; return; }
    }
    logf_("[quit] asked from the Mac side"); quit_soon = true;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{ logf_("[quit] the game did not end by itself"); fflush(stderr); _exit(0); });
}
@interface Delegate : NSObject <NSApplicationDelegate, NSWindowDelegate> @end
@implementation Delegate
- (void)applicationDidBecomeActive:(NSNotification *)n { user_active(true); if (full && win) win.level = NSNormalWindowLevel; }
- (void)applicationDidResignActive:(NSNotification *)n { release_all(); user_active(false); }
- (void)windowDidChangeOcclusionState:(NSNotification *)n { seen = win.occlusionState & NSWindowOcclusionStateVisible; }
- (BOOL)windowShouldClose:(NSWindow *)w { ask_quit(); return NO; }
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)a { if (main_window()) { ask_quit(); return NSTerminateCancel; } return NSTerminateNow; }
@end
static Delegate *delegate;

static void place(void) {
    if (!win) return;
    if (full) { notch = NSScreen.mainScreen.safeAreaInsets.top; win.styleMask = NSWindowStyleMaskBorderless; [win setFrame:NSScreen.mainScreen.frame display:YES]; NSApp.presentationOptions = NSApplicationPresentationHideDock | NSApplicationPresentationHideMenuBar; }
    else {
        NSApp.presentationOptions = 0; win.styleMask = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable;
        NSRect v = NSScreen.mainScreen.visibleFrame; double k = fmin(1, fmin(v.size.width / gw, (v.size.height - 28) / gh)); [win setContentSize:NSMakeSize(floor(gw * k), floor(gh * k))]; win.contentAspectRatio = NSMakeSize(gw, gh); [win center];
    }
}
void mac_mode(int w, int h) { on_main(^{ if (w == gw && h == gh) return; gw = w; gh = h; place(); }); }
bool mac_window(int w, int h, const char *title, bool f) {
    NSString *t = @(title ?: "");
    on_main(^{ gw = w > 0 ? w : gw; gh = h > 0 ? h : gh; win.title = t; place(); });
    return true;
}
void mac_title(const char *t) { NSString *s = @(t); on_main(^{ win.title = s; }); }
bool mac_testing;                                          // a test's own event may pass
void mac_pinch(double m) {                                  // for tests: a pinch in ten steps, as macOS reports one
    for (int k = 0; k <= 11; k++, usleep(16000)) dispatch_sync(dispatch_get_main_queue(), ^{
        CGEventRef c = CGEventCreate(NULL); CGEventSetType(c, 29); CGEventSetLocation(c, CGPointMake(864, 500)); CGEventSetIntegerValueField(c, 110, 8); CGEventSetIntegerValueField(c, 132, k == 0 ? 1 : k == 11 ? 4 : 2); CGEventSetDoubleValueField(c, 113, k && k < 11 ? m / 10 : 0);
        NSEvent *e = [NSEvent eventWithCGEvent:c]; CFRelease(c); mac_testing = true; if (e.type == NSEventTypeMagnify) [view magnifyWithEvent:e]; else logf_("[pinch] not a pinch: %lu", (unsigned long)e.type); mac_testing = false;
    });
}
// Until the game's own window shows (a large mod loads for minutes): what is loading, and the text of the game's splash, which itself isn't drawn.
static NSPanel *loading; static NSTextField *loading_text; static bool loading_over;
static NSTextField *line(NSString *s, NSFont *f, NSColor *c, double y, double h) {
    NSTextField *t = [NSTextField labelWithString:s]; t.font = f; t.textColor = c; t.alignment = NSTextAlignmentCenter; t.lineBreakMode = NSLineBreakByTruncatingMiddle; t.frame = NSMakeRect(24, y, 412, h); [loading.contentView addSubview:t]; return t;
}
static void loading_end(void) { loading_over = true; [loading orderOut:nil]; loading = nil; loading_text = nil; }
static void loading_begin(void) {
    if (loading_over || shown_ || (env("CIV_DRIVE") && !env("CIV_SHOW"))) return;
    NSString *mod = nil; for (NSString *a in NSProcessInfo.processInfo.arguments) if ([a.lowercaseString hasPrefix:@"mod="]) mod = [[a substringFromIndex:4] stringByTrimmingCharactersInSet:[NSCharacterSet characterSetWithCharactersInString:@"\\/\" "]];
    NSColor *gold = [NSColor colorWithSRGBRed:0.90 green:0.72 blue:0.36 alpha:1], *pale = [NSColor colorWithSRGBRed:1 green:0.93 blue:0.74 alpha:1];
    loading = [[NSPanel alloc] initWithContentRect:NSMakeRect(0, 0, 460, 262) styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskFullSizeContentView backing:NSBackingStoreBuffered defer:NO];
    loading.releasedWhenClosed = NO; loading.hidesOnDeactivate = NO; loading.titlebarAppearsTransparent = YES; loading.titleVisibility = NSWindowTitleHidden; loading.movableByWindowBackground = YES;
    loading.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua]; loading.backgroundColor = [NSColor colorWithSRGBRed:0.05 green:0.065 blue:0.105 alpha:1];
    NSString *name = NSBundle.mainBundle.infoDictionary[@"CFBundleName"] ?: @"Civilization IV"; loading.title = [@"Loading " stringByAppendingString:mod ?: name];
    NSImageView *i = [NSImageView imageViewWithImage:NSApp.applicationIconImage]; i.frame = NSMakeRect(190, 160, 80, 80); [loading.contentView addSubview:i];
    line(mod ?: name, [NSFont fontWithName:@"Palatino-Bold" size:22] ?: [NSFont boldSystemFontOfSize:21], pale, 120, 30);
    NSProgressIndicator *p = [[NSProgressIndicator alloc] initWithFrame:NSMakeRect(90, 94, 280, 16)]; p.style = NSProgressIndicatorStyleBar; p.indeterminate = YES; [loading.contentView addSubview:p]; [p startAnimation:nil];
    loading_text = line(@"Loading…", [NSFont systemFontOfSize:13], gold, 64, 18);
    line(mod ? @"A large mod can take a few minutes. It is still working." : @"", [NSFont systemFontOfSize:12], [NSColor colorWithWhite:1 alpha:0.7], 30, 18);
    [loading center]; [loading makeKeyAndOrderFront:nil]; [NSApp activateIgnoringOtherApps:YES];
}
void mac_loading(const char *t) { NSString *s = @(t); if (s.length) on_main(^{ loading_text.stringValue = s; }); }
void mac_show(bool on) { if (env("CIV_DRIVE") && !env("CIV_SHOW")) return; on_main(^{ if (on == shown_) return; shown_ = on; if (on) { loading_end(); [win makeKeyAndOrderFront:nil]; [win makeFirstResponder:view]; [NSApp activateIgnoringOtherApps:YES]; } else [win orderOut:nil]; }); }
void *mac_layer(void) { return (__bridge void *)layer; }
void mac_cursor(const u8 *px, int w, int h, int hx, int hy) {
    NSCursor *c = nil;
    if (px && w) {
        NSBitmapImageRep *r = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:w pixelsHigh:h bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace bitmapFormat:NSBitmapFormatAlphaNonpremultiplied bytesPerRow:4 * w bitsPerPixel:32];
        memcpy(r.bitmapData, px, 4 * w * h); NSImage *i = [[NSImage alloc] initWithSize:NSMakeSize(w, h)]; [i addRepresentation:r]; c = [[NSCursor alloc] initWithImage:i hotSpot:NSMakePoint(hx, hy)];
    } else if (!px) { static NSCursor *none; if (!none) none = [[NSCursor alloc] initWithImage:[[NSImage alloc] initWithSize:NSMakeSize(1, 1)] hotSpot:NSZeroPoint]; c = none; }
    else c = NSCursor.arrowCursor;
    on_main(^{ cursor = c; [win invalidateCursorRectsForView:view]; if (NSApp.active && win.isVisible && NSPointInRect(NSEvent.mouseLocation, win.frame)) [c set]; });
}
void mac_warp(int x, int y) {
    on_main(^{ if (!NSApp.active) return; NSRect r = picture(); NSPoint p = [view convertPoint:NSMakePoint(r.origin.x + (x + 0.5) * r.size.width / gw, r.origin.y + (y + 0.5) * r.size.height / gh) toView:nil]; p = [win convertPointToScreen:p]; CGWarpMouseCursorPosition(CGPointMake(p.x, NSMaxY(NSScreen.screens[0].frame) - p.y)); CGAssociateMouseAndMouseCursorPosition(true); });
}
void mac_clip_set(const char *t) { NSString *s = @(t); on_main(^{ [NSPasteboard.generalPasteboard clearContents]; [NSPasteboard.generalPasteboard setString:s ?: @"" forType:NSPasteboardTypeString]; }); }
char *mac_clip_get(void) { NSString *s = [NSPasteboard.generalPasteboard stringForType:NSPasteboardTypeString]; return s ? strdup(s.UTF8String) : NULL; }
void mac_open_url(const char *u) { NSURL *l = [NSURL URLWithString:@(u)]; on_main(^{ if (l) [NSWorkspace.sharedWorkspace openURL:l]; }); }
int mac_message(const char *title, const char *text, u32 type) {
    __block int r = 1; NSString *t = @(title), *x = @(text);
    void (^b)(void) = ^{
        NSAlert *a = [NSAlert new]; a.messageText = t; a.informativeText = x; static const int id_[6][3] = {{1}, {1, 2}, {3, 4, 5}, {6, 7, 2}, {6, 7}, {4, 2}}; static NSString *n[] = {@"", @"OK", @"Cancel", @"Abort", @"Retry", @"Ignore", @"Yes", @"No"};
        u32 k = type & 15; if (k > 5) k = 0; for (int j = 0; j < 3 && id_[k][j]; j++) [a addButtonWithTitle:n[id_[k][j]]];
        NSCursor *o = cursor; cursor = nil; [NSCursor.arrowCursor set]; if (win.isVisible) win.level = NSNormalWindowLevel; NSModalResponse m = [a runModal]; r = id_[k][m - NSAlertFirstButtonReturn]; cursor = o;
    };
    if (NSThread.isMainThread) b(); else dispatch_sync(dispatch_get_main_queue(), b);
    return r;
}
void restart_now(void);
void mac_quit(int code) { fflush(stderr); restart_now(); _exit(code); }
static CTFontRef own_font(NSString *face, float px, int weight, bool italic) {      // Sylfaen comes with the games, and their screens are laid out for it
    if ([face caseInsensitiveCompare:@"Sylfaen"]) return NULL;
    char w[300], h[1200]; snprintf(w, sizeof w, "%s\\Resource\\Civ4\\sylfaen%s%s.ttf", win_dir, weight >= 600 ? "b" : "", italic ? "i" : ""); host_path(w, h, sizeof h);
    NSArray *d = CFBridgingRelease(CTFontManagerCreateFontDescriptorsFromURL((__bridge CFURLRef)[NSURL fileURLWithPath:@(h)]));
    return d.count ? CTFontCreateWithFontDescriptor((__bridge CTFontDescriptorRef)d[0], px, NULL) : NULL;
}
void *mac_font(const char *face, float px, int weight, bool italic) {
    CTFontRef own = own_font(@(face), px, weight, italic); if (own) return (void *)own;
    static NSDictionary *sub; if (!sub) sub = @{@"Sylfaen": @"Palatino", @"MS Sans Serif": @"Tahoma", @"MS Shell Dlg": @"Tahoma", @"System": @"Tahoma", @"Lucida Console": @"Menlo"};
    NSString *n = @(face); if (sub[n]) n = sub[n]; if (!n.length) n = @"Arial";
    NSDictionary *t = @{(id)kCTFontWeightTrait: @(weight >= 600 ? 0.4 : 0.0), (id)kCTFontSlantTrait: @(italic ? 0.07 : 0)};
    CTFontDescriptorRef d = CTFontDescriptorCreateWithAttributes((__bridge CFDictionaryRef)@{(id)kCTFontFamilyNameAttribute: n, (id)kCTFontTraitsAttribute: t});
    CTFontRef f = CTFontCreateWithFontDescriptor(d, px, NULL); CFRelease(d);
    CTFontSymbolicTraits w = (weight >= 600 ? kCTFontBoldTrait : 0) | (italic ? kCTFontItalicTrait : 0); CTFontRef g = CTFontCreateCopyWithSymbolicTraits(f, px, NULL, w, kCTFontBoldTrait | kCTFontItalicTrait); if (g) { CFRelease(f); f = g; }
    return (void *)f;
}

static void *game_thread(void *x) { guest_run_main(); return NULL; }
int mac_main(void) {
    @autoreleasepool {
        [NSApplication sharedApplication]; NSApp.activationPolicy = NSApplicationActivationPolicyRegular; delegate = [Delegate new]; NSApp.delegate = delegate;
        full = !env("CIV_WINDOW");
        NSMenu *m = [NSMenu new], *a = [NSMenu new]; NSMenuItem *i = [NSMenuItem new]; [m addItem:i]; i.submenu = a;
        [a addItemWithTitle:@"Hide" action:@selector(hide:) keyEquivalent:@"h"]; [a addItem:NSMenuItem.separatorItem]; [a addItemWithTitle:@"Quit" action:@selector(terminate:) keyEquivalent:@"q"]; NSApp.mainMenu = m;
        layer = [CAMetalLayer layer]; layer.opaque = YES; layer.backgroundColor = CGColorGetConstantColor(kCGColorBlack);
        win = [[GameWindow alloc] initWithContentRect:NSMakeRect(0, 0, 1024, 768) styleMask:full ? NSWindowStyleMaskBorderless : NSWindowStyleMaskTitled backing:NSBackingStoreBuffered defer:NO];
        win.releasedWhenClosed = NO; win.delegate = delegate; win.backgroundColor = NSColor.blackColor; win.acceptsMouseMovedEvents = YES; win.collectionBehavior = NSWindowCollectionBehaviorFullScreenNone | NSWindowCollectionBehaviorMoveToActiveSpace;
        view = [[GameView alloc] initWithFrame:NSMakeRect(0, 0, 1024, 768)]; view.wantsLayer = YES; win.contentView = view;
        pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setstacksize(&at, 64 << 20); pthread_attr_set_qos_class_np(&at, QOS_CLASS_USER_INTERACTIVE, 0); pthread_t t; pthread_create(&t, &at, game_thread, NULL);
        busy = [NSProcessInfo.processInfo beginActivityWithOptions:NSActivityUserInitiatedAllowingIdleSystemSleep reason:@"The game goes on while its window is hidden"];
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 1500 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{ loading_begin(); });
        [NSApp run];
    }
    return 0;
}
