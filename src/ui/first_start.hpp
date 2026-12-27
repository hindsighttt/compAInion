#pragma once

// The first start: the steps from an empty app to a companion on the desktop. It takes the place of Studio's views
// until it is finished or put aside. The website's design preview (/onboarding) shows the same steps.

#include "stage.hpp"

#include <filesystem>
#include <optional>
#include <string>

namespace waifu {

class TuningPanel;

struct FirstStartUi {
    // Own: with the person's own keys and model. Account: a preview of the steps for our own service. Connecting is
    // real, but the service can't answer for her yet, so the other steps save nothing.
    enum class Flow { Own, Account };
    enum class End { None, Session, Studio, Quit }; // Session: with voice. Studio: without, because something is missing.
    enum class Pose { Sleep, Wake, Rest, Listen };
    struct Options {
        Flow flow = Flow::Own;
        std::filesystem::path project, voice, progress, sample;
        std::filesystem::path hers; // The model of the character the app comes with, when it is there.
        bool trial = false; // Only to look at: leaves Windows alone and closes at the end.
        bool website = false; // The website's version: signing in comes first and can't be skipped, and there are no keys.
        bool signIn = false;  // Only that step, for a website copy that was used before.
        bool live = false;    // After signing in, open on the desktop.
    };
    struct Cue { Pose pose; float seconds; };

    static void begin(TuningPanel& t, const Options& options);
    static bool active();
    static void frame(TuningPanel& t);
    static const studio::FirstScene& scene();
    static bool figure(); // She has a body, and it isn't a portrait right now.

    static bool offer(const std::filesystem::path& file); // A file dropped on the window.
    static std::optional<std::filesystem::path> takeModel(); // To open now. Answer with modelOpened.
    static void modelOpened(const std::string& error);
    static bool loading(); // Only the interface can be drawn while the model is read.
    static std::optional<Cue> takeCue();
    static void characterSaved(const std::string& id);
    static void characterFailed(const std::string& error);

    static End end();
    static bool endLive();
    static void close(); // Stops the helper.
    static void farewell(); // Covers the window until the next one is there.
};

} // namespace waifu
