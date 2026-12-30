#include "core/ChatDraft.h"

#include "sim/Chat.h"

#include <cctype>
#include <string_view>

namespace Chat
{
namespace
{

enum class Kind
{
    Local,
    Whisper,
    Reply,
    Corporation,
    Command,
    Unknown
};

struct Line
{
    Kind             kind;
    std::string_view to;
    std::string_view body;
};

constexpr std::string_view SPACE = " \t\r\n";

// Consume one separator after the word. Keep any further spaces in the body while
// editing, including the space after the last word of a half-written line.
std::string_view TakeWord(std::string_view& text)
{
    const size_t start = text.find_first_not_of(SPACE);
    if (start == std::string_view::npos)
    {
        text = {};
        return {};
    }
    const size_t end = text.find_first_of(SPACE, start);
    const auto   word = text.substr(start, end - start);
    text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
    return word;
}

Line Parse(std::string_view input)
{
    std::string_view rest = input;
    const auto       first = TakeWord(rest);
    if (first.empty() || first.front() != '/')
        return { Kind::Local, {}, input };
    std::string verb(first);
    for (char& c : verb)
        c = (char)std::tolower((unsigned char)c);
    if (verb == "/w" || verb == "/msg" || verb == "/tell")
    {
        const auto pilot = TakeWord(rest);
        return { Kind::Whisper, pilot, rest };
    }
    if (verb == "/r")
        return { Kind::Reply, {}, rest };
    if (verb == "/c")
        return { Kind::Corporation, {}, rest };
    if (verb == "/corp")
        return { Kind::Command, {}, rest };
    return { Kind::Unknown, {}, {} };
}

std::string_view Trim(std::string_view text)
{
    const size_t start = text.find_first_not_of(SPACE);
    if (start == std::string_view::npos)
        return {};
    return text.substr(start, text.find_last_not_of(SPACE) - start + 1);
}

}  // namespace

void Draft::Update(const std::string& lastSender)
{
    if (Parse(input).kind != Kind::Reply)
        replyTo_.reset();
    else if (!replyTo_)
        replyTo_ = lastSender;
}

bool Draft::Whisper(const std::string& pilot)
{
    const Line line = Parse(input);
    if (pilot.empty() || pilot.find_first_of(SPACE) != std::string::npos ||
        line.kind == Kind::Command || line.kind == Kind::Unknown)
        return false;
    std::string next = "/w " + pilot + " ";
    next += line.body;
    if (CountChars(next) > MAX_CHARS)
        return false;
    input.swap(next);
    replyTo_.reset();
    return true;
}

Prepared Draft::Prepare(bool inCorp) const
{
    const Line line = Parse(input);
    const auto body = Trim(line.body);
    Prepared   result;
    switch (line.kind)
    {
        case Kind::Local: break;
        case Kind::Whisper:
            result.say.to = line.to;
            if (line.to.empty() || body.empty())
                result.error = "To talk to one pilot: /w <pilot> <text>";
            break;
        case Kind::Reply:
            if (!replyTo_ || replyTo_->empty())
                result.error = "Nobody has written to you to answer";
            else
                result.say.to = *replyTo_;
            break;
        case Kind::Corporation:
            result.say.channel = CORP;
            if (!inCorp)
                result.error = "You are in no corporation to talk to";
            break;
        case Kind::Command:
            result.command = true;
            result.rest = body;
            return result;
        case Kind::Unknown:
            result.error = "Unknown command. Use /w <pilot> <text>, /r <text>, /c <text> or /corp.";
            return result;
    }
    if (result.error.empty())
    {
        if (Sanitize(body).empty())
            result.error = "Type a message";
        else
            result.say.text = body;
    }
    return result;
}

}  // namespace Chat
