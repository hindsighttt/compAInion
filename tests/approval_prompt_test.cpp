// The window that asks for approval, on its own. tools/test_approval_prompt.py runs it.
//   picture <request.json> <picture.bmp> <fonts> <scale> [hovered button] [scroll]
//   watch <folder> <fonts> [left top right bottom of her place]     until its input ends

#include "approval_prompt.hpp"
#include "files.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <cstdio>
#include <iostream>
#include <string>

int wmain(int count, wchar_t** words) {
    using namespace waifu;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const std::wstring_view mode = count > 1 ? words[1] : L"";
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
            std::ofstream out(words[3], std::ios::binary);
            out.write(reinterpret_cast<const char*>(&file), sizeof(file));
            out.write(reinterpret_cast<const char*>(&info), sizeof(info));
            out.write(reinterpret_cast<const char*>(picture->pixels.data()), static_cast<std::streamsize>(picture->pixels.size()));
            for (const auto& button : picture->buttons) std::printf("%ld %ld %ld %ld\n", button.left, button.top, button.right, button.bottom);
            std::printf("%g\n", picture->scrollable);
            return out.good() ? 0 : 1;
        }
        if (mode == L"watch" && count >= 4) {
            ApprovalPrompt prompt(words[2], words[3]);
            ApprovalScene scene;
            if (count > 7) {
                scene.live = true;
                scene.her = ApprovalScene::Area{std::stol(words[4]), std::stol(words[5]), std::stol(words[6]), std::stol(words[7])};
            }
            prompt.update(scene);
            std::puts("ready");
            std::fflush(stdout);
            std::string line;
            while (std::getline(std::cin, line)) {}
            return 0;
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 2;
}
