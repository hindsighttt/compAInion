// The window that asks for approval, on its own. tools/test_approval_prompt.py runs it.
//   picture <request.json> <picture.bmp> <fonts> <scale> [hovered button] [scroll]
//   watch <folder> <fonts> [left top right bottom of her place]     until its input ends

#include "approval_prompt.hpp"
#include "files.hpp"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include "mac/approval_testing.hpp"

#include <GLFW/glfw3.h>

#include <mutex>
#include <thread>
#endif

#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

#ifdef _WIN32
int wmain(int count, wchar_t** words) {
    using namespace waifu;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
#else
// The start of a picture file, as Windows has it.
#pragma pack(push, 1)
using DWORD = std::uint32_t;
struct BITMAPFILEHEADER {
    std::uint16_t bfType;
    DWORD bfSize, bfReserved;
    DWORD bfOffBits;
};
struct BITMAPINFOHEADER {
    DWORD biSize;
    std::int32_t biWidth, biHeight;
    std::uint16_t biPlanes, biBitCount;
    DWORD biCompression, biSizeImage;
    std::int32_t biXPelsPerMeter, biYPelsPerMeter;
    DWORD biClrUsed, biClrImportant;
};
#pragma pack(pop)

// As the app does it: the main thread waits for events, and the prompt runs beside it. Lines from the input are
// clicks and keys (see approval_testing.hpp), or "busy <milliseconds>", which holds up the main thread.
void mainLoop() {
    std::mutex mutex;
    std::vector<std::string> lines;
    std::atomic<bool> ended = false;
    std::thread reader([&] {
        for (std::string line; std::getline(std::cin, line); glfwPostEmptyEvent()) {
            const std::lock_guard lock(mutex);
            lines.push_back(line);
        }
        ended = true;
        glfwPostEmptyEvent();
    });
    while (!ended) {
        glfwWaitEventsTimeout(0.5);
        std::vector<std::string> now;
        {
            const std::lock_guard lock(mutex);
            now.swap(lines);
        }
        for (const auto& line : now) {
            if (line.starts_with("busy ")) std::this_thread::sleep_for(std::chrono::milliseconds(std::stoi(line.substr(5))));
            else waifu::mac::approval::act(line);
        }
    }
    reader.join();
}

int main(int count, char** plain) {
    using namespace waifu;
    std::vector<std::wstring> words;
    for (int i = 0; i < count; ++i) words.push_back(pathFromUtf8(plain[i]).wstring());
#endif
    const std::wstring_view mode = count > 1 ? std::wstring_view(words[1]) : L"";
    try {
        if (mode == L"picture" && count >= 6) {
            const auto request = readFile(words[2]);
            ApprovalPrompt::Pose pose;
            if (count > 6) pose.hovered = std::stoi(words[6]);
            if (count > 7) pose.scroll = std::stof(words[7]);
            const auto picture = ApprovalPrompt::draw({request.data(), request.size()}, words[4], std::stof(words[5]), pose);
            if (!picture) {
                std::puts("not a request");
                return 2;
            }
            BITMAPFILEHEADER file{};
            BITMAPINFOHEADER info{};
            info.biSize = sizeof(info);
            info.biWidth = picture->width;
            info.biHeight = picture->height;
            info.biPlanes = 1;
            info.biBitCount = 32;
            file.bfType = 0x4D42;
            file.bfOffBits = sizeof(file) + sizeof(info);
            file.bfSize = file.bfOffBits + static_cast<DWORD>(picture->pixels.size());
            std::ofstream out(std::filesystem::path(words[3]), std::ios::binary);
            out.write(reinterpret_cast<const char*>(&file), sizeof(file));
            out.write(reinterpret_cast<const char*>(&info), sizeof(info));
            out.write(reinterpret_cast<const char*>(picture->pixels.data()), static_cast<std::streamsize>(picture->pixels.size()));
            for (const auto& button : picture->buttons) std::printf("%ld %ld %ld %ld\n", button.left, button.top, button.right, button.bottom);
            std::printf("%g\n", picture->scrollable);
            return out.good() ? 0 : 1;
        }
        if (mode == L"watch" && count >= 4) {
#ifndef _WIN32
            glfwInitHint(GLFW_COCOA_CHDIR_RESOURCES, GLFW_FALSE);
            if (!glfwInit()) return 1;
#endif
            ApprovalPrompt prompt(words[2], words[3]);
            ApprovalScene scene;
            if (count > 7) {
                scene.live = true;
                scene.her = ApprovalScene::Area{std::stol(words[4]), std::stol(words[5]), std::stol(words[6]), std::stol(words[7])};
            }
            prompt.update(scene);
            std::puts("ready");
            std::fflush(stdout);
#ifdef _WIN32
            std::string line;
            while (std::getline(std::cin, line)) {}
#else
            mainLoop();
#endif
            return 0;
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 2;
}
