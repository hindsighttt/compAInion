#include "system.hpp"

#include "files.hpp"

#import <Cocoa/Cocoa.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#include <mach-o/dyld.h>
#include <unistd.h>

#include <cctype>

namespace waifu::mac {

namespace fs = std::filesystem;

namespace {
NSString* text(const std::string& words) { return [NSString stringWithUTF8String:words.c_str()] ?: @""; }

// Windows belong to the main thread.
void onMainThread(void (^work)()) {
    if (NSThread.isMainThread) work();
    else dispatch_sync(dispatch_get_main_queue(), work);
}
// A panel of the app comes to the front and gives the keyboard back to the window that had it.
NSModalResponse ask(NSModalResponse (^panel)()) {
    [NSApplication sharedApplication];
    if (NSApp.activationPolicy == NSApplicationActivationPolicyProhibited) [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    NSWindow* before = NSApp.keyWindow;
    [NSApp activateIgnoringOtherApps:YES];
    const auto answer = panel();
    [before makeKeyWindow];
    return answer;
}
NSArray<UTType*>* types(const std::vector<std::string>& extensions) {
    NSMutableArray<UTType*>* found = [NSMutableArray array];
    for (const auto& extension : extensions)
        if (UTType* type = [UTType typeWithFilenameExtension:text(extension)]) [found addObject:type];
    return found;
}
std::optional<fs::path> pathOf(NSURL* url) {
    const char* path = url.fileSystemRepresentation;
    return path ? std::optional(fs::path(path)) : std::nullopt;
}
// "https:", "mailto:" and so on, but not a path.
bool isAddress(const std::string& target) {
    const auto colon = target.find(':');
    if (colon == std::string::npos || colon < 2 || !std::isalpha(static_cast<unsigned char>(target[0]))) return false;
    return target.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789+.-") == colon;
}
} // namespace

fs::path executablePath() {
    std::uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string path(size, '\0');
    if (_NSGetExecutablePath(path.data(), &size) != 0) return {};
    path.resize(path.find('\0') == std::string::npos ? path.size() : path.find('\0'));
    std::error_code error;
    const auto real = fs::canonical(path, error);
    return error ? fs::path(path) : real;
}

std::string computerName() {
    char name[256]{};
    if (gethostname(name, sizeof(name) - 1) != 0) return {};
    std::string found(name);
    if (found.ends_with(".local")) found.resize(found.size() - 6);
    return found;
}

bool open(const std::string& target) {
    if (target.empty()) return false;
    __block BOOL opened = NO;
    onMainThread(^{
        NSURL* url = isAddress(target) ? [NSURL URLWithString:text(target)] : [NSURL fileURLWithPath:text(target)];
        opened = url && [NSWorkspace.sharedWorkspace openURL:url];
    });
    return opened;
}

void showError(const std::string& message) {
    onMainThread(^{
        ask(^{
            NSAlert* alert = [NSAlert new];
            alert.alertStyle = NSAlertStyleCritical;
            alert.messageText = @"compAInion";
            alert.informativeText = text(message);
            return [alert runModal];
        });
    });
}

std::optional<fs::path> chooseFile(const std::string& title, const std::vector<std::string>& extensions) {
    __block std::optional<fs::path> chosen;
    onMainThread(^{
        NSOpenPanel* panel = [NSOpenPanel openPanel];
        panel.message = text(title);
        panel.canChooseDirectories = NO;
        panel.allowsMultipleSelection = NO;
        if (!extensions.empty()) panel.allowedContentTypes = types(extensions);
        if (ask(^{ return [panel runModal]; }) == NSModalResponseOK) chosen = pathOf(panel.URL);
    });
    return chosen;
}

std::optional<fs::path> chooseSaveFile(const std::string& title, const std::string& name, const std::string& extension) {
    __block std::optional<fs::path> chosen;
    onMainThread(^{
        NSSavePanel* panel = [NSSavePanel savePanel];
        panel.message = text(title);
        panel.nameFieldStringValue = text(name);
        panel.canCreateDirectories = YES;
        panel.extensionHidden = NO;
        if (!extension.empty()) panel.allowedContentTypes = types({extension});
        if (ask(^{ return [panel runModal]; }) == NSModalResponseOK) chosen = pathOf(panel.URL);
    });
    return chosen;
}

} // namespace waifu::mac
