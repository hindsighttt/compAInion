#pragma once

// An answer from the internet that is read piece by piece and can be given up on from another thread, which is what
// updates and the account need. Everything else uses fetch() in system.hpp.

#include "system.hpp"

#include <memory>
#include <string>
#include <string_view>

namespace waifu::mac {

class HttpStream {
public:
    static std::shared_ptr<HttpStream> open(const HttpRequest& request); // Returns at once.
    ~HttpStream();
    HttpStream(const HttpStream&) = delete;
    HttpStream& operator=(const HttpStream&) = delete;

    int status(); // Waits for the start of the answer. 0 when there is none.
    [[nodiscard]] std::string header(std::string_view name) const; // After status(). Empty when it wasn't sent.
    // Waits for the next piece. True with an empty piece at the end, false when the answer was cut off.
    bool read(std::string& piece);
    void cancel(); // From any thread: ends whatever is waiting.
    [[nodiscard]] std::string error() const;

private:
    struct Impl;
    explicit HttpStream(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

} // namespace waifu::mac
