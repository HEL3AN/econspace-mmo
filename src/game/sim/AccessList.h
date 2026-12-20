#pragma once

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

// Who may play on this server (#400): an allowlist and bans, as two text files in the
// world's folder beside world.json, so the owner can read and edit them with anything.
//
//   allowlist.txt   one account per line: the only names that may log in, or create an
//                   account. `#` starts a comment. `name` alone lets the name in; `name code`
//                   (an invite code) does too, but a *new* account under that name must
//                   say the code in its Hello, so a name that became known cannot be claimed
//                   by someone else before the person it was meant for logs in. An account
//                   that exists logs in with its secret and is never asked for a code. Anything
//                   after the code is ignored.
//   bans.txt        one account per line, then the reason, which the player is told.
//   names_blocked.txt  one entry per line that no system a pilot names may hold (#431 N3),
//                   on top of the built-in filter: a word (or words), matched as a word of
//                   the name in any case, or `*word`, matched anywhere in it
//                   (Gen::ChosenNameBlocked). `#` starts a comment here too. A moderation
//                   list like the other two, so it lives, and is read again, with them.
//
// Whether the list is checked is decided once, when the server starts: yes if the server is
// reachable from other machines (--public) or allowlist.txt is there, unless --open says
// registration is open. A public server with no list therefore lets nobody in and says so,
// rather than letting anybody in -- the open registration path is the one that sends a
// password-equivalent in clear (#351). Bans are checked either way.
//
// The files are read again when they change on disk, and the console's allow, deny, ban
// and unban edit them line by line, so a comment the owner wrote stays where it was.
namespace Host
{

class AccessList
{
public:
    // Whether a server started this way checks its allowlist; see above.
    static bool ListRequired(bool isPublic, bool open, bool allowlistExists);

    // `dir` is the world's folder, ending in a separator (or empty: the working directory).
    // Reads both files; a missing file is an empty list.
    void Open(const std::string& dir, bool listRequired);

    const std::string& AllowlistPath() const { return allowPath_; }
    const std::string& BansPath() const { return banPath_; }
    const std::string& NamesBlockedPath() const { return blockPath_; }
    bool               ListChecked() const { return listRequired_; }

    // Why the account (already canonical) may not come in -- what its Bye says -- or empty.
    std::string Refusal(const std::string& account) const;

    // Reads the files again if either changed on disk since they were last read. True if
    // they were read. `Reload` reads them regardless.
    bool ReloadIfChanged();
    void Reload();

    // What a Hello's invite code means for `account` (already canonical): a new account whose
    // line has a code must bring it. Compared in constant time, in any letter case.
    enum class Invite
    {
        NotNeeded,  // an existing account, no code on the line, or a list that is not checked
        Ok,         // the code is the line's
        Missing,    // the line has a code and none was sent
        Wrong       // the line has a code and this is not it
    };
    Invite CheckInvite(const std::string& account, const std::string& supplied,
                       bool isNewAccount) const;
    // What a Bye says for `Missing` or `Wrong` (empty for the others).
    static std::string InviteRefusal(Invite verdict);

    // A fresh invite code: kInviteLength characters from an alphabet with no look-alikes
    // (no 0/O/1/I/l), from the operating system's generator.
    static constexpr int INVITE_LENGTH = 10;
    static std::string   MakeInviteCode();

    // The console's verbs. Each returns what to tell the operator; `ok` says whether
    // anything changed. A name that is not a name changes nothing.
    //
    // `allow name` writes `name code` with a fresh code; `allow name CODE` sets that code;
    // `allow name -` adds the name alone. A name already on the list keeps its line, and what
    // is said carries its code.
    std::string Allow(const std::string& name, bool& ok);
    std::string Allow(const std::string& name, const std::string& code, bool& ok);
    std::string Deny(const std::string& name, bool& ok);
    std::string Ban(const std::string& name, const std::string& reason, bool& ok);
    std::string Unban(const std::string& name, bool& ok);

    // Changes every time who may come in may have changed: read again, or edited. The host
    // compares it to the last it saw and removes whoever is now refused.
    int Generation() const { return generation_; }

    const std::set<std::string>& Allowed() const { return allowed_; }
    // Names whose line has a code, with it: who has an invite waiting (the console's
    // `invites` leaves out those that already have an account).
    const std::map<std::string, std::string>& Invites() const { return codes_; }
    const std::map<std::string, std::string>& Bans() const { return bans_; }
    // names_blocked.txt's entries, as typed (Gen::ChosenNameBlocked folds them).
    const std::vector<std::string>& NamesBlocked() const { return blocked_; }
    // Lines of the files that were not a name, as "file:line: text", from the last read.
    const std::vector<std::string>& Problems() const { return problems_; }

private:
    struct Stamp
    {
        bool     exists = false;
        int64_t  time = 0;
        uint64_t size = 0;
        bool     operator!=(const Stamp& o) const
        {
            return exists != o.exists || time != o.time || size != o.size;
        }
    };
    static Stamp StampOf(const std::string& path);
    // Rewrites `path` without the lines naming `canonical`; false if there were none.
    bool RemoveLines(const std::string& path, const std::string& canonical, std::string& error);
    bool AppendLine(const std::string& path, const std::string& line, std::string& error);

    std::string                        allowPath_;
    std::string                        banPath_;
    bool                               listRequired_ = false;
    std::set<std::string>              allowed_;
    std::map<std::string, std::string> codes_;  // account -> invite code, where the line has one
    std::map<std::string, std::string> bans_;   // account -> reason
    std::string                        blockPath_;
    std::vector<std::string>           blocked_;
    std::vector<std::string>           problems_;
    Stamp                              allowStamp_;
    Stamp                              banStamp_;
    Stamp                              blockStamp_;
    int                                generation_ = 0;
};

}  // namespace Host
