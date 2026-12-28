#include "remote_view.hpp"

#include "avatar.hpp"
#include "render_settings.hpp"
#include "renderer.hpp"

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include <stb_image_write.h>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <iostream>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace waifu {
namespace {

#ifndef _WIN32
using SOCKET = int;
constexpr SOCKET INVALID_SOCKET = -1;
int closesocket(SOCKET socket) { return close(socket); }
#endif

std::string environment(const char* name) {
#ifdef _WIN32
    char* value = nullptr;
    std::size_t length = 0;
    if (_dupenv_s(&value, &length, name) || !value) return {};
    std::string result(value);
    std::free(value);
    return result;
#else
    const char* value = std::getenv(name);
    return value ? value : "";
#endif
}

// A one-shot picture from this PC's renderer, so the phone's own drawing can be compared with it pixel for pixel.
struct Snapshot {
    int width = 540;
    int height = 1170;
    bool closeUp = false;
    float yaw = 0.0f;
};

// The same framing as the stage page's camera (tools/remote_stage/stage.js, phoneCamera).
SceneCamera phoneCamera(const Avatar& avatar, const Snapshot& request) {
    const auto bounds = avatar.bounds();
    const auto motion = avatar.groundMotion();
    const float height = std::max(bounds.max.y - bounds.min.y, 0.01f);
    const float radius = std::max(glm::length(bounds.max - bounds.min) * 0.5f, 0.01f);
    const float aspect = static_cast<float>(request.width) / static_cast<float>(request.height);
    const float fov = glm::radians(request.closeUp ? 24.0f : 30.0f);
    const float visible = request.closeUp ? height * 0.60f : height * 1.22f;
    const float centreY = request.closeUp ? bounds.max.y - visible * 0.44f : bounds.min.y + visible * 0.38f;
    const glm::vec3 target((bounds.min.x + bounds.max.x) * 0.5f + motion.x, centreY + motion.y,
                           (bounds.min.z + bounds.max.z) * 0.5f + motion.z);
    const float distance = visible * 0.5f / std::tan(fov * 0.5f);
    constexpr float pitch = 0.03f;
    const glm::vec3 eye = target + distance * glm::vec3(std::sin(request.yaw) * std::cos(pitch), std::sin(pitch),
                                                        std::cos(request.yaw) * std::cos(pitch));
    const auto projection = glm::perspective(fov, aspect, radius * 0.005f, distance + radius * 16.0f);
    return {glm::lookAt(eye, target, glm::vec3(0, 1, 0)), projection, eye, radius, distance};
}

bool sendAll(SOCKET socket, const void* data, std::size_t size) {
    const auto* bytes = static_cast<const char*>(data);
    while (size) {
        const auto sent = send(socket, bytes, static_cast<int>(std::min<std::size_t>(size, 1 << 20)), 0);
        if (sent <= 0) return false;
        bytes += sent;
        size -= static_cast<std::size_t>(sent);
    }
    return true;
}

// One message to the bridge: 4-byte big-endian length, then a kind letter and its payload.
std::vector<std::uint8_t> message(char kind, const void* payload, std::size_t size) {
    std::vector<std::uint8_t> out(5 + size);
    const auto length = htonl(static_cast<std::uint32_t>(size + 1));
    std::memcpy(out.data(), &length, 4);
    out[4] = static_cast<std::uint8_t>(kind);
    if (size) std::memcpy(out.data() + 5, payload, size);
    return out;
}

} // namespace

struct RemoteView::Impl {
    std::uint16_t port{};
    std::string key;
    std::unique_ptr<Renderer> renderer;
    double nextPose = -1.0, lastSettingsCheck = -1.0;
    const Avatar* sentAvatar = nullptr;
    std::string sentSettings;
    std::uint64_t sentEpoch = 0;
    std::vector<std::uint8_t> pose;

    // Written by update(), drained by the worker. Scene and settings must all arrive; only the newest pose matters.
    std::mutex outMutex;
    std::condition_variable wake;
    std::deque<std::vector<std::uint8_t>> reliable;
    std::optional<std::vector<std::uint8_t>> latestPose;

    std::mutex requestMutex;
    int fps = 20;
    std::optional<Snapshot> snapshot;
    std::atomic<std::uint64_t> epoch{0};
    std::atomic<bool> connected{false}, watching{false}, stopping{false};
    std::thread worker;

    void command(const std::string& line) {
        std::istringstream words(line);
        std::string name;
        words >> name;
        std::scoped_lock lock(requestMutex);
        if (name == "watch") {
            int on = 0;
            words >> on;
            watching.store(on != 0);
        } else if (name == "fps") {
            int value = 0;
            if (words >> value) fps = std::clamp(value, 2, 30);
        } else if (name == "snapshot") {
            Snapshot request;
            std::string framing;
            if (words >> request.width >> request.height >> framing >> request.yaw && std::isfinite(request.yaw)) {
                request.width = std::clamp(request.width, 64, 2048);
                request.height = std::clamp(request.height, 64, 2048);
                request.closeUp = framing == "close";
                snapshot = request;
            }
        }
    }

    void queue(std::vector<std::uint8_t> data) {
        {
            std::scoped_lock lock(outMutex);
            reliable.push_back(std::move(data));
        }
        wake.notify_one();
    }

    void run() {
#ifdef _WIN32
        WSADATA data{};
        if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return;
#endif
        std::string inbox;
        while (!stopping) {
            const SOCKET link = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            sockaddr_in address{};
            address.sin_family = AF_INET;
            address.sin_port = htons(port);
            inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
            if (link == INVALID_SOCKET || connect(link, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
                if (link != INVALID_SOCKET) closesocket(link);
                std::unique_lock lock(outMutex);
                wake.wait_for(lock, std::chrono::seconds(2), [this] { return stopping.load(); });
                continue;
            }
#ifdef _WIN32
            const DWORD timeout = 3000;
            const BOOL noDelay = TRUE;
#else
            const timeval timeout{3, 0};
            const int noDelay = 1;
            setsockopt(link, SOL_SOCKET, SO_NOSIGPIPE, &noDelay, sizeof(noDelay)); // A closed bridge must not end the app.
#endif
            setsockopt(link, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
            setsockopt(link, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));
            const std::string hello = "compAInion-view " + key + "\n";
            if (!sendAll(link, hello.data(), hello.size())) {
                closesocket(link);
                continue;
            }
            {
                // Whatever was queued for an earlier connection is stale; update() sends the scene again.
                std::scoped_lock lock(outMutex);
                reliable.clear();
                latestPose.reset();
            }
            ++epoch;
            connected = true;
            inbox.clear();
            bool alive = true;
            while (alive && !stopping) {
                fd_set readable;
                FD_ZERO(&readable);
                FD_SET(link, &readable);
                timeval none{};
                if (select(static_cast<int>(link) + 1, &readable, nullptr, nullptr, &none) > 0) {
                    char buffer[1024];
                    const auto received = recv(link, buffer, sizeof(buffer), 0);
                    if (received <= 0) break;
                    inbox.append(buffer, static_cast<std::size_t>(received));
                    for (auto end = inbox.find('\n'); end != std::string::npos; end = inbox.find('\n')) {
                        command(inbox.substr(0, end));
                        inbox.erase(0, end + 1);
                    }
                }
                std::deque<std::vector<std::uint8_t>> batch;
                std::optional<std::vector<std::uint8_t>> next;
                {
                    std::unique_lock lock(outMutex);
                    wake.wait_for(lock, std::chrono::milliseconds(20),
                                  [this] { return !reliable.empty() || latestPose || stopping.load(); });
                    batch.swap(reliable);
                    next.swap(latestPose);
                }
                for (const auto& item : batch) alive = alive && sendAll(link, item.data(), item.size());
                if (next) alive = alive && sendAll(link, next->data(), next->size());
            }
            connected = false;
            watching = false;
            closesocket(link);
        }
#ifdef _WIN32
        WSACleanup();
#endif
    }
};

RemoteView::RemoteView(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

std::unique_ptr<RemoteView> RemoteView::fromEnvironment() {
    const auto value = environment("WAIFU_REMOTE_VIEW");
    const auto colon = value.find(':');
    if (colon == std::string::npos) return nullptr;
    auto impl = std::make_unique<Impl>();
    try {
        const int port = std::stoi(value.substr(0, colon));
        if (port <= 0 || port > 65535) return nullptr;
        impl->port = static_cast<std::uint16_t>(port);
    } catch (const std::exception&) {
        return nullptr;
    }
    impl->key = value.substr(colon + 1);
    if (impl->key.empty()) return nullptr;
    auto* raw = impl.get();
    raw->worker = std::thread([raw] { raw->run(); });
    return std::unique_ptr<RemoteView>(new RemoteView(std::move(impl)));
}

RemoteView::~RemoteView() {
    impl_->stopping = true;
    impl_->wake.notify_all();
    if (impl_->worker.joinable()) impl_->worker.join();
}

void RemoteView::update(const Avatar& avatar, const RenderSettings& settings, const std::filesystem::path& shaders,
                        double now) {
    auto& self = *impl_;
    if (!self.connected) {
        self.nextPose = -1.0;
        return;
    }
    // A new connection or a new character: the scene, the shader folder and the settings, once.
    const auto epoch = self.epoch.load();
    if (epoch != self.sentEpoch || &avatar != self.sentAvatar) {
        self.sentEpoch = epoch;
        self.sentAvatar = &avatar;
        self.sentSettings.clear();
        const auto folder = shaders.u8string();
        self.queue(message('D', folder.data(), folder.size()));
        const auto scene = avatar.remoteScene();
        self.queue(message('M', scene.data(), scene.size()));
    }
    if (self.sentSettings.empty() || now - self.lastSettingsCheck >= 0.5) {
        self.lastSettingsCheck = now;
        std::ostringstream text;
        writeRenderSettings(text, settings);
        if (auto current = text.str(); current != self.sentSettings) {
            self.queue(message('S', current.data(), current.size()));
            self.sentSettings = std::move(current);
        }
    }

    std::optional<Snapshot> snapshot;
    int fps = 20;
    {
        std::scoped_lock lock(self.requestMutex);
        snapshot.swap(self.snapshot);
        fps = self.fps;
    }
    if (snapshot) {
        // The pose and the picture of that same instant, for the stage page to compare with its own drawing.
        try {
            if (!self.renderer) self.renderer = std::make_unique<Renderer>(shaders);
            self.renderer->updateShaders();
            std::vector<unsigned char> bgra(static_cast<std::size_t>(snapshot->width) * snapshot->height * 4);
            self.renderer->drawOverlay(avatar, phoneCamera(avatar, *snapshot), snapshot->width, snapshot->height,
                                       settings, bgra.data());
            std::vector<unsigned char> rgba(bgra.size());
            const auto row = static_cast<std::size_t>(snapshot->width) * 4;
            for (int y = 0; y < snapshot->height; ++y) {
                const auto* source = bgra.data() + static_cast<std::size_t>(snapshot->height - 1 - y) * row;
                auto* target = rgba.data() + static_cast<std::size_t>(y) * row;
                for (std::size_t x = 0; x < row; x += 4) {
                    target[x] = source[x + 2];
                    target[x + 1] = source[x + 1];
                    target[x + 2] = source[x];
                    target[x + 3] = source[x + 3];
                }
            }
            std::vector<std::uint8_t> png;
            stbi_write_png_to_func(
                [](void* context, void* bytes, int size) {
                    auto& out = *static_cast<std::vector<std::uint8_t>*>(context);
                    out.insert(out.end(), static_cast<std::uint8_t*>(bytes), static_cast<std::uint8_t*>(bytes) + size);
                },
                &png, snapshot->width, snapshot->height, 4, rgba.data(), static_cast<int>(row));
            self.pose.clear();
            avatar.writeRemotePose(self.pose, 1);
            self.queue(message('P', self.pose.data(), self.pose.size()));
            self.queue(message('J', png.data(), png.size()));
        } catch (const std::exception& error) {
            std::cerr << "Phone snapshot failed: " << error.what() << '\n';
        }
    }

    // On a fixed timeline, so 20 a second from a 30 fps loop alternates one and two frames instead of always two.
    if (!self.watching) {
        self.nextPose = -1.0;
        return;
    }
    if (self.nextPose >= 0.0 && now < self.nextPose) return;
    self.nextPose = self.nextPose < 0.0 || now - self.nextPose > 0.25 ? now + 1.0 / fps : self.nextPose + 1.0 / fps;
    self.pose.clear();
    avatar.writeRemotePose(self.pose);
    {
        std::scoped_lock lock(self.outMutex);
        self.latestPose = message('P', self.pose.data(), self.pose.size());
    }
    self.wake.notify_one();
}

} // namespace waifu
