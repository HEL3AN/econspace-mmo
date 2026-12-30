#include "core/CorpMembership.h"

#include "sim/Names.h"

#include <algorithm>

namespace CorpUi
{

std::string InvitationKey(const Proto::CorpInvite& invite)
{
    // A ticker may be reused and an invitation renewed. CorpView supplies no invite id.
    return invite.ticker + "/" + invite.by + "/" + std::to_string(invite.at) + "/" + invite.name;
}

namespace
{
Review Refuse(const std::string& reason)
{
    return { {}, {}, reason };
}

Review Outside(const Proto::CorpView& view, const Proto::CorpAct& act)
{
    if (!view.id.empty())
        return Refuse("Leave your current corporation first.");
    const std::string tag = "[" + act.ticker + "]";
    if (act.verb == "create")
    {
        std::string why;
        if (!Names::ValidSystemName(act.name, why))
            return Refuse(why);
        if (act.ticker.size() < 2 || act.ticker.size() > 5 ||
            act.ticker.find_first_not_of(
                "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789") !=
                std::string::npos)
            return Refuse("Use 2 to 5 letters or digits for the ticker.");
        std::string detail = "You become CEO of " + act.name + ".";
        if (!view.invites.empty())
            detail += " All invitations will be cleared.";
        return { "Found " + tag + "?", detail, {} };
    }

    for (const auto& invite : view.invites)
    {
        if (invite.ticker != act.ticker)
            continue;
        if (act.verb == "decline")
            return { "Decline " + tag + "?",
                     "You will need a new invitation to join " + invite.name + ".",
                     {} };
        std::string detail = "You join " + invite.name + " as a member.";
        if (view.invites.size() > 1)
            detail += " All other invitations will be cleared.";
        return { "Join " + tag + "?", detail, {} };
    }
    return Refuse("That invitation is no longer available.");
}

Review Leave(const Proto::CorpView& view, bool ceo)
{
    const std::string tag = "[" + view.ticker + "]";
    if (view.members.size() == 1)
    {
        for (const auto& office : view.offices)
            if (office.held > 0)
                return Refuse("Empty the office at " + office.station + " (" +
                              std::to_string(office.held) + " volume) before disbanding.");
        return { "Disband " + tag + "?",
                 view.name +
                     " closes. Any treasury funds are lost and anyone can claim its structures.",
                 {} };
    }
    if (ceo)
        return Refuse("Make another member CEO before leaving.");
    return { "Leave " + tag + "?",
             "You lose member access. Structures owned by " + view.name + " stay with it.",
             {} };
}

// Only keep facts that affect this decision. Presence, row order and ledger updates
// can change while the player reads. Joining or founding clears every invitation.
std::vector<std::string> Scope(const Proto::CorpView& view, const std::string& me,
                               const Proto::CorpAct& act)
{
    std::vector<std::string> keys;
    if (view.id.empty())
    {
        for (const auto& invite : view.invites)
            if (act.verb != "decline" || invite.ticker == act.ticker)
                keys.push_back(InvitationKey(invite));
    }
    else
    {
        for (const auto& member : view.members)
            keys.push_back(member.pilot == me || member.pilot == act.pilot
                               ? member.pilot + "/" + member.role
                               : member.pilot);
    }
    std::sort(keys.begin(), keys.end());
    return keys;
}
}  // namespace

Review ReviewAction(const Proto::CorpView& view, const std::string& me, const Proto::CorpAct& act)
{
    if (me.empty())
        return Refuse("No pilot selected.");
    if (act.verb == "join" || act.verb == "decline" || act.verb == "create")
        return Outside(view, act);

    const std::string role = view.RoleOf(me);
    if (view.id.empty() || role.empty())
        return Refuse("You are no longer a member.");
    const bool ceo = role == "ceo";
    if (act.verb == "leave")
        return Leave(view, ceo);
    const auto& pilot = act.pilot;
    if (pilot == me)
        return Refuse("Choose another member.");
    const std::string target = view.RoleOf(pilot);
    if (target.empty())
        return Refuse("That pilot is no longer a member.");
    if (act.verb == "kick")
    {
        if (!ceo && role != "director")
            return Refuse("Only the CEO or a director can remove pilots.");
        if (!ceo && target != "member")
            return Refuse("A director can only remove regular members.");
        return { "Remove from [" + view.ticker + "]?",
                 pilot + " loses membership and access to corporation offices.",
                 {} };
    }
    if (act.verb != "role")
        return Refuse("Unknown membership action.");
    if (!ceo)
        return Refuse("Only the CEO can assign roles.");
    if (target == act.role)
        return Refuse("That pilot already has this role.");
    if (act.role == "ceo")
        return { "Transfer leadership?", pilot + " becomes CEO. You become a director.", {} };
    if (act.role == "director")
        return { "Make director?",
                 pilot + " can withdraw funds, invite pilots and remove members.",
                 {} };
    if (act.role == "member")
        return { "Make member?",
                 pilot + " loses director rights, including treasury withdrawals.",
                 {} };
    return Refuse("Unknown role.");
}

void Membership::Sync(const Proto::CorpView& view, const std::string& me)
{
    if (corp_ != view.id || me_ != me)
    {
        Cancel();
        selected_.clear();
        me_ = me;
        corp_ = view.id;
    }
    if (!selected_.empty() && (!view.Has(selected_) || !view.Has(me)))
        Select({});
    if (IsPending() &&
        (scope_ != Scope(view, me, act_) || !ReviewAction(view, me, act_).refusal.empty()))
        Cancel();
}

void Membership::Select(const std::string& pilot)
{
    if (selected_ != pilot)
    {
        Cancel();
        selected_ = pilot;
    }
}

bool Membership::Begin(const Proto::CorpView& view, const std::string& me,
                       const Proto::CorpAct& act)
{
    Sync(view, me);
    Cancel();
    const Review review = ReviewAction(view, me, act);
    if (!review.refusal.empty())
        return false;
    if (act.verb == "kick" || act.verb == "role")
    {
        if (!selected_.empty() && selected_ != act.pilot)
            return false;
        selected_ = act.pilot;
    }
    act_ = act;
    review_ = review;
    scope_ = Scope(view, me, act);
    return true;
}

void Membership::Cancel()
{
    act_ = {};
    review_ = {};
    scope_.clear();
}

std::optional<Proto::CorpAct> Membership::Confirm(const Proto::CorpView& view,
                                                  const std::string&     me)
{
    Sync(view, me);
    if (!IsPending())
        return std::nullopt;
    const Proto::CorpAct result = act_;
    Cancel();
    return result;
}

}  // namespace CorpUi
