#pragma once

#include <string>
#include <vector>

namespace studio {

enum class Voice { Ready, Listening, Transcribing, Thinking, Asking, Speaking };
struct Message {
    int id = 0;
    bool hers = false;
    std::string text = {};
    std::vector<std::string> steps = {}; // What she did on the way.
    bool done = true;
    bool sending = false; // Typed here, and voice chat hasn't picked it up yet.
};
struct Conversation {
    Voice voice = Voice::Ready;
    std::vector<Message> messages;
    std::string thought;
};
extern Conversation talk;

} // namespace studio
