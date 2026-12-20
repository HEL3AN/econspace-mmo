#include "sim/AccessList.h"

#include "core/PathUtil.h"
#include "net/OsRandom.h"
#include "sim/HostRules.h"
#include "sim/SaveFile.h"

#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <system_error>

namespace Host
{
namespace
{

std::string Trim(const std::string& s)
{
    size_t a = 0, b = s.size();
    while (a < b && std::isspace((unsigned char)s[a]))
        a++;
    while (b > a && std::isspace((unsigned char)s[b - 1]))
        b--;
    return s.substr(a, b - a);
}

// One line of either file: the name it is about, typed as it was, and what follows it. A
// line that is blank or only a comment has no name.
void SplitLine(const std::string& raw, std::string& name, std::string& rest)
{
    std::string  line = raw;
    const size_t hash = line.find('#');
    if (hash != std::string::npos)
        line.erase(hash);
    line = Trim(line);
    size_t end = 0;
    while (end < line.size() && !std::isspace((unsigned char)line[end]))
        end++;
    name = line.substr(0, end);
    rest = Trim(line.substr(end));
}

bool ReadText(const std::string& path, std::string& text)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

std::vector<std::string> Lines(const std::string& text)
{
    std::vector<std::string> out;
    std::istringstream       in(text);
    for (std::string line; std::getline(in, line);)
    {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        out.push_back(line);
    }
    return out;
}

// Upper case, so a code typed in lower case still matches; a code is not a secret kept in
// case.
std::string Fold(const std::string& s)
{
    std::string out = s;
    for (char& c : out)
        c = (char)std::toupper((unsigned char)c);
    return out;
}

// Equal, in a time that depends on how long the two are and not on where they differ.
bool ConstantTimeEqual(const std::string& a, const std::string& b)
{
    unsigned     diff = (unsigned)(a.size() ^ b.size());
    const size_t n = a.size() > b.size() ? a.size() : b.size();
    for (size_t i = 0; i < n; i++)
    {
        const unsigned x = i < a.size() ? (unsigned char)a[i] : 0u;
        const unsigned y = i < b.size() ? (unsigned char)b[i] : 0u;
        diff |= x ^ y;
    }
    return diff == 0;
}

constexpr size_t INVITE_MIN = 4;
constexpr size_t INVITE_MAX = 64;

}  // namespace

std::string AccessList::MakeInviteCode()
{
    // 32 characters, so a random byte's low five bits pick one with no bias.
    static const char alphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    unsigned char     raw[INVITE_LENGTH];
    if (!Net::OsRandom(raw, sizeof(raw)))
        return std::string();  // never a weaker code: the caller says it could not make one
    std::string out;
    for (const unsigned char b : raw)
        out.push_back(alphabet[b & 31]);
    return out;
}

AccessList::Invite AccessList::CheckInvite(const std::string& account, const std::string& supplied,
                                           bool isNewAccount) const
{
    if (!isNewAccount || !listRequired_)
        return Invite::NotNeeded;
    const auto line = codes_.find(account);
    if (line == codes_.end())
        return Invite::NotNeeded;
    if (supplied.empty())
        return Invite::Missing;
    return ConstantTimeEqual(Fold(supplied), Fold(line->second)) ? Invite::Ok : Invite::Wrong;
}

std::string AccessList::InviteRefusal(Invite verdict)
{
    if (verdict == Invite::Missing)
        return "This name needs an invite code: ask the server's admin";
    if (verdict == Invite::Wrong)
        return "That invite code is not right for this name";
    return std::string();
}

bool AccessList::ListRequired(bool isPublic, bool open, bool allowlistExists)
{
    if (open)
        return false;
    return isPublic || allowlistExists;
}

void AccessList::Open(const std::string& dir, bool listRequired)
{
    allowPath_ = dir + "allowlist.txt";
    banPath_ = dir + "bans.txt";
    blockPath_ = dir + "names_blocked.txt";
    listRequired_ = listRequired;
    Reload();
}

std::string AccessList::Refusal(const std::string& account) const
{
    const auto ban = bans_.find(account);
    if (ban != bans_.end())
        return ban->second.empty() ? "You are banned from this server"
                                   : "You are banned from this server: " + ban->second;
    if (listRequired_ && allowed_.count(account) == 0)
        return "This server is by invitation and " + account +
               " is not on its list; ask its operator to add you";
    return std::string();
}

AccessList::Stamp AccessList::StampOf(const std::string& path)
{
    namespace fs = std::filesystem;
    Stamp           s;
    std::error_code ec;
    const fs::path  p = PathUtil::ToPath(path);
    if (!fs::exists(p, ec) || ec)
        return s;
    s.exists = true;
    const auto t = fs::last_write_time(p, ec);
    if (!ec)
        s.time = (int64_t)t.time_since_epoch().count();
    const auto size = fs::file_size(p, ec);
    if (!ec)
        s.size = (uint64_t)size;
    return s;
}

void AccessList::Reload()
{
    allowStamp_ = StampOf(allowPath_);
    banStamp_ = StampOf(banPath_);
    blockStamp_ = StampOf(blockPath_);
    allowed_.clear();
    codes_.clear();
    bans_.clear();
    blocked_.clear();
    problems_.clear();

    const auto readFile = [this](const std::string& path, bool isBans)
    {
        std::string text;
        if (!ReadText(path, text))
            return;
        const std::vector<std::string> lines = Lines(text);
        for (size_t i = 0; i < lines.size(); i++)
        {
            std::string typed, rest;
            SplitLine(lines[i], typed, rest);
            if (typed.empty())
                continue;
            const std::string name = CanonicalAccount(typed);
            if (name.empty())
            {
                // Said, not skipped in silence: a misspelt line is a friend who cannot get in.
                problems_.push_back(path + ":" + std::to_string(i + 1) + ": \"" + typed +
                                    "\" is not an account name");
                continue;
            }
            if (isBans)
                bans_[name] = rest;
            else
            {
                allowed_.insert(name);
                // `name code`: the first word after the name; any more is a comment.
                std::string code = rest.substr(0, rest.find_first_of(" \t"));
                if (!code.empty() && code != "-")
                    codes_[name] = code;
                else
                    codes_.erase(name);
            }
        }
    };
    readFile(allowPath_, false);
    readFile(banPath_, true);
    // An entry a line, kept whole: "rival corp" is one entry of two words (#431 N3).
    std::string text;
    if (!blockPath_.empty() && ReadText(blockPath_, text))
        for (std::string line : Lines(text))
        {
            const size_t hash = line.find('#');
            if (hash != std::string::npos)
                line.erase(hash);
            line = Trim(line);
            if (!line.empty())
                blocked_.push_back(line);
        }
    generation_++;
}

bool AccessList::ReloadIfChanged()
{
    if (StampOf(allowPath_) != allowStamp_ || StampOf(banPath_) != banStamp_ ||
        StampOf(blockPath_) != blockStamp_)
    {
        Reload();
        return true;
    }
    return false;
}

bool AccessList::RemoveLines(const std::string& path, const std::string& canonical,
                             std::string& error)
{
    std::string text;
    if (!ReadText(path, text))
        return false;
    std::string out;
    bool        removed = false;
    for (const std::string& line : Lines(text))
    {
        std::string typed, rest;
        SplitLine(line, typed, rest);
        if (!typed.empty() && CanonicalAccount(typed) == canonical)
        {
            removed = true;
            continue;
        }
        out += line;
        out += '\n';
    }
    if (removed && !Save::WriteFileAtomic(path, out, 0))
    {
        error = path + " could not be written";
        return false;
    }
    return removed;
}

bool AccessList::AppendLine(const std::string& path, const std::string& line, std::string& error)
{
    std::string text;
    ReadText(path, text);  // none yet is an empty list
    if (!text.empty() && text.back() != '\n')
        text += '\n';
    text += line;
    text += '\n';
    if (!Save::WriteFileAtomic(path, text, 0))
    {
        error = path + " could not be written";
        return false;
    }
    return true;
}

std::string AccessList::Allow(const std::string& typed, bool& ok)
{
    return Allow(typed, std::string(), ok);
}

std::string AccessList::Allow(const std::string& typed, const std::string& given, bool& ok)
{
    ok = false;
    const std::string name = CanonicalAccount(typed);
    if (name.empty())
        return "\"" + typed + "\" is not an account name";
    if (allowed_.count(name) != 0)
    {
        const auto code = codes_.find(name);
        return name + " is already on the allowlist, " +
               (code == codes_.end() ? std::string("with no invite code")
                                     : "invite code " + code->second);
    }
    // "" is a fresh code, "-" none; anything else is the admin's own.
    std::string code = given;
    if (code.empty())
    {
        code = MakeInviteCode();
        if (code.empty())
            return "the system's random generator failed; no invite code was made";
    }
    else if (code != "-" && (code.size() < INVITE_MIN || code.size() > INVITE_MAX ||
                             code.find('#') != std::string::npos))
        return "an invite code is " + std::to_string(INVITE_MIN) + " to " +
               std::to_string(INVITE_MAX) + " characters, with no spaces and no #";
    const bool  none = code == "-";
    std::string error;
    if (!AppendLine(allowPath_, none ? name : name + " " + code, error))
        return error;
    Reload();
    ok = true;
    std::string said =
        "allowed " + name + (none ? std::string(", no invite code") : ", invite code " + code);
    if (bans_.count(name) != 0)
        said += " (but banned: unban to let them in)";
    else if (!listRequired_)
        said += " (registration is open on this server, so the list is not checked)";
    return said;
}

std::string AccessList::Deny(const std::string& typed, bool& ok)
{
    ok = false;
    const std::string name = CanonicalAccount(typed);
    if (name.empty())
        return "\"" + typed + "\" is not an account name";
    std::string error;
    if (!RemoveLines(allowPath_, name, error))
        return error.empty() ? name + " is not on the allowlist" : error;
    Reload();
    ok = true;
    return name + " removed from " + allowPath_ +
           (listRequired_ ? ""
                          : " (registration is open on this server, so this keeps nobody out)");
}

std::string AccessList::Ban(const std::string& typed, const std::string& reason, bool& ok)
{
    ok = false;
    const std::string name = CanonicalAccount(typed);
    if (name.empty())
        return "\"" + typed + "\" is not an account name";
    // A second ban replaces the first's reason rather than adding a line.
    std::string error;
    RemoveLines(banPath_, name, error);
    if (!error.empty())
        return error;
    // The reason is one line, and a '#' in it would start a comment.
    std::string why = Trim(reason);
    for (char& c : why)
        if (c == '\n' || c == '\r' || c == '#')
            c = ' ';
    if (!AppendLine(banPath_, why.empty() ? name : name + " " + why, error))
        return error;
    Reload();
    ok = true;
    return name + " banned" + (why.empty() ? std::string() : " (" + why + ")");
}

std::string AccessList::Unban(const std::string& typed, bool& ok)
{
    ok = false;
    const std::string name = CanonicalAccount(typed);
    if (name.empty())
        return "\"" + typed + "\" is not an account name";
    std::string error;
    if (!RemoveLines(banPath_, name, error))
        return error.empty() ? name + " is not banned" : error;
    Reload();
    ok = true;
    return name + " unbanned";
}

}  // namespace Host
