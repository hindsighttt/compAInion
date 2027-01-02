// Characters as files: exporting the open one, and adding one that is dropped on the window.

#include "app.hpp"
#include "capture.hpp"
#include "modal.hpp"

#include "files.hpp"

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>
#else
#include "mac/system.hpp"
#endif

namespace waifu {

using namespace studio;

namespace {

constexpr ui::Type relaxed{ui::Face::Regular, 14, 22.75f};

struct Stopped : std::runtime_error {
    Stopped() : std::runtime_error("Stopped") {}
};

void begin(std::string name, std::filesystem::path file, std::function<std::string(const FileProgress&)> work) {
    app.transfer = std::make_unique<Transfer>();
    auto* transfer = app.transfer.get();
    transfer->name = std::move(name);
    transfer->file = std::move(file);
    app.dialog = Dialog::Transfer;
    transfer->work = std::async(std::launch::async, [transfer, work = std::move(work)] {
        return work([transfer](float progress) {
            if (transfer->stop) throw Stopped();
            transfer->progress = progress;
        });
    });
}

void forgetOffer() {
    std::error_code ignored;
    if (!app.offeredPicture.empty()) std::filesystem::remove(app.offeredPicture, ignored);
    app.offeredPicture.clear();
    app.offered.reset();
}

// Her name without what Windows doesn't allow in a file's.
std::wstring fileName(const std::string& name) {
    std::wstring out = pathFromUtf8(name).wstring();
    std::ranges::replace_if(out, [](wchar_t c) { return c < 32 || std::wstring_view(L"<>:\"/\\|?*").find(c) != std::wstring_view::npos; }, L'_');
    while (!out.empty() && (out.back() == L'.' || out.back() == L' ')) out.pop_back();
    return out.empty() ? L"Character" : out;
}

} // namespace

// ----- Export --------------------------------------------------------------------------------------
void StudioUi::askExport(TuningPanel& t) {
    if (t.activeCharacter_.empty()) {
        t.status_ = "Save this model as a character first, then export her.";
        return;
    }
    if (app.transfer) return;
    ensurePersonality(t);
    if (lookChanged(*t.frame_.settings) || personalityEdited(t) || app.characterChanged) app.dialog = Dialog::ExportUnsaved;
    else chooseExport(t);
}
void StudioUi::chooseExport(TuningPanel& t) {
    app.dialog = Dialog::None;
    const std::string name = characterName(t);
    std::filesystem::path file;
    if (capturing()) file = app.scriptedFile;
    else {
#ifdef __APPLE__
        file = waifu::mac::chooseSaveFile("Export character", utf8(std::filesystem::path(fileName(name) + L".companion")), "companion").value_or(file);
#else
        wchar_t chosen[4096]{};
        const std::wstring start = fileName(name) + L".companion";
        start.copy(chosen, std::size(chosen) - 1);
        OPENFILENAMEW dialog{};
        dialog.lStructSize = sizeof(dialog);
        dialog.hwndOwner = GetActiveWindow();
        dialog.lpstrFilter = L"compAInion character (*.companion)\0*.companion\0";
        dialog.lpstrFile = chosen;
        dialog.nMaxFile = static_cast<DWORD>(std::size(chosen));
        dialog.lpstrTitle = L"Export character";
        dialog.lpstrDefExt = L"companion";
        dialog.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER | OFN_HIDEREADONLY;
        if (GetSaveFileNameW(&dialog)) file = chosen;
#endif
    }
    if (!file.empty()) t.characterRequest_ = CharacterRequest{CharacterAction::Export, t.activeCharacter_, name, {}, file};
}
void StudioUi::startExport(const CharacterLibrary& library, const std::string& id, const std::string& name, const std::filesystem::path& file) {
    begin(name, file, [library, id, file](const FileProgress& progress) {
        exportCharacter(library, id, file, progress);
        return std::string{};
    });
}

// ----- Import --------------------------------------------------------------------------------------
void StudioUi::offerCharacter(TuningPanel& t, const std::filesystem::path& file) {
    if (app.transfer) {
        t.status_ = "Wait until " + app.transfer->name + " is done, then drop the file again.";
        return;
    }
    forgetOffer();
    try {
        app.offered = readCharacterFile(file);
        if (!app.offered->headshot.empty()) {
            app.offeredPicture = std::filesystem::temp_directory_path() / ("compainion-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".png");
            replaceFile(app.offeredPicture, "Could not show her picture.", [&](std::ostream& out) { out << app.offered->headshot; }, std::ios::binary);
        }
        SettingsUi::close(t);
        app.dialog = Dialog::ImportCharacter;
    } catch (const std::exception& error) {
        forgetOffer();
        t.status_ = error.what();
    }
}
void StudioUi::startImport(const CharacterLibrary& library) {
    if (!app.offered || app.transfer) return;
    const auto character = *app.offered;
    begin(character.profile.entry.name, {}, [library, character](const FileProgress& progress) { return importCharacter(character, library, progress).id; });
}
std::optional<std::string> StudioUi::takeImported(TuningPanel& t) {
    if (!app.transfer) return std::nullopt;
    if (app.dialog != Dialog::Transfer) app.transfer->stop = true; // Escape, or something else came up.
    if (app.transfer->work.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return std::nullopt;
    const auto done = std::move(app.transfer);
    if (app.dialog == Dialog::Transfer) app.dialog = Dialog::None;
    try {
        const std::string id = done->work.get();
        if (done->file.empty()) return id;
        t.status_ = "Exported " + done->name + " to " + utf8(done->file.filename());
    } catch (const Stopped&) {
        t.status_ = done->file.empty() ? "Didn't add " + done->name : "Didn't export " + done->name;
    } catch (const std::exception& error) {
        t.status_ = error.what();
    }
    return std::nullopt;
}

// ----- Dialogs -------------------------------------------------------------------------------------
void StudioUi::characterFiles(TuningPanel& t) {
    using namespace ui;
    if (app.exportNext && !t.characterRequest_) { // Her changes were saved in the last frame.
        app.exportNext = false;
        chooseExport(t);
    }

    const std::string about = characterName(t) + " has changes you haven't saved. A file holds her as she was last saved.";
    const float height = paragraph(nullptr, 0, 0, 424, about, relaxed, theme.dim);
    if (Modal m = beginModal("Export with your changes?", app.dialog == Dialog::ExportUnsaved, 480, 28 + 33 + 8 + height + 28 + 40 + 28); m.draw) {
        if (m.dismissed) app.dialog = Dialog::None;
        text(m.list, m.box.x + 28, m.box.y + 28, "Export with your changes?", title22, theme.fg);
        paragraph(m.list, m.box.x + 28, m.box.y + 69, 424, about, relaxed, theme.dim);
        const float y = m.box.b() - 68, save = buttonWidth("Save and export"), leave = buttonWidth("Export last saved"), stay = buttonWidth("Cancel");
        float right = m.box.r() - 28;
        if (button(id("Save and export"), {right - save, y, save, 40}, "Save and export", Tone::Light)) {
            app.dialog = Dialog::None;
            if (personalityEdited(t)) savePersonality(t);
            if (!personalityEdited(t)) { // Otherwise the Character page says why it couldn't be saved.
                saveLook(t);
                app.exportNext = true;
            }
        }
        right -= save + 8;
        if (button(id("Export last saved"), {right - leave, y, leave, 40}, "Export last saved")) chooseExport(t);
        right -= leave + 8;
        if (ghostButton(id("Cancel export"), {right - stay, y, stay, 40}, "Cancel")) app.dialog = Dialog::None;
        endModal(m);
    }

    const bool offered = app.dialog == Dialog::ImportCharacter;
    if (Modal m = beginModal("Add character", offered, 480, 28 + 96 + 24 + 19.5f + 8 + 220 + 16 + 32 + 24 + 40 + 28); m.draw) {
        if (m.dismissed) app.dialog = Dialog::None;
        const float x = m.box.x + 28, w = m.box.w - 56;
        float y = m.box.y + 28;
        if (app.offered) {
            const auto& who = *app.offered;
            const Rect picture{x, y, 96, 96};
            tintFill(m.list, picture, 0, 24);
            if (const auto texture = pictureTexture(app.offeredPicture, 96)) ui::image(m.list, texture, picture, {0, 0}, {1, 1}, 24);
            else initial(m.list, picture, who.profile.entry.name);
            textIn(m.list, {x + 116, y + 18, w - 116, 33}, who.profile.entry.name, title22, theme.fg);
            const std::size_t clips = who.profile.clips.size();
            text(m.list, x + 116, y + 55, clips == 1 ? "1 animation" : std::to_string(clips) + " animations", regular13, theme.dim);
            y += 120;
            text(m.list, x, y, "Personality", regular13, theme.fg);
            y += 27.5f;
            const float below = 16 + 32 + 24 + 40 + 28; // The list gives way in a small window.
            const Rect area{x, y, w, m.box.b() - below - y};
            fill(m.list, area, theme.controlRest, 12);
            const Scroll scroll = beginScroll(id("Offered personality"), area);
            const float end = scroll.y + 16 + paragraph(m.list, area.x + 16, scroll.y + 16, area.w - 32 - scroll.gutter, who.personality, {Face::Regular, 13, 20}, theme.fg);
            endScroll(scroll, end + 16);
            paragraph(m.list, x, area.b() + 16, w, "Her personality steers what she says and does, so only add characters from people you trust.", regular12, theme.dim);
        }
        const float bottom = m.box.b() - 68, add = buttonWidth("Add character"), stay = buttonWidth("Cancel");
        if (ghostButton(id("Cancel import"), {x + w - add - 8 - stay, bottom, stay, 40}, "Cancel")) app.dialog = Dialog::None;
        if (button(id("Add character"), {x + w - add, bottom, add, 40}, "Add character", Tone::Light) && offered)
            t.characterRequest_ = CharacterRequest{CharacterAction::Import, {}, {}, {}, {}};
        endModal(m);
    } else if (!offered && !app.transfer && app.offered) {
        forgetOffer();
    }

    static std::string title; // Kept while it closes.
    static float reached = 0;
    if (app.transfer) {
        title = (app.transfer->file.empty() ? "Adding " : "Exporting ") + app.transfer->name;
        reached = app.transfer->progress;
    }
    if (Modal m = beginModal("Character file", app.dialog == Dialog::Transfer, 400, 28 + 33 + 20 + 6 + 28 + 40 + 28); m.draw) {
        if (m.dismissed && app.transfer) m.dismissed = false; // Only Cancel or Escape stops it, not a stray click.
        const Rect bar{m.box.x + 28, m.box.y + 81, m.box.w - 56, 6};
        textIn(m.list, {bar.x, m.box.y + 28, bar.w, 33}, title, title22, theme.fg);
        fill(m.list, bar, theme.controlRest, 3);
        if (reached > 0) fill(m.list, {bar.x, bar.y, std::max(6.0f, bar.w * reached), bar.h}, theme.a, 3);
        const float stay = buttonWidth("Cancel");
        if (button(id("Stop"), {bar.r() - stay, m.box.b() - 68, stay, 40}, "Cancel") && app.transfer) app.transfer->stop = true;
        endModal(m);
    }
}

} // namespace waifu
