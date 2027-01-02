// Checks how the app connects to an account. tools/test_account.py runs it, with a server on this computer in the
// real one's place:
//   python tools/run_tests.py account
//
//   account_test rules <folder>            the server's answers, and how the token is kept
//   account_test run <file> <step>...      what the app does. Prints every change
#include "account.hpp"
#include "files.hpp"

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include <chrono>
#include <cstdio>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using waifu::Account;

namespace {

int failures = 0;
void check(bool good, const char* what) {
    if (good) return;
    ++failures;
    std::printf("FAILED: %s\n", what);
}

void answers() {
    const std::string good = R"({"plan_id":"free","voice_seconds":1200,"voice_seconds_used":60,"replies":100,"replies_used":7,"max_devices":2,"resets_at":"2027-01-22T10:11:12.345+00:00"})";
    check(waifu::readAccountPlan(good) == waifu::AccountPlan{"free", 1200, 60, 100, 7, 1800612672}, "a plan is read");
    const auto with = [&](const std::string& from, const std::string& to) {
        auto text = good;
        text.replace(text.find(from), from.size(), to);
        return waifu::readAccountPlan(text);
    };
    check(!with("\"free\"", "null") && !with("\"free\"", "\"\"") && !with("\"free\"", "\"a b\""), "a plan has a name");
    check(!with("1200", "-1200") && !with("1200", "1.5") && !with("1200", "\"1200\"") && !with("1200", "99999999999"), "amounts are whole numbers");
    check(!with("2027-01-22T", "soon") && !with("\"2027-01-22T10:11:12.345+00:00\"", "null"), "the month has an end");
    for (const char* wrong : {"", "{}", "[]", "null", "<html>", "{\"error\":\"signed_out\"}"}) check(!waifu::readAccountPlan(wrong), "an answer that isn't a plan");
    check(!waifu::readAccountPlan(good + "x"), "a damaged answer");
    check(waifu::jsonText("a\"b\\c\nd") == R"("a\"b\\cd")", "a PC's name can't break out of its quotes");
    check(Account::pageFor("KMPT4827") == "https://compainion.cc/connect?code=KMPT4827", "the page to approve on");
}

void tokens(const fs::path& folder) {
    const auto file = folder / "new folder" / "account.key";
    const std::string token = "cpd_" + std::string(64, 'a');
    check(waifu::loadAccountToken(file).empty(), "no file, no token");
    waifu::saveAccountToken(file, token);
    check(waifu::loadAccountToken(file) == token, "what was saved is loaded");
    auto kept = waifu::readFile(file);
    check(std::string(kept.begin(), kept.end()).find("cpd_") == std::string::npos, "the file doesn't show the token");
    kept[kept.size() / 2] ^= 1;
    std::ofstream(file, std::ios::binary).write(kept.data(), static_cast<std::streamsize>(kept.size()));
    check(waifu::loadAccountToken(file).empty(), "a changed file is no token");
    std::ofstream(file, std::ios::binary) << token;
    check(waifu::loadAccountToken(file).empty(), "a token that isn't encrypted isn't used");
    waifu::saveAccountToken(file, "two words\r\nX: y");
    check(waifu::loadAccountToken(file).empty(), "a token can't add lines to a request");
}

int run(int count, wchar_t** steps) {
    using namespace std::chrono_literals;
    Account account;
    std::string said;
    const auto look = [&] {
        static constexpr const char* stages[]{"off", "out", "starting", "waiting", "connected"};
        static constexpr const char* problems[]{"", " offline", " busy", " expired", " removed", " unsaved", " listed"};
        const auto status = account.status();
        std::string now = stages[static_cast<int>(status.stage)];
        if (!status.code.empty()) now += " " + status.code;
        if (status.plan) now += " " + status.plan->id + " " + std::to_string(status.plan->repliesUsed);
        now += problems[static_cast<int>(status.problem)];
        if (now != said) std::printf("%s\n", (said = now).c_str());
        if (const auto page = account.takePage()) std::printf("page %s\n", page->c_str());
        std::fflush(stdout);
    };
    for (int i = 1; i < count; ++i) {
        const std::wstring step = steps[i];
        if (step == L"open") account.start(steps[0], "0.11.0", 0);
        else if (step == L"open-later") account.start(steps[0], "0.11.0", 3600);
        else if (step == L"connect") account.connect();
        else if (step == L"cancel") account.cancel();
        else if (step == L"refresh") account.refresh();
        else if (step == L"sign-out") account.signOut();
        else if (step.starts_with(L"for:")) { // Until it says so.
            const auto wanted = waifu::utf8(step.substr(4));
            const auto until = std::chrono::steady_clock::now() + 15s;
            do look();
            while (said != wanted && (std::this_thread::sleep_for(2ms), std::chrono::steady_clock::now() < until));
            if (said != wanted) return std::printf("never said %s\n", wanted.c_str()), 1;
        } else if (step.starts_with(L"wait:")) {
            const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::stoi(step.substr(5)));
            while (std::chrono::steady_clock::now() < end) look(), std::this_thread::sleep_for(2ms);
        } else if (step == L"stop") {
            const auto began = std::chrono::steady_clock::now();
            account.stop();
            std::printf("stopped in %lld ms\n", static_cast<long long>((std::chrono::steady_clock::now() - began) / 1ms));
        } else return std::printf("unknown step\n"), 1;
    }
    return 0;
}

} // namespace

int wmain(int count, wchar_t** arguments) {
    const std::wstring mode = count > 2 ? arguments[1] : L"";
    if (mode == L"run") return run(count - 2, arguments + 2);
    if (mode != L"rules") return std::printf("See the top of tests/account_test.cpp\n"), 2;
    answers();
    tokens(arguments[2]);
    if (!failures) std::printf("All good\n");
    return failures != 0;
}

#ifndef _WIN32
// The arguments the way Windows gives them.
int main(int count, char** arguments) {
    std::vector<std::wstring> kept;
    for (int i = 0; i < count; ++i) kept.push_back(fs::path(arguments[i]).wstring());
    std::vector<wchar_t*> wide;
    for (auto& argument : kept) wide.push_back(argument.data());
    return wmain(count, wide.data());
}
#endif
