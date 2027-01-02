// compAInion.app: starts the compAInion next to it. Everything compAInion starts then belongs to this app, so
// macOS asks for the microphone and the other permissions once, in its name.
#import <Cocoa/Cocoa.h>

@interface Launcher : NSObject <NSApplicationDelegate>
@property(strong) NSTask* task;
@end

@implementation Launcher
- (void)applicationDidFinishLaunching:(NSNotification*)notification {
    NSURL* folder = NSBundle.mainBundle.bundleURL.URLByResolvingSymlinksInPath.URLByDeletingLastPathComponent; // A shortcut may point here.
    // Studio without voice runs on by itself, so this may be the second time. Bring that one back instead.
    NSURL* program = [folder URLByAppendingPathComponent:@"compAInion"];
    for (NSRunningApplication* running in NSWorkspace.sharedWorkspace.runningApplications) {
        if (![running.executableURL.URLByResolvingSymlinksInPath isEqual:program]) continue;
        [self applicationShouldHandleReopen:NSApp hasVisibleWindows:NO];
        exit(0);
    }
    NSMutableDictionary* environment = [NSProcessInfo.processInfo.environment mutableCopy];
    environment[@"WAIFU_OPENED_FROM_FINDER"] = @"1"; // No terminal shows its errors.
    self.task = [NSTask new];
    self.task.executableURL = program;
    self.task.currentDirectoryURL = folder;
    self.task.environment = environment;
    self.task.arguments = [NSProcessInfo.processInfo.arguments subarrayWithRange:NSMakeRange(1, NSProcessInfo.processInfo.arguments.count - 1)];
    self.task.terminationHandler = ^(NSTask* task) { exit(task.terminationStatus); };
    NSError* error = nil;
    if ([self.task launchAndReturnError:&error]) return;
    NSAlert* alert = [NSAlert new];
    alert.messageText = @"compAInion could not start";
    alert.informativeText = @"This app has to stay in the folder it was built in, next to the compAInion program.";
    [NSApp activateIgnoringOtherApps:YES];
    [alert runModal];
    exit(1);
}
- (BOOL)applicationShouldHandleReopen:(NSApplication*)sender hasVisibleWindows:(BOOL)visible {
    [NSDistributedNotificationCenter.defaultCenter postNotificationName:@"cc.compainion.app.reopen" object:nil userInfo:nil deliverImmediately:YES];
    return NO;
}
@end

int main() {
    @autoreleasepool {
        Launcher* launcher = [Launcher new];
        NSApplication.sharedApplication.delegate = launcher;
        [NSApp run];
    }
}
