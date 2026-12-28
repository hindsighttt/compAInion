#include "overlay_tray.hpp"

#import <AppKit/AppKit.h>

using waifu::mac::TrayIcon;

namespace {

// The 40 pixel picture of src/app_icon.ico, which is a PNG.
constexpr unsigned char logo[] = {
    137,80,78,71,13,10,26,10,0,0,0,13,73,72,68,82,0,0,0,40,0,0,0,40,8,6,0,0,0,140,254,184,
    109,0,0,2,219,73,68,65,84,120,156,205,153,207,75,84,65,28,192,63,62,86,36,148,120,153,209,214,33,136,22,242,
    160,210,33,168,192,194,32,98,69,163,14,65,30,18,33,232,18,70,5,93,140,58,132,254,1,65,25,68,6,73,151,37,
    162,18,3,163,67,25,29,172,144,126,225,193,50,168,48,114,163,194,119,216,40,113,179,152,229,251,150,241,181,111,247,61,
    215,221,247,62,135,133,153,157,157,249,236,119,230,205,124,103,183,226,239,153,4,69,16,1,26,128,122,32,10,152,82,111,
    1,73,96,18,152,0,210,197,12,224,151,26,160,3,216,15,180,72,57,31,41,96,20,24,2,18,82,246,140,225,163,109,
    29,112,1,152,6,174,2,237,30,228,144,54,237,242,153,105,233,163,110,185,5,187,129,41,224,132,54,141,75,193,148,62,
    166,164,207,162,5,213,55,29,1,46,22,41,230,196,148,62,71,10,69,51,159,160,90,248,99,64,156,210,17,151,49,212,
    88,190,4,213,7,30,1,49,74,79,76,198,170,247,42,168,66,62,44,219,70,185,136,202,152,117,94,4,111,148,41,114,
    78,98,50,118,94,193,238,18,175,185,66,196,157,79,183,46,168,194,219,75,240,244,234,83,173,11,158,93,230,173,100,169,
    152,226,178,72,80,237,246,93,132,135,46,251,148,178,5,59,252,68,111,38,101,241,98,230,3,233,133,5,79,237,223,124,
    253,196,71,235,155,31,65,83,156,178,201,130,58,248,61,113,253,245,40,231,31,223,202,200,109,94,189,158,155,7,79,82,
    187,34,247,145,60,151,158,167,243,110,63,99,159,223,101,202,199,182,238,165,167,249,128,215,161,148,211,128,33,146,42,43,
    41,200,207,249,57,250,158,220,201,70,238,237,143,47,12,188,124,232,218,254,246,228,243,172,156,226,242,248,3,63,145,84,
    78,17,67,242,57,47,89,9,179,191,82,153,168,232,36,83,42,245,115,95,10,255,215,205,122,21,84,78,13,70,190,115,
    48,4,212,27,101,62,210,252,18,53,66,178,247,185,97,250,201,168,3,193,144,11,78,88,177,12,185,125,133,149,164,33,
    87,67,79,68,107,86,177,166,122,229,162,186,166,181,27,92,219,59,223,171,138,84,102,54,119,31,76,26,114,111,245,116,
    21,140,24,6,87,218,142,18,171,141,102,6,235,108,218,201,225,198,93,174,237,247,108,108,228,212,246,54,170,43,171,88,
    87,99,210,223,122,196,245,212,201,129,114,154,168,144,139,251,176,92,13,195,196,61,96,159,253,20,171,75,117,216,24,82,
    47,182,96,34,100,79,179,37,78,89,65,53,223,131,132,135,65,251,185,208,55,234,190,144,68,209,18,23,156,130,223,129,
    107,4,207,57,113,201,224,60,234,54,17,44,247,129,75,122,133,83,208,83,226,90,34,222,3,157,206,74,93,112,75,128,
    153,77,82,237,121,250,212,230,18,108,9,48,114,187,221,142,92,93,112,27,193,172,185,29,249,242,129,160,34,104,1,199,
    129,214,92,211,170,99,95,59,237,31,193,115,145,150,132,98,28,248,3,28,42,98,173,90,178,9,247,21,18,115,10,234,
    209,83,50,175,128,103,192,83,41,255,214,222,63,93,206,31,209,43,36,155,105,150,178,18,243,211,65,201,255,134,248,7,
    114,49,182,0,85,17,5,136,0,0,0,0,73,69,78,68,174,66,96,130};

} // namespace

@interface CompainionTray : NSObject <NSMenuDelegate> {
@public
    NSStatusItem* item;
    NSMenu* menu;
    NSMenuItem* open;
    NSMenuItem* copy;
    NSTimer* timer;
    std::function<void(TrayIcon::Choice)> chosen;
    std::function<void()> work;
    BOOL dictation;
}
@end

@implementation CompainionTray
- (instancetype)init {
    if (!(self = [super init])) return nil;
    menu = [[NSMenu alloc] initWithTitle:@"compAInion"];
    menu.delegate = self;
    menu.autoenablesItems = NO;
    const auto add = ^(NSString* title, SEL action) {
        NSMenuItem* entry = [self->menu addItemWithTitle:title action:action keyEquivalent:@""];
        entry.target = self;
        return entry;
    };
    open = add(@"Open Studio", @selector(openStudio));
    copy = add(@"Copy last dictation", @selector(copyDictation));
    [menu addItem:NSMenuItem.separatorItem];
    add(@"Exit compAInion", @selector(exitApp));
    item = [NSStatusBar.systemStatusBar statusItemWithLength:NSSquareStatusItemLength];
    NSImage* image = [[NSImage alloc] initWithData:[NSData dataWithBytes:logo length:sizeof(logo)]];
    image.size = NSMakeSize(18, 18);
    item.button.image = image;
    item.button.accessibilityLabel = @"compAInion";
    item.button.target = self;
    item.button.action = @selector(clicked);
    [item.button sendActionOn:NSEventMaskLeftMouseUp | NSEventMaskRightMouseUp];
    return self;
}
- (void)clicked {
    NSEvent* event = NSApp.currentEvent;
    if (event.type != NSEventTypeRightMouseUp && !(event.modifierFlags & NSEventModifierFlagControl)) return [self openStudio];
    if (work) work();
    [menu popUpMenuPositioningItem:nil atLocation:NSMakePoint(0, item.button.bounds.size.height + 5) inView:item.button];
}
- (void)menuWillOpen:(NSMenu*)opened {
    copy.enabled = dictation;
    // The menu has a run loop of its own that stops the app's.
    timer = [NSTimer timerWithTimeInterval:0.02 target:self selector:@selector(tick) userInfo:nil repeats:YES];
    [NSRunLoop.currentRunLoop addTimer:timer forMode:NSRunLoopCommonModes];
}
- (void)menuDidClose:(NSMenu*)closed {
    [timer invalidate];
    timer = nil;
}
- (void)tick { if (work) work(); }
- (void)openStudio { if (chosen) chosen(TrayIcon::Choice::OpenStudio); }
- (void)copyDictation { if (chosen) chosen(TrayIcon::Choice::CopyDictation); }
- (void)exitApp { if (chosen) chosen(TrayIcon::Choice::Exit); }
@end

namespace waifu::mac {

struct TrayIcon::Impl {
    CompainionTray* tray = [[CompainionTray alloc] init];
};

TrayIcon::TrayIcon(std::function<void(Choice)> chosen) : impl_(std::make_unique<Impl>()) {
    impl_->tray->chosen = std::move(chosen);
}
TrayIcon::~TrayIcon() {
    impl_->tray->chosen = nullptr;
    impl_->tray->work = nullptr;
    [impl_->tray->timer invalidate];
    [NSStatusBar.systemStatusBar removeStatusItem:impl_->tray->item];
}
void TrayIcon::setShortcut(const std::string& name) {
    const auto tray = impl_->tray;
    // Shown the way Windows shows it, on the right. It works everywhere, unlike a menu's own shortcuts.
    NSMutableParagraphStyle* style = [[NSMutableParagraphStyle alloc] init];
    style.tabStops = @[[[NSTextTab alloc] initWithTextAlignment:NSTextAlignmentRight location:230 options:@{}]];
    tray->open.attributedTitle = [[NSAttributedString alloc]
        initWithString:[NSString stringWithFormat:@"Open Studio	%s", name.c_str()]
            attributes:@{NSParagraphStyleAttributeName : style, NSFontAttributeName : [NSFont menuFontOfSize:0]}];
    tray->item.button.toolTip = [NSString stringWithFormat:@"compAInion (%s opens Studio)", name.c_str()];
}
void TrayIcon::setDictationAvailable(bool available) { impl_->tray->dictation = available; }
void TrayIcon::whileMenuOpen(std::function<void()> work) { impl_->tray->work = std::move(work); }

} // namespace waifu::mac
