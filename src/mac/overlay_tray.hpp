#pragma once

// The icon in the menu bar, where Windows has one in the tray.

#include <functional>
#include <memory>
#include <string>

namespace waifu::mac {

class TrayIcon {
public:
    enum class Choice { OpenStudio, CopyDictation, Exit };

    explicit TrayIcon(std::function<void(Choice)> chosen);
    ~TrayIcon();
    void setShortcut(const std::string& name); // Of Open Studio.
    void setDictationAvailable(bool available);
    // Runs before the menu opens and every 20 ms while it is open.
    void whileMenuOpen(std::function<void()> work);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace waifu::mac
