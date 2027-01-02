#include "system_secret.hpp"

#import <Foundation/Foundation.h>
#include <CommonCrypto/CommonCrypto.h>
#include <stdlib.h>

namespace waifu::mac {

namespace {
constexpr std::string_view mark = "cpk1"; // What the file starts with, so a later format can be told apart.
constexpr NSString* service = @"compAInion account";

// Through Apple's own tool. A keychain item belongs to the program that made it, and every build of compAInion is
// another program to macOS, so asking for it directly would open a password window after each update.
std::string security(NSArray<NSString*>* arguments, NSString* input) {
    @autoreleasepool {
        NSTask* task = [NSTask new];
        task.executableURL = [NSURL fileURLWithPath:@"/usr/bin/security"];
        task.arguments = arguments;
        NSPipe *in = [NSPipe pipe], *out = [NSPipe pipe];
        task.standardInput = in;
        task.standardOutput = out;
        task.standardError = NSFileHandle.fileHandleWithNullDevice;
        if (![task launchAndReturnError:nil]) return {};
        if (input) [in.fileHandleForWriting writeData:[input dataUsingEncoding:NSUTF8StringEncoding] error:nil];
        [in.fileHandleForWriting closeAndReturnError:nil];
        NSData* said = [out.fileHandleForReading readDataToEndOfFileAndReturnError:nil];
        [task waitUntilExit];
        if (task.terminationStatus != 0 || !said) return {};
        return {static_cast<const char*>(said.bytes), said.length};
    }
}
std::string hexOf(const unsigned char* bytes, std::size_t count) {
    std::string text;
    for (std::size_t i = 0; i < count; ++i) {
        text += "0123456789abcdef"[bytes[i] >> 4];
        text += "0123456789abcdef"[bytes[i] & 15];
    }
    return text;
}
std::string keyFrom(std::string_view hex) {
    while (!hex.empty() && hex.back() == '\n') hex.remove_suffix(1);
    if (hex.size() != 64 || hex.find_first_not_of("0123456789abcdef") != std::string_view::npos) return {};
    std::string key;
    const auto digit = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
    for (std::size_t i = 0; i < hex.size(); i += 2) key += static_cast<char>(digit(hex[i]) << 4 | digit(hex[i + 1]));
    return key;
}
std::string mac(std::string_view key, std::string_view text) {
    std::string out(CC_SHA256_DIGEST_LENGTH, '\0');
    CCHmac(kCCHmacAlgSHA256, key.data(), key.size(), text.data(), text.size(), out.data());
    return out;
}
} // namespace

std::string keychainKey(bool create) {
    NSArray* find = @[@"find-generic-password", @"-s", service, @"-a", NSUserName(), @"-w"];
    if (auto key = keyFrom(security(find, nil)); !key.empty() || !create) return key;
    unsigned char fresh[32];
    arc4random_buf(fresh, sizeof(fresh));
    // Typed into the tool rather than given as an argument, which other programs could see.
    NSString* add = [NSString stringWithFormat:@"add-generic-password -U -s \"%@\" -a \"%@\" -w %s\n", service, NSUserName(), hexOf(fresh, sizeof(fresh)).c_str()];
    security(@[@"-i"], add);
    return keyFrom(security(find, nil)); // What is really there now.
}

// The mark, 16 random bytes, the encrypted text, and a checksum of all of it that needs the key.
std::string seal(std::string_view secret, std::string_view key) {
    if (key.size() != 32) return {};
    const auto encryptKey = mac(key, "encrypt"), checkKey = mac(key, "check");
    std::string sealed(mark);
    unsigned char start[kCCBlockSizeAES128];
    arc4random_buf(start, sizeof(start));
    sealed.append(reinterpret_cast<const char*>(start), sizeof(start));
    std::string body(secret.size() + kCCBlockSizeAES128, '\0');
    std::size_t written = 0;
    if (CCCrypt(kCCEncrypt, kCCAlgorithmAES, kCCOptionPKCS7Padding, encryptKey.data(), encryptKey.size(), start,
                secret.data(), secret.size(), body.data(), body.size(), &written) != kCCSuccess) return {};
    body.resize(written);
    sealed += body;
    return sealed + mac(checkKey, sealed);
}
std::optional<std::string> unseal(std::string_view sealed, std::string_view key) {
    constexpr std::size_t before = mark.size() + kCCBlockSizeAES128;
    if (key.size() != 32 || !sealed.starts_with(mark) || sealed.size() < before + CC_SHA256_DIGEST_LENGTH) return std::nullopt;
    const auto encryptKey = mac(key, "encrypt"), checkKey = mac(key, "check");
    const auto body = sealed.substr(0, sealed.size() - CC_SHA256_DIGEST_LENGTH);
    if (timingsafe_bcmp(mac(checkKey, body).data(), sealed.data() + body.size(), CC_SHA256_DIGEST_LENGTH) != 0) return std::nullopt;
    std::string secret(body.size(), '\0');
    std::size_t written = 0;
    if (CCCrypt(kCCDecrypt, kCCAlgorithmAES, kCCOptionPKCS7Padding, encryptKey.data(), encryptKey.size(), body.data() + mark.size(),
                body.data() + before, body.size() - before, secret.data(), secret.size(), &written) != kCCSuccess) return std::nullopt;
    secret.resize(written);
    return secret;
}

} // namespace waifu::mac
