#pragma once

#include <memory>
#include <thread>

namespace waifu {

// Receives HeadAudio visemes and their corresponding PCM blocks from stdin.
class SpeechStream {
public:
    explicit SpeechStream(unsigned sampleRate = 16000);
    ~SpeechStream();

    void poll();
    void setVolume(float volume);
    // Fade out the reply being played and drop its remaining audio (the user started talking).
    void interrupt();
    [[nodiscard]] bool playing() const;
    [[nodiscard]] int viseme() const;
    // 0 neutral, 1 happy, 2 angry, 3 sad, 4 shy, 5 surprise, 6 think. Follows the audio being played.
    [[nodiscard]] int emotion() const;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
    std::jthread deviceWorker_;
};

} // namespace waifu
