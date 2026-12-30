#pragma once

#include "sim/Protocol.h"

#include <optional>
#include <string>

namespace Chat
{

// A local error leaves the editor intact. The UI can still show say.to or say.channel
// while the message is incomplete. Only /corp goes to the command handler.
struct Prepared
{
    Proto::ChatSay say;
    std::string    error;
    bool           command = false;
    std::string    rest;  // /corp arguments, including an empty argument list
};

struct Draft
{
    std::string input;

    // Call after editing, including clearing a sent line. A new incoming whisper must
    // never change the recipient of a reply already being written.
    void Update(const std::string& lastSender);
    // Replace the address and keep the body. On failure the draft is untouched.
    bool     Whisper(const std::string& pilot);
    Prepared Prepare(bool inCorp) const;

private:
    // Disengaged outside /r. An engaged empty name means there was nobody to answer.
    std::optional<std::string> replyTo_;
};

}  // namespace Chat
