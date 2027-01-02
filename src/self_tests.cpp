#include "self_tests.hpp"

#include "files.hpp"
#include "ui/app.hpp"
#include "ui/capture.hpp"
#if defined(_WIN32) || defined(__APPLE__)
#include "desktop_overlay.hpp"
#include "account.hpp"
#include "dictation_shortcut.hpp"
#include "first_start.hpp"
#include "microphone_meter.hpp"
#endif
#ifdef __APPLE__
#include "mac/window.hpp"
#include <unistd.h>
#endif
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

#include <glad/gl.h>
#include <GLFW/glfw3.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifdef __APPLE__
static int GetCurrentProcessId() { return getpid(); }
#endif

namespace waifu {

namespace fs = std::filesystem;

#if defined(_WIN32) || defined(__APPLE__)
namespace {

// Checks that a moved thought bubble is saved with the character and drawn where Studio shows it.
void verifyThoughtBubble(GLFWwindow* window) {
    auto fail = [](const char* message) { throw std::runtime_error(std::string("Thought bubble check: ") + message); };

    CornerPeekSettings saved;
    saved.cornerPeek = true;
    saved.thoughtBubble.enabled = true;
    saved.thoughtBubble.offsetX = 37;
    saved.thoughtBubble.offsetY = -55;
    // Values on both sides of one, so a clamp or a swapped field cannot pass by accident.
    saved.gradientAlphaFalloff = 0.4f;
    saved.gradientColorFalloff = 2.75f;
    const auto file = std::filesystem::temp_directory_path() /
                      ("waifu-thought-check-" + std::to_string(GetCurrentProcessId()) + ".cfg");
    saved.save(file);
    const auto loaded = CornerPeekSettings::load(file);
    std::string text;
    {
        std::ifstream in(file);
        text.assign(std::istreambuf_iterator<char>(in), {});
    }
    // Rewrites the file without its last `lines` lines, the way an older version would have saved it.
    const auto loadWithout = [&](int lines) {
        auto trimmed = text;
        for (int i = 0; i < lines; ++i) {
            trimmed.erase(trimmed.find_last_not_of('\n') + 1);
            trimmed.erase(trimmed.find_last_of('\n') + 1);
        }
        std::ofstream(file, std::ios::trunc) << trimmed;
        return CornerPeekSettings::load(file);
    };
    // Card mode adds four lines at the end (its options, then three colors). Files from before it end after the
    // gradient falloffs and keep the default card.
    constexpr int cardLines = 4;
    const auto beforeCard = loadWithout(cardLines);
    // Files saved before the falloff sliders end at the bubble offset and keep a falloff of one.
    const auto beforeFalloff = loadWithout(cardLines + 1);
    // Files saved before bubbles could move end at the microphone style and keep the default spot.
    const auto beforeOffset = loadWithout(cardLines + 2);
    std::filesystem::remove(file);
    if (!beforeCard || *beforeCard != saved) fail("a settings file without a card did not load with the default card");

    CornerPeekSettings cardSaved;
    cardSaved.card = {true, true, 333, 21, 5, false, false, false, 3, 0.8f, 0.6f,
                      {0.1f, 0.2f, 0.3f}, {0.4f, 0.5f, 0.6f}, {0.7f, 0.8f, 0.9f}};
    cardSaved.cornerPeek = false;
    const auto cardFile = std::filesystem::temp_directory_path() /
                          ("waifu-card-check-" + std::to_string(GetCurrentProcessId()) + ".cfg");
    cardSaved.save(cardFile);
    const auto cardLoaded = CornerPeekSettings::load(cardFile);
    std::filesystem::remove(cardFile);
    if (!cardLoaded || *cardLoaded != cardSaved) fail("the card settings did not survive saving");
    if (!loaded || *loaded != saved) fail("the bubble offset or gradient falloff did not survive saving");
    auto expectedBeforeFalloff = saved;
    expectedBeforeFalloff.gradientAlphaFalloff = expectedBeforeFalloff.gradientColorFalloff = 1.0f;
    if (!beforeFalloff || *beforeFalloff != expectedBeforeFalloff)
        fail("a settings file without falloff did not load with a falloff of one");
    auto expectedBeforeOffset = expectedBeforeFalloff;
    expectedBeforeOffset.thoughtBubble.offsetX = expectedBeforeOffset.thoughtBubble.offsetY = 0;
    if (!beforeOffset || *beforeOffset != expectedBeforeOffset)
        fail("an older settings file did not load with the default spot");

    DesktopPresentation presentation;
    presentation.cornerPeek = true;
    presentation.thoughtBubble.enabled = true;
    const auto layout = DesktopOverlay::previewLayout(window, presentation);
    const int size = layout.size, height = layout.size + layout.headroom;
    const auto draw = [&](const ThoughtBubbleSettings& style) {
        std::vector<std::uint8_t> pixels(static_cast<std::size_t>(size) * height * 4);
        for (std::size_t i = 0; i < static_cast<std::size_t>(size) * size * 4; i += 4)
            pixels[i] = pixels[i + 1] = pixels[i + 2] = 100, pixels[i + 3] = 255; // An opaque portrait.
        DesktopOverlay::composeThoughtBubble({size, height, pixels.data()}, size, style, "Thinking through a reply...");
        for (std::size_t i = 0; i < pixels.size(); i += 4)
            if (std::max({pixels[i], pixels[i + 1], pixels[i + 2]}) > pixels[i + 3]) fail("non-premultiplied pixel");
        return pixels;
    };
    // Bottom-up rows, as the overlay stores them.
    const auto at = [&](const std::vector<std::uint8_t>& pixels, int x, int top) {
        return pixels.data() + (static_cast<std::size_t>(height - 1 - top) * size + x) * 4;
    };

    const auto standard = DesktopOverlay::thoughtBubbleBounds(size, height, size, presentation.thoughtBubble);
    const auto first = draw(presentation.thoughtBubble);
    if (!standard || standard->top + standard->height > layout.headroom ||
        std::abs(standard->left * 2 + standard->width - size) > 1)
        fail("the default bubble is not centered above the portrait");
    if (at(first, size / 2, standard->top + standard->height / 2)[3] == 0) fail("the default bubble was not drawn");
    for (std::size_t i = 0; i < static_cast<std::size_t>(size) * size * 4; i += 4)
        if (first[i] != 100 || first[i + 1] != 100 || first[i + 2] != 100 || first[i + 3] != 255)
            fail("the default bubble changed the portrait");

    auto moved = presentation.thoughtBubble;
    moved.offsetX = 60;
    moved.offsetY = -200;
    DesktopOverlay::clampThoughtOffset(moved, size);
    const auto shifted = DesktopOverlay::thoughtBubbleBounds(size, height, size, moved);
    const auto second = draw(moved);
    if (!shifted || shifted->left - standard->left != moved.offsetX || shifted->top - standard->top != -moved.offsetY)
        fail("the moved bubble is not where Studio shows it");
    for (int top = 0; top < layout.headroom; ++top)
        if (at(second, size / 2, top)[3] != 0) fail("a lowered bubble left pixels above the portrait");
    const auto* center = at(second, shifted->left + shifted->width / 2, shifted->top + shifted->height / 2);
    if (center[3] != 255 || (center[0] == 100 && center[1] == 100 && center[2] == 100))
        fail("the lowered bubble was not drawn over the portrait");
    if (at(second, 2, height - 3)[0] != 100) fail("the lowered bubble covered the rest of the portrait");

    auto extreme = presentation.thoughtBubble;
    extreme.offsetX = 10000;
    extreme.offsetY = -10000;
    DesktopOverlay::clampThoughtOffset(extreme, size);
    const auto clamped = DesktopOverlay::thoughtBubbleBounds(size, height, size, extreme);
    if (!clamped || clamped->left + clamped->width > size || clamped->top + clamped->height > height)
        fail("an extreme offset placed the bubble outside the overlay");
    std::cout << "Thought bubble moved by " << moved.offsetX << ", " << moved.offsetY
              << " px and stayed inside the overlay\n";
}

// Checks that quiet and loud microphones fill the meter alike, noise does not, and the wave moves evenly.
void verifyMicrophoneMeter() {
    auto check = [](bool passed, const char* message) {
        if (!passed) throw std::runtime_error(std::string("Microphone meter check: ") + message);
    };
    // Four seconds of syllables with pauses over constant noise, then the tallest column of the last second.
    const auto tallest = [](float speech, float noise) {
        MicrophoneMeter meter;
        float tallest = 0.0f;
        for (int block = 0; block < 125; ++block) {
            meter.add(noise + (block % 10 < 6 ? speech : 0.0f));
            for (int frame = 0; frame < 2; ++frame) meter.advance(0.016f);
            if (block > 94) tallest = std::max(tallest, meter.level(MicrophoneMeter::columns / 2));
        }
        return tallest;
    };
    const float quiet = tallest(0.006f, 0.0004f), loud = tallest(0.12f, 0.002f), noise = tallest(0.0f, 0.001f);
    check(quiet > 0.7f && loud > 0.7f, "speech does not fill the meter");
    check(std::abs(quiet - loud) < 0.15f, "a quiet microphone looks different from a loud one");
    check(noise < 0.1f, "room noise is shown as speech");
    // One peak crossing the meter: no column may jump between two frames of a 144 Hz display.
    MicrophoneMeter meter;
    std::array<float, MicrophoneMeter::columns> before{};
    float largest = 0.0f;
    for (int frame = 0; frame < 200; ++frame) {
        if (frame == 0) meter.add(0.1f);
        if (frame == 14) meter.silence();
        meter.advance(1.0f / 144.0f);
        for (int column = 0; column < MicrophoneMeter::columns; ++column) {
            const float level = meter.level(column);
            largest = std::max(largest, std::abs(level - std::exchange(before[column], level)));
        }
    }
    check(largest > 0.0f && largest < 0.15f, "the wave jumps between frames");
    std::cout << "Microphone meter: quiet " << quiet << ", loud " << loud << ", noise " << noise
              << ", largest step " << largest << '\n';
}

// Checks that the live captions wrap, keep their size limit, and draw letters outside ASCII.
void verifyTranscript() {
    auto fail = [](const char* message) { throw std::runtime_error(std::string("Transcript check: ") + message); };
    const auto draw = [&](std::string_view text) {
        const auto picture = TranscriptOverlay::draw(text, 1.5f);
        for (std::size_t i = 0; i < picture.pixels.size(); i += 4) {
            const auto* pixel = picture.pixels.data() + i;
            if (std::max({pixel[0], pixel[1], pixel[2]}) > pixel[3]) fail("non-premultiplied pixel");
        }
        return picture;
    };
    if (draw("Hello there").lines != 1) fail("a short text did not fit on one line");
    std::string words;
    for (int i = 0; i < 80; ++i) words += "several words ";
    const auto full = draw(words);
    if (full.lines != TranscriptOverlay::maxLines) fail("a long text did not stop at the line limit");
    if (draw(words + "ending").pixels == full.pixels) fail("the newest words are not visible");
    if (draw(std::string(300, 'w')).lines < 2) fail("a word wider than the box did not wrap");
    if (draw("\xC3\xA9t\xC3\xA9").pixels == draw("ete").pixels) fail("accented letters were not drawn");
    std::cout << "Live transcript wrapped to " << full.lines << " lines at " << full.width << 'x' << full.height << " px\n";

    // Messages from the app, read from a file as the voice process writes it. Time is passed in.
    const auto file = std::filesystem::temp_directory_path() /
        ("waifu-transcript-" + std::to_string(GetCurrentProcessId()) + ".txt");
    const auto write = [&](std::string_view content) { std::ofstream(file, std::ios::trunc) << content; };
    write("1 notice\nLeft over\n");
    TranscriptOverlay overlay(file);
    if (overlay.advance(10.0, true)) fail("a message from an earlier run appeared");
    write("2 notice\nHalf writ");
    if (overlay.advance(11.0, false)) fail("a half-written file was shown");
    write("2 notice\nHalf written\n");
    if (!overlay.advance(12.0, false)) fail("a message did not show while turned off");
    write("3 clear\n\n");
    if (!overlay.advance(15.9, false)) fail("clearing removed a message");
    if (overlay.advance(16.1, false)) fail("a message stayed longer than 4 seconds");
    write("4 notice\nAgain\n");
    overlay.advance(20.0, true);
    write("5 live\nWords\n");
    // Words stay longer than a message and hide when turned off.
    if (!overlay.advance(21.0, true) || !overlay.advance(26.0, true)) fail("new words did not replace a message");
    if (overlay.advance(26.1, false)) fail("words showed while turned off");
    write("6 notice\nKept\n");
    overlay.advance(27.0, true);
    write("not a transcript");
    if (!overlay.advance(28.0, true)) fail("a malformed file was not ignored");
    // Her own words, when she can't say them. Studio shows the conversation itself.
    write("7 reply\nFour words from her\n");
    if (overlay.advance(29.0, true, false)) fail("her words showed over Studio");
    write("8 reply\nFour words from her\n");
    if (!overlay.advance(30.0, false, true)) fail("her words did not show on the desktop");
    write("9 clear\n\n");
    if (!overlay.advance(35.9, false, true)) fail("her words left before they could be read");
    if (overlay.advance(36.1, false, true)) fail("her words stayed too long");
    std::filesystem::remove(file);
}
// Checks what opening the app asks for first, in both versions.
void verifyFirstNeed() {
    const auto folder = std::filesystem::temp_directory_path() / ("compAInion need test " + std::to_string(GetCurrentProcessId()));
    struct Remove {
        std::filesystem::path folder;
        ~Remove() { std::error_code ignored; std::filesystem::remove_all(folder, ignored); }
    } remove{folder};
    std::filesystem::create_directories(folder / "characters");
    const auto expect = [&](FirstStartNeed github, FirstStartNeed website, const char* when) {
        for (const bool second : {false, true})
            if (firstStartNeed(folder / "first.cfg", folder / "characters", folder / "voice", second) != (second ? website : github))
                throw std::runtime_error(std::string("Wrong first window ") + when + (second ? " on the website's version" : " on GitHub's version"));
    };
    expect(FirstStartNeed::Setup, FirstStartNeed::Setup, "on a new computer");
    FirstStartProgress progress;
    progress.done = true;
    progress.save(folder / "first.cfg");
    const auto token = folder / "voice" / "account.key";
    if (std::ranges::none_of(keyInfo, [](const KeyInfo& key) { return key.required && keyFromEnvironment(key); })) {
        expect(FirstStartNeed::KeysMissing, FirstStartNeed::SignIn, "without keys or an account");
        saveAccountToken(token, "cpd_test");
        expect(FirstStartNeed::KeysMissing, FirstStartNeed::No, "with an account only");
        std::filesystem::remove(token);
    }
    for (const auto& key : keyInfo) writeSmallFile(folder / "voice" / key.file, "x");
    expect(FirstStartNeed::No, FirstStartNeed::SignIn, "with keys only");
    saveAccountToken(token, "cpd_test");
    expect(FirstStartNeed::No, FirstStartNeed::No, "with both");
}
// Checks the word list, and that the question about a word can be answered with the mouse.
void verifyDictationWords(GLFWwindow* studio) {
    auto check = [](bool passed, const char* message) {
        if (!passed) throw std::runtime_error(std::string("Dictation words check: ") + message);
    };
    const auto directory = fs::temp_directory_path() / ("waifu-words-" + std::to_string(GetCurrentProcessId()));
    fs::create_directories(directory);
    const auto write = [&](const char* name, std::string_view text) { std::ofstream(directory / name) << text; };
    write("dictation-question.txt", "1\told\tolder\n");
    {
        VoiceControls voice(directory);
        voice.setDictationLearning(true);
        double now = 1.0;
        const auto sample = [&] { voice.sampleStatus(now += 1.0); };
        sample();
        check(!voice.dictationQuestion, "a question from an earlier run was asked");
        write("dictation-question.txt", "2\tVersal\tVer");
        sample();
        check(!voice.dictationQuestion, "a half-written question was asked");
        write("dictation-question.txt", "2\tVersal\tVercel\n");
        sample();
        check(voice.dictationQuestion && voice.dictationQuestion->correct == "Vercel", "the question was not read");
        voice.answerDictationQuestion(true);
        sample();
        check(!voice.dictationQuestion, "an answered question was asked again");
        voice.saveDictationWord({" cube\tcuttle ", "kubectl"});
        voice.saveDictationWord({"versal", "Vercel Inc"});
        voice.saveDictationWord({"", "nothing"});
        check(voice.dictationWords.size() == 2 && voice.dictationWords[0].correct == "Vercel Inc", "a word was listed twice");
        voice.saveDictationWord({"Versel", "Vercel"}, 0);
        write("dictation-question.txt", "3\tJon\tJohn\n");
        sample();
        voice.answerDictationQuestion(false);
    }
    VoiceControls again(directory);
    check(again.dictationLearning && again.dictationWords.size() == 2 && again.dictationWords[0].heard == "Versel" &&
          again.dictationWords[1].heard == "cube cuttle", "the words were not saved");
    again.removeDictationWord(0);
    check(again.dictationWords.size() == 1, "a word was not removed");
    std::ifstream declined(directory / "dictation-declined.txt");
    std::string line;
    check(std::getline(declined, line) && line == "Jon\tJohn", "a refused word was not remembered");
    declined.close();
    fs::remove_all(directory);

    const std::string question = "Always write \xE2\x80\x9CVercel\xE2\x80\x9D instead of \xE2\x80\x9CVersal\xE2\x80\x9D?";
    const auto picture = QuestionOverlay::draw(question, 1.0f);
    for (std::size_t i = 0; i < picture.pixels.size(); i += 4) {
        const auto* pixel = picture.pixels.data() + i;
        check(std::max({pixel[0], pixel[1], pixel[2]}) <= pixel[3], "non-premultiplied pixel");
    }
    using Answer = QuestionOverlay::Answer;
    QuestionOverlay overlay;
    double now = 100.0;
    const auto run = [&](double seconds) {
        for (const double end = now + seconds; now < end;)
            if (const auto answer = overlay.update(now += 0.05, question, false, false, studio); answer != Answer::None) return answer;
        return Answer::None;
    };
    check(run(0.2) == Answer::None, "it was answered by itself");
#ifdef __APPLE__
    // The question's place at a scale of one is in points, as clicks are.
    const auto click = [&](float x) { check(mac::clickWindow("compAInion Question", x, 75.0f), "the question did not appear"); };
#else
    const auto window = FindWindowW(L"compAInionQuestion", nullptr);
    check(window != nullptr, "the question did not appear");
    RECT area{};
    GetWindowRect(window, &area);
    const float scale = static_cast<float>(area.right - area.left) / static_cast<float>(QuestionOverlay::draw(question, 1.0f).width);
    const auto click = [&](float x) {
        const auto at = MAKELPARAM(std::lround(x * scale), std::lround(75.0f * scale));
        SendMessageW(window, WM_LBUTTONDOWN, 0, at);
        SendMessageW(window, WM_LBUTTONUP, 0, at);
    };
#endif
    click(350.0f);
    check(run(0.1) == Answer::None, "a click just after it appeared answered it");
    run(0.5);
    click(100.0f);
    check(run(0.1) == Answer::None, "a click beside the buttons answered it");
    click(350.0f);
    check(run(0.1) == Answer::Yes, "Yes did not work");
    click(265.0f);
    check(run(0.1) == Answer::No, "No did not work");
    check(run(20.0) == Answer::Ignored, "it did not go away by itself");
    std::cout << "Dictation words and their question work\n";
}
// Checks when the dictation shortcut starts, keeps and drops a recording, and which shortcuts it accepts.
void verifyDictation() {
    auto check = [](bool passed, const char* message) {
        if (!passed) throw std::runtime_error(std::string("Dictation check: ") + message);
    };
    const auto step = [&](DictationTrigger& trigger, bool down, bool otherKey, bool modifierOnly, bool toggle,
                          double now, DictationEvent expected, const char* message) {
        check(trigger.update(down, otherKey, modifierOnly, toggle, now) == expected, message);
    };
    using enum DictationEvent;
    {
        DictationTrigger hold;
        step(hold, false, false, false, false, -1.0, None, "an idle key did something");
        step(hold, true, false, false, false, 0.0, Start, "Hold did not start");
        step(hold, false, false, false, false, 0.2, Cancel, "a short hold was not cancelled");
        step(hold, true, false, false, false, 1.0, Start, "Hold did not start again");
        step(hold, false, false, false, false, 1.5, Stop, "Hold did not stop on release");
        check(!hold.recording(), "Hold kept recording");
    }
    {
        DictationTrigger toggle;
        step(toggle, false, false, false, true, -1.0, None, "an idle key did something");
        step(toggle, true, false, false, true, 0.0, Start, "Toggle did not start");
        step(toggle, false, false, false, true, 0.1, None, "Toggle stopped on release");
        check(toggle.recording(), "Toggle did not keep recording");
        step(toggle, true, false, false, true, 1.0, Stop, "Toggle did not stop on the next press");
    }
    {
        DictationTrigger chord;
        step(chord, false, false, true, false, -1.0, None, "an idle modifier did something");
        step(chord, true, false, true, false, 0.0, Start, "a lone modifier did not start");
        step(chord, true, true, true, false, 0.5, Cancel, "another key did not cancel a lone modifier");
        step(chord, true, false, true, false, 0.6, None, "it restarted while the modifier was held");
        step(chord, false, true, true, false, 0.7, None, "it restarted while the other key was held");
        step(chord, true, false, true, false, 0.8, None, "it restarted before every key was released");
        step(chord, false, false, true, false, 0.9, None, "releasing after a cancel did something");
        step(chord, true, false, true, false, 1.0, Start, "a lone modifier did not work again");
        step(chord, false, false, true, false, 2.0, Stop, "a lone modifier did not stop");
    }
    {
        // Dictating with a tapped Right Ctrl, then copying something with it, must not paste.
        DictationTrigger chord;
        step(chord, false, false, true, true, -1.0, None, "an idle modifier did something");
        step(chord, true, false, true, true, 0.0, Start, "a toggled modifier did not start");
        step(chord, false, false, true, true, 0.1, None, "a toggled modifier stopped on release");
        step(chord, false, true, true, true, 0.5, None, "typing stopped a toggled recording");
        step(chord, false, false, true, true, 0.6, None, "typing stopped a toggled recording");
        check(!chord.stopping(), "a modifier was seen stopping before it was pressed");
        step(chord, true, false, true, true, 1.0, None, "a modifier stopped before it was known to be alone");
        check(chord.stopping(), "the press that may stop a toggled recording was not reported");
        step(chord, true, true, true, true, 1.1, None, "a shortcut of the other app stopped a toggled recording");
        step(chord, false, false, true, true, 1.2, None, "a shortcut of the other app stopped a toggled recording");
        step(chord, true, false, true, true, 2.0, None, "a modifier stopped before it was released");
        step(chord, false, false, true, true, 2.1, Stop, "a toggled modifier did not stop");
    }
    for (const bool toggle : {false, true}) {
        DictationTrigger held;
        step(held, true, false, false, toggle, 0.0, None, "a key already held started a recording");
        check(!held.recording(), "a key already held started a recording");
    }
    const auto valid = [](int key, int modifiers = 0) { return validDictationShortcut(Shortcut{key, modifiers}); };
    check(valid(GLFW_KEY_UNKNOWN) && valid(GLFW_KEY_RIGHT_CONTROL) && valid(GLFW_KEY_F8) &&
              valid(GLFW_KEY_D, GLFW_MOD_CONTROL | GLFW_MOD_ALT) && valid(GLFW_KEY_PAUSE) &&
              valid(GLFW_KEY_V, GLFW_MOD_CONTROL | GLFW_MOD_ALT),
          "a usable shortcut was rejected");
    check(!valid(GLFW_KEY_D) && !valid(GLFW_KEY_D, GLFW_MOD_SHIFT) && !valid(GLFW_KEY_SPACE) && !valid(GLFW_KEY_ENTER),
          "a typing key was accepted");
    check(!valid(GLFW_KEY_V, GLFW_MOD_CONTROL), "the paste shortcut was accepted");
    std::cout << "Dictation shortcut rules hold\n";
}

} // namespace
#endif

void verifyRendering(GLFWwindow* window, Renderer& renderer, Avatar& avatar, const Camera& camera,
                     RenderSettings settings, bool live) {
    int width{}, height{};
    glfwGetFramebufferSize(window, &width, &height);
    if (width <= 0 || height <= 0) throw std::runtime_error("Smoke test has no framebuffer");
    const auto pixels = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);

    if (avatar.clipCount()) avatar.pose(0, 0.0f);
    if (live) {
        std::vector<std::uint8_t> first(pixels * 4), second(pixels * 4);
        drawLiveFrame(renderer, avatar, camera, settings, width, height, first.data());
        std::size_t clearPixels = 0, modelPixels = 0;
        for (std::size_t i = 0; i < first.size(); i += 4) {
            const auto alpha = first[i + 3];
            if (alpha == 0) ++clearPixels;
            if (alpha == 255) ++modelPixels;
            if (std::max({first[i], first[i + 1], first[i + 2]}) > alpha) {
                throw std::runtime_error("Live smoke test found a non-premultiplied overlay pixel");
            }
        }
        if (clearPixels < pixels / 2 || modelPixels == 0 || first[3] != 0) {
            throw std::runtime_error("Live smoke test did not render a model over a transparent background");
        }
        if (avatar.clipCount()) {
            avatar.pose(0, avatar.clipDuration(0) * 0.37f);
            drawLiveFrame(renderer, avatar, camera, settings, width, height, second.data());
            if (first == second) throw std::runtime_error("Live smoke test animation did not change pixels");
        }
#if defined(_WIN32) || defined(__APPLE__)
        const DesktopPresentation presentation;
        Camera portrait;
        portrait.frameCornerPortrait(avatar.bounds(), presentation);
        constexpr int size = 440;
        std::vector<std::uint8_t> bubble(size * size * 4);
        drawCornerPeekFrame(renderer, avatar, portrait, settings, {size, size, bubble.data()}, presentation);
        std::size_t haloPixels = 0, portraitPixels = 0;
        for (std::size_t i = 0; i < bubble.size(); i += 4) {
            const auto alpha = bubble[i + 3];
            if (alpha > 0 && alpha < 150) ++haloPixels;
            if (alpha == 255) ++portraitPixels;
            if (std::max({bubble[i], bubble[i + 1], bubble[i + 2]}) > alpha) {
                throw std::runtime_error("Corner Peek smoke test found a non-premultiplied pixel");
            }
        }
        if (bubble[3] != 0 || bubble[bubble.size() - 1] != 0 ||
            haloPixels < size * size / 10 || portraitPixels < size * size / 20) {
            throw std::runtime_error("Corner Peek smoke test did not render a portrait over a fading gradient");
        }
        std::cout << "Corner Peek rendered " << portraitPixels << " opaque portrait pixels and " << haloPixels
                  << " partially transparent pixels\n";
        {
            DesktopPresentation cardPresentation;
            cardPresentation.card.enabled = true;
            const int cardSize = cardPresentation.card.size + 2 * DesktopOverlay::cardMargin(cardPresentation.card);
            std::vector<std::uint8_t> card(static_cast<std::size_t>(cardSize) * cardSize * 4);
            drawCardFrame(renderer, avatar, portrait, settings, {cardSize, cardSize, card.data()}, cardPresentation);
            std::size_t solid = 0;
            for (std::size_t i = 0; i < card.size(); i += 4) {
                if (card[i + 3] == 255) ++solid;
                if (std::max({card[i], card[i + 1], card[i + 2]}) > card[i + 3])
                    throw std::runtime_error("Card smoke test found a non-premultiplied pixel");
            }
            const auto centre = card.data() + (static_cast<std::size_t>(cardSize / 2) * cardSize + cardSize / 2) * 4;
            if (card[3] != 0 || centre[3] != 255 || solid < static_cast<std::size_t>(cardSize) * cardSize / 2)
                throw std::runtime_error("Card smoke test did not draw an opaque card with clear corners");
            std::cout << "Card rendered " << solid << " opaque pixels\n";
        }
        verifyThoughtBubble(window);
        verifyMicrophoneMeter();
        verifyFirstNeed();
        verifyTranscript();
        verifyDictation();
        verifyDictationWords(window);
#endif
        if (glGetError() != GL_NO_ERROR) throw std::runtime_error("Live smoke test failed with an OpenGL error");
        std::cout << "Live overlay rendered " << modelPixels << " opaque model pixels and " << clearPixels
                  << " transparent pixels\n";
        return;
    }
    drawFrame(window, renderer, avatar, camera, settings);
    // Isolate the avatar for the pixel check even when the configured floor covers the frame.
    settings.floor.enabled = false;
    drawFrame(window, renderer, avatar, camera, settings);
    std::vector<std::uint8_t> first(pixels * 4), second(pixels * 4);
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, first.data());
    std::size_t drawnPixels = 0;
    for (std::size_t i = 0; i < first.size(); i += 4) {
        // Compare against the clear color in the lower left corner.
        if (!std::equal(first.begin() + i, first.begin() + i + 4, first.begin())) ++drawnPixels;
    }
    if (!drawnPixels) throw std::runtime_error("Smoke test rendered only the background");
    bool changed = false;
    if (avatar.clipCount()) {
        avatar.pose(0, avatar.clipDuration(0) * 0.37f);
        drawFrame(window, renderer, avatar, camera, settings);
        glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, second.data());
        changed = first != second;
    }
    if (const auto error = glGetError(); error != GL_NO_ERROR) {
        throw std::runtime_error("Smoke test OpenGL error " + std::to_string(error));
    }
    std::cout << "Rendered " << drawnPixels << " model pixels";
    if (avatar.clipCount()) std::cout << ", first clip changed pixels: " << (changed ? "yes" : "no");
    std::cout << "\nMSAA " << renderer.actualSamples() << " / " << settings.aa.msaa
              << " requested, shadow map " << renderer.actualShadowResolution() << " px\n";

    if (avatar.hasSpeechMorphs()) {
        avatar.pose(0, 0.0f);
        drawFrame(window, renderer, avatar, camera, settings);
        glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, first.data());
        avatar.setSpeechViseme(0, 0.10f);
        avatar.pose(0, 0.0f);
        drawFrame(window, renderer, avatar, camera, settings);
        glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, second.data());
        if (first == second) throw std::runtime_error("Speech morph did not change model pixels");
        avatar.setSpeechViseme(14, 1.0f);
        avatar.pose(0, 0.0f);
        std::cout << "Speech morph changed model pixels\n";
    }

    if (const auto happy = companionClips(avatar).faces[1]) {
        avatar.pose(0, 0.0f);
        drawFrame(window, renderer, avatar, camera, settings);
        glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, first.data());
        for (int step = 0; step < 20; ++step) avatar.setEmotion(happy, 0.05f);
        avatar.pose(0, 0.0f);
        drawFrame(window, renderer, avatar, camera, settings);
        glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, second.data());
        if (first == second) throw std::runtime_error("Companion emotion layer did not change model pixels");
        for (int step = 0; step < 20; ++step) avatar.setEmotion(std::nullopt, 0.05f);
        avatar.pose(0, 0.0f);
        std::cout << "Companion facial animation changed model pixels over the idle clip\n";
    }

    // Every workspace, as Studio draws it.
    TuningPanel panel(window);
    studio::app.uncovered = studio::app.opened = true;
    ui::still = true;
    auto view = RenderView::Final;
    std::size_t clip = 0;
    float time = 0.0f;
    bool paused = true, looping = true;
    const std::string model = "Smoke test";
    AnimationRoles roles;
    std::set<std::vector<std::uint8_t>> pictures;
    const auto drawStudio = [&] {
        for (int frame = 0; frame < 4; ++frame) { // Panels settle over a few frames.
            panel.beginFrame();
            panel.setFrame(settings, view, renderer, avatar, clip, nullptr, model, &roles);
            panel.drawInterface(clip, time, paused, looping);
            studio::stage.draw({renderer, avatar, settings, view, studio::app.backdrop, false, true}, width, height);
            panel.render();
        }
        glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, first.data());
        return pictures.insert(first).second;
    };
    for (std::size_t index = 0; index < studio::workspaceNames.size(); ++index) {
        studio::app.workspace = static_cast<studio::Workspace>(index);
        if (!drawStudio()) throw std::runtime_error("Studio did not draw its " + studio::workspaceNames[index] + " workspace");
    }
    panel.toggle();
    if (!drawStudio()) throw std::runtime_error("Hiding Studio's panels changed nothing");
    if (glGetError() != GL_NO_ERROR) throw std::runtime_error("Studio smoke test failed with an OpenGL error");
    std::cout << "Studio drew all " << studio::workspaceNames.size() << " workspaces\n";
}

} // namespace waifu
