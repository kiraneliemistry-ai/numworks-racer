// Mac host for Apex: runs the calculator game unchanged (src/main.c, its main renamed apex_main) on a thread,
// standing in for the eadk calls it makes. Full screen, at the display's own resolution.
// Keys: arrows or WASD drive, Space handbrake, T/5/Return/R restart, Tab/M menu, Esc quits. Tuning is read from TUNING_FILE at launch.
#import <Cocoa/Cocoa.h>
#include <eadk.h>
#include <pthread.h>
#include <stdatomic.h>

typedef struct { const char *name; float v, lo, hi; } Tune;
extern Tune apex_tune[];
extern const int apex_tune_count;
int apex_main(int argc, char *argv[]);

int apex_w = 320, apex_h = 240;  // the 3D view in screen pixels, set from the display at launch
float apex_scale = 1;            // screen pixels per calculator pixel: the HUD and menus are drawn this much bigger
static uint32_t *fb;             // RGBA, apex_w x apex_h
static _Atomic uint64_t key_state;
static float fps_cap = 60;  // from tuning.txt, to feel the game at the calculator's frame rate

// ---- eadk stand-ins ----
static uint32_t rgba(uint16_t c) { return (c >> 11) << 3 | (((c >> 5) & 63) << 2) << 8 | ((c & 31) << 3) << 16 | 0xFF000000u; }
// The 3D view arrives in screen pixels
void eadk_display_push_rect(eadk_rect_t r, const eadk_color_t *px) {
  for (int y = 0; y < r.height && r.y + y < apex_h; y++)
    for (int x = 0; x < r.width && r.x + x < apex_w; x++) fb[(r.y + y) * apex_w + r.x + x] = rgba(px[y * r.width + x]);
}
// The HUD and menus come in calculator pixels: scale them up
void eadk_display_push_rect_uniform(eadk_rect_t r, eadk_color_t c) {
  int x0 = (int)(r.x * apex_scale), x1 = MIN(apex_w, (int)((r.x + r.width) * apex_scale));
  int y0 = (int)(r.y * apex_scale), y1 = MIN(apex_h, (int)((r.y + r.height) * apex_scale));
  uint32_t v = rgba(c);
  for (int y = y0; y < y1; y++)
    for (int x = x0; x < x1; x++) fb[y * apex_w + x] = v;
}
// Text in cells the size of the calculator's fonts (10 x 18 and 7 x 14), scaled up and drawn sharp
static uint32_t blend(uint32_t a, uint32_t b, int t) {  // t of 255 towards b
  uint32_t o = 0xFF000000u;
  for (int k = 0; k < 24; k += 8) o |= ((((a >> k) & 255) * (255 - t) + ((b >> k) & 255) * t) / 255) << k;
  return o;
}
void eadk_display_draw_string(const char *text, eadk_point_t p, bool large, eadk_color_t fg, eadk_color_t bg) {
  float cw = (large ? 10 : 7) * apex_scale;
  int ch = (int)((large ? 18 : 14) * apex_scale), n = (int)strlen(text), w = (int)(n * cw);
  int px = (int)(p.x * apex_scale), py = (int)(p.y * apex_scale);
  if (w <= 0) return;
  uint8_t *a = calloc((size_t)w * ch, 1);
  CGColorSpaceRef gray = CGColorSpaceCreateDeviceGray();
  CGContextRef c = CGBitmapContextCreate(a, w, ch, 8, w, gray, (CGBitmapInfo)kCGImageAlphaNone);
  CGContextSetGrayFillColor(c, 1, 1);
  CTFontRef font = CTFontCreateWithName(large ? CFSTR("Menlo-Bold") : CFSTR("Menlo-Regular"), cw / 0.6, NULL);
  for (int i = 0; i < n; i++) {  // one glyph per cell, on the cell's baseline
    UniChar u = (unsigned char)text[i];
    CGGlyph g;
    if (u == ' ' || !CTFontGetGlyphsForCharacters(font, &u, &g, 1)) continue;
    CGPoint at = CGPointMake(i * cw, (ch - CTFontGetAscent(font) - CTFontGetDescent(font)) / 2 + CTFontGetDescent(font));
    CTFontDrawGlyphs(font, &g, &at, 1, c);
  }
  uint32_t f = rgba(fg), b = rgba(bg);
  for (int y = 0; y < ch && py + y < apex_h; y++)
    for (int x = 0; x < w && px + x < apex_w; x++)
      fb[(py + y) * apex_w + px + x] = blend(b, f, a[y * w + x]);  // the bitmap's rows run top-down
  CFRelease(font), CGContextRelease(c), CGColorSpaceRelease(gray), free(a);
}
void eadk_timing_msleep(uint32_t ms) { usleep(ms * 1000); }

static uint64_t now_ms(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000000; }
uint32_t _eadk_timing_millis_low(void) { return (uint32_t)now_ms(); }
uint32_t _eadk_timing_millis_high(void) { return (uint32_t)(now_ms() >> 32); }

// The game scans the keyboard once per frame: pace it there, to the chosen frame rate.
void _eadk_keyboard_scan_do_scan(void) {
  static uint64_t last_ns;
  uint64_t frame_ns = (uint64_t)(1e9 / fps_cap), t = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
  if (last_ns && t - last_ns < frame_ns) usleep((useconds_t)((frame_ns - (t - last_ns)) / 1000));
  last_ns = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}
uint32_t _eadk_keyboard_scan_low(void) { return (uint32_t)key_state; }
uint32_t _eadk_keyboard_scan_high(void) { return (uint32_t)(key_state >> 32); }

// ---- saved tuning ----
static NSString *tuning_path(void) { return @TUNING_FILE; }
static void load_tuning(void) {
  NSString *s = [NSString stringWithContentsOfFile:tuning_path() encoding:NSUTF8StringEncoding error:nil];
  for (NSString *line in [s componentsSeparatedByString:@"\n"]) {
    NSArray *kv = [line componentsSeparatedByString:@"\t"];
    if (kv.count != 2) continue;
    float v = [kv[1] floatValue];
    if ([kv[0] isEqualToString:@"FPS cap"]) fps_cap = MAX(10, MIN(60, v));
    for (int i = 0; i < apex_tune_count; i++)
      if ([kv[0] isEqualToString:@(apex_tune[i].name)]) apex_tune[i].v = MAX(apex_tune[i].lo, MIN(apex_tune[i].hi, v));
  }
}

// ---- game view ----
static uint64_t key_bit(unsigned short code) {
  switch (code) {
    case 126: case 13: return 1ull << eadk_key_left_parenthesis;  // up, W: accelerate
    case 125: case 1: return 1ull << eadk_key_multiplication;     // down, S: brake / reverse
    case 123: case 0: return 1ull << eadk_key_six;                // left, A
    case 124: case 2: return 1ull << eadk_key_division;           // right, D
    case 49: return 1ull << eadk_key_four;                         // space: handbrake
    case 17: case 23: case 36: case 15: return 1ull << eadk_key_exe;  // T, 5, return, R: restart
    case 53: return 1ull << eadk_key_back;                         // esc: quit (or close the menu)
    case 48: case 46: return 1ull << eadk_key_ok;                  // tab, M: menu
  }
  return 0;
}

@interface GameView : NSView
@end
@implementation GameView
- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstResponder { return YES; }
- (void)keyDown:(NSEvent *)e { key_state |= key_bit(e.keyCode); }
- (void)keyUp:(NSEvent *)e { key_state &= ~key_bit(e.keyCode); }
- (BOOL)resignFirstResponder { key_state = 0; return YES; }
- (void)drawRect:(NSRect)dirty {
  [[NSColor blackColor] setFill];
  NSRectFill(self.bounds);
  CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
  CGContextRef bc = CGBitmapContextCreate(fb, apex_w, apex_h, 8, apex_w * 4, cs, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
  CGImageRef img = CGBitmapContextCreateImage(bc);
  CGFloat s = MIN(self.bounds.size.width / apex_w, self.bounds.size.height / apex_h);  // about one screen pixel each
  NSRect dst = NSMakeRect((self.bounds.size.width - apex_w * s) / 2, (self.bounds.size.height - apex_h * s) / 2, apex_w * s, apex_h * s);
  CGContextRef ctx = NSGraphicsContext.currentContext.CGContext;
  CGContextSaveGState(ctx);
  CGContextTranslateCTM(ctx, dst.origin.x, dst.origin.y + dst.size.height);
  CGContextScaleCTM(ctx, 1, -1);
  CGContextDrawImage(ctx, CGRectMake(0, 0, dst.size.width, dst.size.height), img);
  CGContextRestoreGState(ctx);
  CGImageRelease(img), CGContextRelease(bc), CGColorSpaceRelease(cs);
}
@end

@interface App : NSObject <NSApplicationDelegate>
@property NSWindow *window;
@end
@implementation App
- (void)applicationDidFinishLaunching:(NSNotification *)n {
  NSScreen *scr = NSScreen.mainScreen;
  NSRect screen = scr.frame;
  // Render at the display's own resolution, full screen below the menu bar's safe area (the notch)
  CGFloat bs = scr.backingScaleFactor;
  apex_w = MIN(8192, (int)(screen.size.width * bs));
  apex_h = MIN(4096, (int)((screen.size.height - scr.safeAreaInsets.top) * bs));
  apex_scale = apex_h / 240.0f;
  fb = calloc((size_t)apex_w * apex_h, 4);
  self.window = [[NSWindow alloc] initWithContentRect:NSInsetRect(screen, 80, 80)
                                            styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                                      NSWindowStyleMaskResizable | NSWindowStyleMaskMiniaturizable
                                              backing:NSBackingStoreBuffered defer:NO];
  self.window.title = @"Apex";
  GameView *game = [[GameView alloc] init];
  self.window.contentView = game;
  [self.window makeKeyAndOrderFront:nil];
  [self.window makeFirstResponder:game];
  [self.window toggleFullScreen:nil];
  [NSTimer scheduledTimerWithTimeInterval:1 / 60.0 repeats:YES block:^(NSTimer *t) { game.needsDisplay = YES; }];
  [NSThread detachNewThreadWithBlock:^{
    apex_main(0, NULL);
    dispatch_async(dispatch_get_main_queue(), ^{ [NSApp terminate:nil]; });  // Esc / Back quits the game
  }];
  NSString *snap = NSProcessInfo.processInfo.environment[@"APEX_SNAPSHOT"];
  if (snap) {  // self-check: the app draws its own window (no screen capture) into a PNG after a few seconds, then quits
    key_state |= 1ull << eadk_key_left_parenthesis;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 4 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
      NSBitmapImageRep *rep = [game bitmapImageRepForCachingDisplayInRect:game.bounds];
      [game cacheDisplayInRect:game.bounds toBitmapImageRep:rep];
      [[rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:snap atomically:YES];
      [NSApp terminate:nil];
    });
  }
}
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)a { return YES; }
@end

int main(int argc, const char *argv[]) {
  @autoreleasepool {
    load_tuning();
    NSApplication *app = NSApplication.sharedApplication;
    app.activationPolicy = NSApplicationActivationPolicyRegular;
    NSMenu *bar = [[NSMenu alloc] init], *menu = [[NSMenu alloc] init];
    NSMenuItem *item = [[NSMenuItem alloc] init];
    [menu addItemWithTitle:@"Quit Apex" action:@selector(terminate:) keyEquivalent:@"q"];
    item.submenu = menu;
    [bar addItem:item];
    app.mainMenu = bar;
    App *delegate = [[App alloc] init];
    app.delegate = delegate;
    [app activateIgnoringOtherApps:YES];
    [app run];
  }
  return 0;
}
