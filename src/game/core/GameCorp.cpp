// Game -- the corporation (#347): the window where a pilot founds one, answers an invite,
// sees who is in theirs and, as its CEO or a director, runs it; and what the rest of the
// client knows of who is in which -- a ticker before a name, a corp mate's ship counted a
// friend's. Presentation only: who may do what is the server's (sim/Corporation.h), and the
// answer to every verb is a notice in chat. Part of the Game class; see Game.cpp.
#include "core/Game.h"
#include "sim/Corporation.h"

#include "ui/Theme.h"

#include <cctype>
#include <ctime>
#include <string>

namespace
{
std::string Lower(std::string s)
{
    for (char& c : s)
        c = (char)std::tolower((unsigned char)c);
    return s;
}

std::string Trim(const std::string& s)
{
    const size_t a = s.find_first_not_of(' ');
    if (a == std::string::npos)
        return std::string();
    return s.substr(a, s.find_last_not_of(' ') - a + 1);
}

// The first word of `s`, and what follows it.
std::string Word(const std::string& s, std::string* rest = nullptr)
{
    const std::string t = Trim(s);
    const size_t      gap = t.find(' ');
    if (rest != nullptr)
        *rest = gap == std::string::npos ? std::string() : Trim(t.substr(gap));
    return t.substr(0, gap);
}

std::string Date(long long at)
{
    if (at <= 0)
        return std::string();
    const std::time_t t = (std::time_t)at;
    const std::tm*    tm = std::localtime(&t);
    if (tm == nullptr)
        return std::string();
    char buf[16];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d", tm);
    return buf;
}

const char* RoleWord(const std::string& role)
{
    if (role == "ceo")
        return "CEO";
    if (role == "director")
        return "Director";
    return "Member";
}

// A ledger line as a player reads it (#509), and how long ago it was.
std::string LedgerWhat(const Proto::LedgerLine& l)
{
    const std::string times = l.count > 1 ? " x" + std::to_string(l.count) : std::string();
    if (l.kind == "deposit")
        return l.who + " deposited";
    if (l.kind == "withdraw")
        return l.who + " withdrew";
    if (l.kind == "fees")
        return "Market fees" + times;
    if (l.kind == "rent_paid")
        return "Licence rent to " + l.note + times;
    if (l.kind == "rent_received")
        return "Licence rent from " + l.note + times;
    if (l.kind == "police")
        return "Police in " + l.note + times;
    if (l.kind == "patrol")
        return "Patrol upkeep in " + l.note + times;
    if (l.kind == "ships")
        return "Patrol ships replaced in " + l.note + times;
    return l.kind + times;
}

std::string Ago(long long at)
{
    const long long s = (long long)std::time(nullptr) - at;
    if (at <= 0 || s < 0)
        return std::string();
    if (s < 90)
        return "now";
    if (s < 5400)
        return std::to_string((s + 30) / 60) + " min ago";
    if (s < 2 * 86400)
        return std::to_string((s + 1800) / 3600) + " h ago";
    return std::to_string((s + 43200) / 86400) + " d ago";
}

bool PaidAhead(const Proto::LicenceView& licence, double now)
{
    return licence.state == "licensed" && licence.until - now >= licence.periodDays * 86400.0;
}

bool TickerChar(char c)
{
    return std::isalnum((unsigned char)c) != 0;
}
}  // namespace

std::string Game::TickerOf(const std::string& pilot) const
{
    const std::string p = Lower(pilot);
    if (corpView_.Has(p))
        return corpView_.ticker;
    for (size_t i = 0; i < chatMembers_.pilots.size() && i < chatMembers_.corps.size(); i++)
        if (chatMembers_.pilots[i] == p)
            return chatMembers_.corps[i];
    return std::string();
}

std::string Game::Tagged(const std::string& pilot) const
{
    const std::string t = TickerOf(pilot);
    return t.empty() ? pilot : "[" + t + "] " + pilot;
}

bool Game::InMyCorp(const std::string& pilot) const
{
    const std::string p = Lower(pilot);
    return !corpView_.id.empty() && p != Lower(pilotName_) && corpView_.Has(p);
}

bool Game::ManagesFor(const std::string& owner) const
{
    const std::string me = Lower(pilotName_);
    if (owner.empty() || me.empty())
        return false;
    if (Lower(owner) == me)
        return true;
    const std::string role = corpView_.RoleOf(me);
    return (role == "ceo" || role == "director") &&
           (corpView_.Has(Lower(owner)) || OursOwner(owner));
}

bool Game::OursOwner(const std::string& owner) const
{
    if (owner.empty() || pilotName_.empty())
        return false;
    return Lower(owner) == Lower(pilotName_) ||
           (!corpView_.id.empty() && owner == Corps::OwnerOf(corpView_.id));
}

bool Game::CommandsFor(const std::string& owner) const
{
    if (owner.empty() || pilotName_.empty())
        return false;
    if (Lower(owner) == Lower(pilotName_))
        return true;
    const std::string role = corpView_.RoleOf(Lower(pilotName_));
    return (role == "ceo" || role == "director") && !corpView_.id.empty() &&
           owner == Corps::OwnerOf(corpView_.id);
}

std::string Game::OwnerLabel(const Proto::EntityLayout& el) const
{
    if (!el.ownerName.empty() && el.ownerName != el.owner)
        return el.ownerName;
    return Tagged(el.owner);
}

void Game::SendCorpAct(const Proto::CorpAct& act)
{
    if (clientLink_)
        clientLink_->Send(Proto::EncodeCorpAct(act));
}

void Game::SendAction(const Proto::Action& act)
{
    if (clientLink_)
        clientLink_->Send(Proto::EncodeAction(act));
}

bool Game::CorpCommand(const std::string& text)
{
    std::string       rest;
    const std::string verb = Lower(Word(text, &rest));
    Proto::CorpAct    act;
    act.verb = verb;
    if (verb == "create" || verb == "found")
    {
        // The ticker first: a name may have spaces in it.
        act.verb = "create";
        act.ticker = Word(rest, &act.name);
        if (act.ticker.empty() || act.name.empty())
        {
            ChatNotice("To found a corporation: /corp create <ticker> <name>");
            return false;
        }
    }
    else if (verb == "invite" || verb == "kick")
        act.pilot = Word(rest);
    else if (verb == "transfer" || verb == "take")
    {
        // A structure handed over (#468): its id, then a pilot or a corporation's [TICKER];
        // where the pilot is, as an id is a system's.
        std::string to;
        act.value = Word(rest, &to);
        to = Trim(to);
        if (verb == "transfer" && to.size() > 2 && to.front() == '[' && to.back() == ']')
            act.ticker = to.substr(1, to.size() - 2);
        else if (verb == "transfer")
            act.pilot = to;
        if (act.value.empty() || (verb == "transfer" && to.empty()))
        {
            ChatNotice("To hand a structure over: /corp transfer <structure id> <pilot>|[TICKER]; "
                       "to take an abandoned one beside you: /corp take <structure id>");
            return false;
        }
    }
    else if (verb == "join" || verb == "decline")
        act.ticker = Word(rest);
    else if (verb == "role")
        act.pilot = Word(rest, &act.role);
    else if (verb == "tax" || verb == "docking" || verb == "deposit" || verb == "withdraw")
        act.value = Word(rest);
    else if (verb == "office")
    {
        // An office at the station the pilot is docked at (#572): `/corp office`, or
        // `/corp office close`; another station by name with `/corp office <system> <name>`.
        act.value = Lower(rest) == "close" ? "close" : "";
        if (act.value.empty() && !Trim(rest).empty())
        {
            std::string name;
            act.system = Word(rest, &name);
            act.name = Trim(name);
        }
    }
    else if (verb == "division")
    {
        // The storage's divisions (#472 slice 5): `/corp division stock take director` moves a
        // right, `/corp division stock Vault` renames it.
        std::string more;
        act.name = Lower(Word(rest, &more));
        std::string second = Word(more, &more);
        if (act.name.empty() || second.empty())
        {
            ChatNotice("/corp division shared|stock|command view|put|take member|director|ceo, "
                       "or /corp division <id> <new name>");
            return false;
        }
        const std::string right = Lower(second);
        if (right == "view" || right == "put" || right == "take")
        {
            act.right = right;
            act.role = Lower(Word(more));
        }
        else
            act.value = Trim(second + " " + more);
    }
    else if (verb == "enemy")
    {
        // A faction's name (it may have spaces) or a corporation's ticker; `remove` last drops it
        // from the list (#466).
        std::string  who = Trim(rest);
        const size_t cut = who.find_last_of(' ');
        if (cut != std::string::npos && (Lower(who.substr(cut + 1)) == "remove"))
        {
            act.value = "remove";
            who = Trim(who.substr(0, cut));
        }
        act.name = who;
        if (who.empty())
        {
            ChatNotice("To declare an enemy: /corp enemy <faction or ticker> [remove]");
            return false;
        }
    }
    else if (verb == "police")
    {
        // The budget last: a system's name may have spaces in it.
        std::string  where = Trim(rest);
        const size_t cut = where.find_last_of(' ');
        if (cut == std::string::npos)
        {
            ChatNotice("To pay for police: /corp police <system> <credits an hour>|none");
            return false;
        }
        act.value = Trim(where.substr(cut + 1));
        act.system = Trim(where.substr(0, cut));
    }
    else if (verb == "patrol")
    {
        // design=<name> and engage=<mode> anywhere, the ships last: a system's name may have
        // spaces in it (#431 slice 12).
        std::string where;
        std::string word, more = Trim(rest);
        while (!(word = Word(more, &more)).empty())
        {
            if (Lower(word).rfind("design=", 0) == 0)
                act.design = word.substr(7);
            else if (Lower(word).rfind("engage=", 0) == 0)
                act.engage = word.substr(7);
            else if (Lower(word).rfind("threshold=", 0) == 0)
                act.threshold = word.substr(10);
            else if (Lower(word).rfind("allow=", 0) == 0)
                act.allow = word.substr(6);  // comma separated, no spaces; "none" clears it
            else
                where += (where.empty() ? "" : " ") + word;
        }
        const size_t cut = where.find_last_of(' ');
        if (cut == std::string::npos)
        {
            ChatNotice("To keep a patrol: /corp patrol <system> <ships>|none [design=<name>] "
                       "[engage=hold|return|enemies|strangers] [threshold=<standing>] "
                       "[allow=<name,name>|none]");
            return false;
        }
        act.value = Trim(where.substr(cut + 1));
        act.system = Trim(where.substr(0, cut));
    }
    else if (verb != "leave")
    {
        ChatNotice("/corp create <ticker> <name> | invite <pilot> | join <ticker> | decline "
                   "<ticker> | leave | kick <pilot> | role <pilot> ceo|director|member | tax "
                   "<percent>|standard | docking own|allies|all | deposit <cr> | withdraw <cr> | "
                   "police <system> <cr an "
                   "hour>|none | patrol <system> <ships>|none [design=<name>] "
                   "[engage=<mode>] | transfer <structure id> <pilot>|[TICKER] | take "
                   "<structure id> | division <id> view|put|take <role>|<new name> | enemy "
                   "<faction or ticker> [remove]; /c <text> "
                   "talks to the "
                   "corporation");
        return false;
    }
    SendCorpAct(act);
    return true;
}

// A corporation's drafts belong to one pilot and one set of permissions. A promotion or
// demotion must not bring back fields left over from an earlier term.
void Game::ResetCorpFields()
{
    corpInvitee_.clear();
    corpEnemy_.clear();
    corpTax_.clear();
    corpAmount_.clear();
    corpPolice_.clear();
    corpPatrolThreshold_.clear();
    corpPatrolAllow_.clear();
    corpName_.clear();
    corpTicker_.clear();
    corpTab_ = 0;
}

void Game::ReceiveCorpView(Proto::CorpView view)
{
    const std::string me = Lower(pilotName_);
    if (view.id != corpView_.id || view.RoleOf(me) != corpView_.RoleOf(me))
        ResetCorpFields();
    if (view.id != corpView_.id && !view.id.empty())
        ChatNotice("Corporation: " + view.name + " [" + view.ticker + "]  (/c to talk)");
    corpMembership_.Sync(view, me);
    corpView_ = std::move(view);
}

void Game::DrawCorpContent(const Ui::Frame& f)
{
    using Ui::Box;
    using Ui::TextStyle;
    const auto&                 t = Ui::CurrentTheme();
    auto&                       L = corpLayout_;
    const std::string           me = Lower(pilotName_);
    const std::string           role = corpView_.RoleOf(me);
    const bool                  leads = role == "ceo" || role == "director";
    std::vector<Proto::CorpAct> acts;
    L.Begin(f);
    const float width = f.Area().width / L.ScaleFactor();
    const bool  reviewing = corpMembership_.IsPending();
    L.Column(Box().Grow().Gap(t.metrics.gap),
             [&]
             {
                 if (!corpView_.id.empty())
                 {
                     std::vector<std::string> tabs{ "Members", "Treasury", "Policy" };
                     if (L.TabsWidth(tabs) > width)
                         tabs = { "Team", "Funds", "Policy" };
                     if (L.Tabs("corpTabs", tabs, corpTab_))
                         corpMembership_.Cancel();
                 }
                 if (corpMembership_.IsPending())
                 {
                     const auto& review = corpMembership_.Current();
                     L.Scroll(Box().Id("review").Grow().Gap(t.metrics.gap),
                              [&]
                              {
                                  const float room = width - L.ScrollGutter();
                                  L.Subject(
                                      L.BreakLongWords(review.title, TextStyle::Heading(), room),
                                      "Confirm change");
                                  L.Text(L.BreakLongWords(review.detail, TextStyle::Body(), room),
                                         TextStyle::Body().Wrap());
                              });
                     L.Row(Box().GrowX().Gap(t.metrics.gap),
                           [&]
                           {
                               if (L.Button("cancelReview", "Cancel"))
                                   corpMembership_.Cancel();
                               if (L.Button("confirmReview", "Confirm", Ui::ButtonRole::Primary,
                                            corpConfirmReady_))
                                   if (auto act = corpMembership_.Confirm(corpView_, me))
                                       acts.push_back(*act);
                               if (!corpConfirmReady_)
                                   L.Tooltip("confirmReview",
                                             "Move off Confirm and back to accept the change.");
                           });
                 }
                 else if (corpView_.id.empty())
                     L.Scroll(Box().Id("founding").Grow().Gap(t.metrics.gap),
                              [&] { DrawCorpInvites(L, me, acts); });
                 else if (corpTab_ == 1)
                     DrawTreasuryTab(L, leads, acts);
                 else if (corpTab_ == 2)
                     L.Scroll(Box().Id("policy").Grow().Gap(t.metrics.gap),
                              [&]
                              {
                                  L.Field("Founded", Date(corpView_.founded), t.colors.dim);
                                  DrawCorpPolicy(L, leads, acts);
                              });
                 else
                     DrawCorpMembers(L, me, width, acts);
             });
    if (!reviewing && corpMembership_.IsPending())
    {
        corpConfirmReady_ = false;
        L.ScrollToStart("review");
    }
    L.End();
    // At some window heights Confirm can appear under the first click. A double
    // click in that spot must not also approve the change.
    if (reviewing && corpMembership_.IsPending() &&
        !CheckCollisionPointRec(f.Mouse(), L.BoxOf("confirmReview")))
        corpConfirmReady_ = true;
    L.Draw();
    for (const auto& a : acts)
        SendCorpAct(a);
}

// A new offer from the same corporation is a different decision. Keep the form until the
// server actually admits the pilot, including when a name or ticker is already taken.
void Game::DrawCorpInvites(Ui::Layout& L, const std::string& me, std::vector<Proto::CorpAct>& acts)
{
    using Ui::Box;
    using Ui::TextStyle;
    const auto& t = Ui::CurrentTheme();
    if (!corpView_.invites.empty())
        L.Text("Invitations", TextStyle::Caption().Tint(t.colors.accent));
    for (const auto& invite : corpView_.invites)
    {
        const auto  key = CorpUi::InvitationKey(invite);
        const float room = L.Area().width / L.ScaleFactor() - L.ScrollGutter();
        L.Text(L.BreakLongWords(invite.name, TextStyle::Strong(), room) + "  [" + invite.ticker +
                   "]",
               TextStyle::Strong().Wrap());
        L.Text("From " + L.BreakLongWords(invite.by, TextStyle::Small(), room),
               TextStyle::Small().Tint(t.colors.dim).Wrap());
        L.Row(Box().GrowX().Gap(t.metrics.gap),
              [&]
              {
                  if (L.Button("join/" + key, "Join", Ui::ButtonRole::Primary))
                      corpMembership_.Begin(corpView_, me, { "join", "", invite.ticker, "", "" });
                  if (L.Button("decline/" + key, "Decline"))
                      corpMembership_.Begin(corpView_, me,
                                            { "decline", "", invite.ticker, "", "" });
              });
        L.Divider();
    }
    L.Subject("Start a corporation", "Independent pilot");
    L.Text(corpView_.invites.empty() ? "Join by invitation or found your own as CEO."
                                     : "Founding a corporation clears your invitations.",
           TextStyle::Small().Tint(t.colors.dim).Wrap());
    Ui::TextFieldOptions name, ticker;
    name.placeholder = "Name, 3 to 24 characters";
    name.maxLength = 24;
    ticker.placeholder = "Ticker, 2 to 5 letters or digits";
    ticker.maxLength = 5;
    ticker.accept = TickerChar;
    L.TextField("name", corpName_, name);
    L.TextField("ticker", corpTicker_, ticker);
    const Proto::CorpAct create{ "create", Trim(corpName_), corpTicker_, "", "" };
    const auto           why = CorpUi::ReviewAction(corpView_, me, create).refusal;
    const bool           ready = why.empty();
    if (!ready && (!corpName_.empty() || !corpTicker_.empty()))
        L.Text(why, TextStyle::Small().Tint(t.colors.warn).Wrap());
    if (L.Button("found", "Create corporation", Ui::ButtonRole::Primary, ready, Ui::Icon::Corp))
    {
        if (corpView_.invites.empty())
            acts.push_back(create);
        else
            corpMembership_.Begin(corpView_, me, create);
    }
    DrawLicencesHeld(L, true);
}

void Game::DrawCorpMembers(Ui::Layout& L, const std::string& me, float width,
                           std::vector<Proto::CorpAct>& acts)
{
    using Ui::Box;
    using Ui::Size;
    using Ui::TextStyle;
    const auto& t = Ui::CurrentTheme();
    const auto& m = t.metrics;
    const auto  dim = TextStyle::Small().Tint(t.colors.dim).Wrap();
    const auto  role = corpView_.RoleOf(me);
    const bool  leads = role == "ceo" || role == "director";
    const auto  selected = corpMembership_.Selected();
    const auto& members = corpView_.members;
    const auto  party = "[" + corpView_.ticker + "]   Your role   " + RoleWord(role);
    const auto  target = std::find_if(members.begin(), members.end(),
                                      [&](const auto& member) { return member.pilot == selected; });
    if (target != members.end())
    {
        L.Scroll(Box().Id("memberDetail").Grow().Gap(m.gap),
                 [&]
                 {
                     if (L.Button("backToMembers", "All members"))
                         corpMembership_.Select({});
                     L.Subject(
                         L.BreakLongWords(selected, TextStyle::Heading(), width - L.ScrollGutter()),
                         "[" + corpView_.ticker + "]   Viewing as " + RoleWord(role));
                     L.Field(RoleWord(target->role), target->online ? "Online" : "Offline",
                             target->online ? t.colors.good : t.colors.dim);
                     if (!leads)
                         L.Text("The CEO and directors manage membership.", dim);
                     else if (role == "director" && target->role != "member")
                         L.Text("Only the CEO can change roles or remove a director.", dim);
                     else
                     {
                         L.Divider();
                         const auto offer = [&](const std::string& title, const Proto::CorpAct& act)
                         {
                             const std::string id = act.verb + "/" + act.role + "/" + selected;
                             if (L.Button(id, title))
                                 corpMembership_.Begin(corpView_, me, act);
                         };
                         if (role == "ceo")
                         {
                             const bool director = target->role == "director";
                             offer(director ? "Make member" : "Make director",
                                   { "role", "", "", selected, director ? "member" : "director" });
                             offer("Transfer leadership", { "role", "", "", selected, "ceo" });
                         }
                         offer("Remove from corporation", { "kick", "", "", selected, "" });
                         L.Text("Review the change before confirming.", dim);
                     }
                 });
        return;
    }
    const auto online = std::count_if(members.begin(), members.end(),
                                      [](const auto& member) { return member.online; });
    const auto room = L.U(width - L.ScrollGutter() - 88 - 4 * m.rowGap);
    L.Scroll(
        Box().Id("roster").Grow().Gap(m.gap),
        [&]
        {
            L.Subject(
                L.BreakLongWords(corpView_.name, TextStyle::Heading(), width - L.ScrollGutter()),
                party + "    " + std::to_string(online) + "/" + std::to_string(members.size()) +
                    " online");
            if (leads)
            {
                L.Row(Box().GrowX().Gap(m.gap).Align(Ui::Align::Start, Ui::Align::Center),
                      [&]
                      {
                          Ui::TextFieldOptions opt;
                          opt.placeholder = "Online pilot name";
                          opt.maxLength = 32;
                          const auto edit = L.TextField("invitee", corpInvitee_, opt);
                          const auto name = Trim(corpInvitee_);
                          const bool ready = !name.empty() && !corpView_.Has(Lower(name));
                          L.Column(Box().Width(Size::Fixed(76)),
                                   [&]
                                   {
                                       if ((L.Button("invite", "Invite", Ui::ButtonRole::Primary,
                                                     ready) ||
                                            edit.submitted) &&
                                           ready)
                                       {
                                           acts.push_back({ "invite", "", "", name, "" });
                                           corpInvitee_.clear();
                                       }
                                   });
                      });
                if (!corpInvitee_.empty() && corpView_.Has(Lower(Trim(corpInvitee_))))
                    L.Text("Already a member.", dim);
            }
            L.Divider();
            L.Column(
                Box().GrowX().Gap(1),
                [&]
                {
                    for (const auto& member : members)
                    {
                        const auto id = "member/" + member.pilot;
                        const bool self = member.pilot == me;
                        const bool hover = !self && L.Hovered(id);
                        const auto size = Size::Fixed(8);
                        L.Row(Box()
                                  .Id(id)
                                  .GrowX()
                                  .Height(Size::Fixed(m.buttonHeight))
                                  .Gap(m.rowGap)
                                  .Pad(m.rowGap, 0)
                                  .Align(Ui::Align::Start, Ui::Align::Center)
                                  .Fill(hover ? t.colors.hover : Color{}),
                              [&]
                              {
                                  L.Column(
                                      Box()
                                          .Width(size)
                                          .Height(size)
                                          .Fill(member.online ? t.standing.friendly : t.colors.dim)
                                          .Mark(member.online ? Ui::Mark::Circle : Ui::Mark::Ring),
                                      [] {});
                                  L.Text(PilotLabel(member.pilot, room),
                                         TextStyle::Small().Tint(self || hover ? t.colors.accent
                                                                               : t.colors.text));
                                  L.Spacer();
                                  L.Text(self ? "You" : RoleWord(member.role),
                                         TextStyle::Small().Tint(t.colors.dim));
                                  const auto arrow = Size::Fixed(t.fontSize.label);
                                  L.Row(Box()
                                            .Width(arrow)
                                            .Height(arrow)
                                            .Icon(Ui::Icon::Next)
                                            .Fill(self    ? Color{}
                                                  : hover ? t.colors.accent
                                                          : t.colors.dim),
                                        [] {});
                              });
                        L.Tooltip(id, member.pilot + (member.online ? " - online" : " - offline"));
                        if (!self && L.Clicked(id))
                        {
                            corpMembership_.Select(member.pilot);
                            L.ScrollToStart("memberDetail");
                        }
                    }
                });
            L.Divider();
            L.Text("Use /c in chat to talk to the corporation.", dim);
            const Proto::CorpAct leave{ "leave", "", "", "", "" };
            const auto           refusal = CorpUi::ReviewAction(corpView_, me, leave).refusal;
            if (refusal.empty())
            {
                if (L.Button("leave",
                             members.size() == 1 ? "Disband corporation" : "Leave corporation"))
                    corpMembership_.Begin(corpView_, me, leave);
            }
            else
                L.Text(L.BreakLongWords(refusal, dim, width - L.ScrollGutter()), dim);
        });
}

void Game::DrawCorpPolicy(Ui::Layout& L, bool leads, std::vector<Proto::CorpAct>& acts)
{
    using Ui::Box;
    using Ui::TextStyle;
    const auto& t = Ui::CurrentTheme();
    const auto  heading = TextStyle::Caption().Tint(t.colors.accent).Wrap();
    const auto  hint = TextStyle::Small().Tint(t.colors.dim).Wrap();
    const auto row = Box().GrowX().Gap(t.metrics.rowGap).Align(Ui::Align::Start, Ui::Align::Center);
    const bool narrow = L.Area().width / L.ScaleFactor() - L.ScrollGutter() < 300;
    const auto amountWidth = narrow ? Ui::Size::Grow() : Ui::Size::Fixed(88);
    const auto controls = [&](auto draw)
    {
        if (narrow)
            L.Column(row, draw);
        else
            L.Row(row, draw);
    };

    // The fee and docking rules apply to the systems listed with their police budgets below.
    L.Field("Systems held", std::to_string(corpView_.holds.size()), t.colors.text);
    L.Divider();
    L.Field("Market fee", TextFormat("%.1f%% per trade", corpView_.tax * 100.0f), t.colors.text);
    if (leads)
    {
        controls(
            [&]
            {
                Ui::TextFieldOptions opt;
                opt.placeholder = "Fee %";
                opt.maxLength = 6;
                opt.width = amountWidth;
                const auto edit = L.TextField("tax", corpTax_, opt);
                const auto value = Trim(corpTax_);
                L.Row(row,
                      [&]
                      {
                          if ((L.Button("settax", "Set fee", false, !value.empty()) ||
                               edit.submitted) &&
                              !value.empty())
                          {
                              acts.push_back({ "tax", "", "", "", "", value });
                              corpTax_.clear();
                          }
                          if (L.Button("stdtax", "Standard"))
                              acts.push_back({ "tax", "", "", "", "", "standard" });
                      });
            });
        L.Tooltip("settax", "The treasury receives this share of each trade in systems we hold.");
        L.Tooltip("stdtax", "Restore the standard market fee.");
    }
    const auto& docking = corpView_.docking;
    L.Field("Docking",
            docking == "own"      ? "Members only"
            : docking == "allies" ? "Members + allies"
                                  : "Anyone",
            t.colors.text);
    if (leads)
    {
        controls(
            [&]
            {
                const auto option = [&](const std::string& id, const char* label)
                {
                    if (L.Button("dock_" + id, label, docking == id))
                        acts.push_back({ "docking", "", "", "", "", id });
                };
                option("own", "Members only");
                option("allies", "With allies");
                option("all", "Anyone");
            });
        L.Tooltip("dock_allies",
                  "Allow members and anyone the structure's rules tell it to hold fire for.");
    }
    if (docking == "allies")
        L.Text("Each structure admits anyone its rules tell it to spare.", hint);

    if (!corpView_.holds.empty())
    {
        L.Divider();
        L.Text("Police in held systems", heading);
    }
    for (const std::string& id : corpView_.holds)
    {
        const auto   it = corpView_.police.find(id);
        const double paid = it != corpView_.police.end() ? it->second : 0.0;
        std::string  budget = paid > 0 ? TextFormat("%.0f cr/h", paid) : "Unfunded";
        for (const auto& system : galaxyState_.systems)
            if (system.id == id && system.security >= 0)
                budget += TextFormat("   Security %.1f", system.security);
        L.Text(MapSystemName(id), TextStyle::Strong().Wrap());
        L.Text(budget, TextStyle::Small().Tint(paid > 0 ? t.colors.text : t.colors.dim).Wrap());
        if (!leads)
            continue;
        controls(
            [&]
            {
                auto&                field = corpPolice_[id];
                Ui::TextFieldOptions opt;
                opt.placeholder = "cr/h";
                opt.maxLength = 7;
                opt.width = amountWidth;
                const auto edit = L.TextField("police_" + id, field, opt);
                const auto value = Trim(field);
                L.Row(row,
                      [&]
                      {
                          if ((L.Button("setpolice_" + id, "Pay police", false, !value.empty()) ||
                               edit.submitted) &&
                              !value.empty())
                          {
                              acts.push_back({ "police", "", "", "", "", value, id });
                              field.clear();
                          }
                          if (paid > 0 && L.Button("nopolice_" + id, "Stop funding"))
                              acts.push_back({ "police", "", "", "", "", "none", id });
                      });
            });
        L.Tooltip(
            "setpolice_" + id,
            "The treasury pays police hourly to patrol, raise security and respond to crimes. "
            "They stand down when funds run out.");
    }

    L.Divider();
    L.Text("Patrols", heading);
    if (corpView_.patrols.empty())
        L.Text("No patrols assigned.", hint);
    for (const Proto::PatrolView& p : corpView_.patrols)
    {
        L.Text(MapSystemName(p.system), TextStyle::Strong().Wrap());
        L.Text(TextFormat("%s   %.1f / %d present   %.0f cr/h", p.design.c_str(), p.present,
                          p.ships, p.upkeep),
               TextStyle::Small().Tint(p.present > 0.0f ? t.colors.text : t.colors.dim).Wrap());
        Engage      mode;
        std::string rules = EngageFrom(p.engage, mode) ? EngageLabel(mode) : p.engage;
        if (p.engage == "enemies")
            rules += TextFormat("   Standing below %.0f", p.threshold);
        L.Text(rules, TextStyle::Small().Wrap());
        if (!p.allow.empty())
            L.Text("Allow list: " + p.allow, hint);
        if (!leads)
            continue;

        auto& threshold = corpPatrolThreshold_[p.system];
        auto& allow = corpPatrolAllow_[p.system];
        bool  submitted = false;
        controls(
            [&]
            {
                Ui::TextFieldOptions opt;
                opt.placeholder = TextFormat("Below %.0f", p.threshold);
                opt.maxLength = 6;
                const auto first = L.TextField("patrolth_" + p.system, threshold, opt);
                opt.placeholder = "Allow list";
                opt.maxLength = 120;
                const auto second = L.TextField("patrolallow_" + p.system, allow, opt);
                submitted = first.submitted || second.submitted;
            });
        const bool any = !Trim(threshold).empty() || !Trim(allow).empty();
        L.Row(row,
              [&]
              {
                  if ((L.Button("setpatrol_" + p.system, "Set rules", false, any) || submitted) &&
                      any)
                  {
                      Proto::CorpAct a;
                      a.verb = "patrol";
                      a.value = std::to_string(p.ships);
                      a.system = p.system;
                      a.threshold = Trim(threshold);
                      a.allow = Trim(allow);
                      acts.push_back(a);
                      threshold.clear();
                      allow.clear();
                  }
                  if (L.Button("nopatrol_" + p.system, "Stand down"))
                      acts.push_back({ "patrol", "", "", "", "", "none", p.system });
              });
        L.Tooltip("setpatrol_" + p.system,
                  "Enemies mode fires on factions below the standing threshold. "
                  "Strangers mode spares listed pilots and factions. Separate names with commas or "
                  "enter 'none' to clear.");
    }
    if (leads)
    {
        L.Text("Use chat to patrol a system we hold or have a structure in.", hint);
        L.Text("/corp patrol <system> <ships> [design=<name>] [engage=<mode>]",
               TextStyle::Small().Wrap());
    }

    L.Divider();
    L.Text("Declared enemies", heading);
    if (corpView_.enemies.empty())
        L.Text("No enemies declared.", hint);
    for (const Proto::EnemyView& e : corpView_.enemies)
    {
        const bool corp = e.kind == "corp";
        L.Text(corp ? "[" + e.id + "] " + e.name : "Faction: " + e.name, TextStyle::Body().Wrap());
        if (leads && L.Button("noenemy_" + e.kind + e.id, "Remove enemy"))
            acts.push_back({ "enemy", corp ? e.id : e.name, "", "", "", "remove" });
    }
    if (leads)
    {
        controls(
            [&]
            {
                Ui::TextFieldOptions opt;
                opt.placeholder = "Faction or ticker";
                opt.maxLength = 32;
                const auto edit = L.TextField("enemy", corpEnemy_, opt);
                const auto name = Trim(corpEnemy_);
                if ((L.Button("setenemy", "Declare hostile", false, !name.empty()) ||
                     edit.submitted) &&
                    !name.empty())
                {
                    acts.push_back({ "enemy", name, "", "", "", "add" });
                    corpEnemy_.clear();
                }
            });
        L.Tooltip("setenemy", "Patrols and structures in enemies mode fire first on these ships. "
                              "Attacking a lawful faction first is still a crime.");
    }
    DrawLicencesHeld(L, leads);
    DrawOfficesHeld(L);
}

// The treasury (#509): what it holds, the pilot's deposit and, for an officer, withdrawal, and
// the ledger -- the last flows in and out, the automatic ones beside the pilots' own.
void Game::DrawTreasuryTab(Ui::Layout& L, bool leads, std::vector<Proto::CorpAct>& acts)
{
    using Ui::Box;
    using Ui::Size;
    using Ui::TextStyle;
    const Ui::Theme& t = Ui::CurrentTheme();
    const auto&      c = t.colors;
    const auto&      m = t.metrics;
    const bool       member = corpView_.Has(Lower(pilotName_));
    const double     wallet = snapshot_.player.money;
    const double     treasury = corpView_.treasury;
    L.Row(Box().GrowX().Gap(m.gap),
          [&]
          {
              auto balance = [&](std::string_view label, double credits, Color ink)
              {
                  L.Column(Box().GrowX(),
                           [&]
                           {
                               L.Text(label, TextStyle::Label());
                               L.Text(TextFormat("%.0f cr", std::floor(credits)),
                                      TextStyle::Strong().Tint(ink).Wrap());
                           });
              };
              balance("Your wallet", wallet, c.text);
              balance("Treasury", treasury, c.money);
          });
    std::string warning;
    L.Row(Box().GrowX().Gap(m.rowGap).Align(Ui::Align::Start, Ui::Align::Center),
          [&]
          {
              Ui::TextFieldOptions opt;
              opt.placeholder = "credits";
              opt.maxLength = 10;
              opt.width = Size::Grow(94.0f);
              opt.accept = [](char c) { return c >= '0' && c <= '9'; };
              L.TextField("treasuryAmount", corpAmount_, opt);
              const double amount = corpAmount_.empty() ? 0.0 : std::stod(corpAmount_);
              const bool   deposit = member && amount > 0 && amount <= wallet;
              const bool   withdraw = leads && amount > 0 && amount <= treasury;
              if (!member)
                  warning = "Only members can move funds.";
              else if (!corpAmount_.empty() && amount == 0)
                  warning = "Enter at least 1 cr.";
              else if (amount > wallet && (!leads || amount > treasury))
                  warning = leads ? "Amount exceeds both balances." : "Amount exceeds your wallet.";
              else if (amount > wallet)
                  warning = "Not enough credits to deposit.";
              else if (leads && amount > treasury)
                  warning = "Not enough credits to withdraw.";

              // Ignore a click if the amount changed since the frame the pilot saw.
              const std::string key = "/" + corpView_.id + "/" + corpAmount_;
              const bool        put = L.Button("deposit" + key, "Deposit", false, deposit);
              const bool        take = L.Button("withdraw" + key, "Withdraw", false, withdraw);
              L.Tooltip("deposit" + key, "Move credits from your wallet to the treasury for "
                                         "licences, offices, police and patrols.");
              L.Tooltip("withdraw" + key, leads ? "Move treasury credits to your wallet."
                                                : "Only the CEO or a director can withdraw.");
              if (put || take)
              {
                  acts.push_back({ put ? "deposit" : "withdraw", "", "", "", "", corpAmount_ });
                  corpAmount_.clear();
                  warning.clear();
              }
          });
    if (!warning.empty())
        L.Text(warning, TextStyle::Small().Tint(c.bad).Wrap());
    else if (!leads)
        L.Text("Only the CEO or a director can withdraw.", TextStyle::Small().Tint(c.dim).Wrap());

    // Keep both balances and the transfer controls visible while reading long entries.
    const float room = L.Area().width / L.ScaleFactor() - L.ScrollGutter();
    L.Scroll(Box().Id("ledger").Grow().Gap(m.rowGap),
             [&]
             {
                 L.Text("Ledger", TextStyle::Caption());
                 if (corpView_.ledger.empty())
                     L.Text("Nothing has gone in or out yet.",
                            TextStyle::Small().Tint(c.dim).Wrap());
                 for (const Proto::LedgerLine& line : corpView_.ledger)
                 {
                     L.Divider();
                     L.Row(Box().GrowX().Gap(m.rowGap).Align(Ui::Align::Start, Ui::Align::Center),
                           [&]
                           {
                               L.Text(Ago(line.at), TextStyle::Small().Tint(c.dim));
                               L.Spacer();
                               L.Text(TextFormat("%+.0f cr", line.amount),
                                      TextStyle::Strong().Tint(line.amount >= 0 ? c.good : c.bad));
                           });
                     L.Text(L.BreakLongWords(LedgerWhat(line), TextStyle::Body(), room),
                            TextStyle::Body().Wrap());
                 }
             });
}

// The licences this pilot's party holds (#509): a corporation's, or their own in none -- the
// system, who granted it, what it costs and until when -- with Renew, which buys one more period
// where it is granted: docked at the holder's station there.
void Game::DrawLicencesHeld(Ui::Layout& L, bool mayPay)
{
    using Ui::Box;
    using Ui::TextStyle;
    const Ui::Theme& t = Ui::CurrentTheme();
    if (corpView_.licences.empty())
        return;
    const float               room = L.Area().width / L.ScaleFactor() - L.ScrollGutter();
    const double              now = worldClock_.Now(GetTime());
    const Proto::LicenceView& here = snapshot_.player.licence;
    L.Divider();
    L.Text("Licences to build", TextStyle::Caption().Tint(t.colors.accent).Wrap());
    for (const Proto::LicenceView& l : corpView_.licences)
    {
        const std::string name = MapSystemName(l.system);
        const double      remaining = std::max(0.0, l.until - now);
        const bool        paid = l.state == "licensed";
        const bool        dockedThere =
            here.atHolder && snapshot_.systemId == l.system && here.holder == l.holder;
        const bool canRenew =
            mayPay && dockedThere && here.canPay && here.admitted && !PaidAhead(here, now);
        const std::string id = "renew/" + corpView_.id + "/" + l.system + "/" + l.holder;
        L.Column(Box().GrowX().Gap(t.metrics.rowGap),
                 [&]
                 {
                     L.Text(L.BreakLongWords(name, TextStyle::Strong(), room),
                            TextStyle::Strong().Wrap());
                     L.Text(L.BreakLongWords("Granted by " + l.holder, TextStyle::Small(), room),
                            TextStyle::Small().Tint(t.colors.dim).Wrap());
                     L.Text(paid ? TextFormat("Paid for %.1f more days", remaining / 86400.0)
                            : l.state == "unpaid"
                                ? TextFormat("Unpaid. Lapses in %.1f h", remaining / 3600.0)
                                : "Lapsed. You are trespassing.",
                            TextStyle::Body().Tint(paid ? t.colors.text : t.colors.bad).Wrap());
                     L.Text(TextFormat("%.0f cr every %.3g days", l.rent, l.periodDays),
                            TextStyle::Small().Tint(t.colors.money).Wrap());
                     if (L.Button(id, "Renew", false, canRenew))
                         SendAction(Proto::Act::BuyLicence{});
                     const std::string tip =
                         !mayPay || (dockedThere && !here.canPay)
                             ? "Only the CEO or a director can renew from the treasury."
                         : !dockedThere
                             ? "Dock at " + (l.where.empty() ? l.holder + "'s station" : l.where) +
                                   " in " + name + " to renew."
                         : !here.admitted       ? here.why
                         : PaidAhead(here, now) ? "Already paid for a full period."
                         : corpView_.id.empty() ? "Pay from your wallet."
                                                : "Pay from the treasury.";
                     L.Tooltip(id, tip);
                 });
    }
}

// The corporation's offices at NPC stations (#572): where, what they hold, and whether the
// rent is paid. Rented and closed with /corp office (or the agent's corp tool), docked there.
void Game::DrawOfficesHeld(Ui::Layout& L)
{
    using Ui::Box;
    using Ui::TextStyle;
    const Ui::Theme& t = Ui::CurrentTheme();
    if (corpView_.offices.empty())
        return;
    const float  room = L.Area().width / L.ScaleFactor() - L.ScrollGutter();
    const double now = worldClock_.Now(GetTime());
    L.Divider();
    L.Text("Offices", TextStyle::Caption().Tint(t.colors.accent));
    for (const Proto::OfficeView& o : corpView_.offices)
    {
        const bool   paid = o.state == "paid";
        const double remaining = std::max(0.0, o.until - now);
        L.Column(Box().GrowX().Gap(t.metrics.rowGap),
                 [&]
                 {
                     L.Text(L.BreakLongWords(o.station, TextStyle::Strong(), room),
                            TextStyle::Strong().Wrap());
                     L.Text(L.BreakLongWords(MapSystemName(o.system), TextStyle::Small(), room),
                            TextStyle::Small().Tint(t.colors.dim).Wrap());
                     L.Text(TextFormat("Volume used   %d / %d", o.held, o.units),
                            TextStyle::Body().Wrap());
                     L.Text(paid ? TextFormat("Paid for %.1f more days", remaining / 86400.0)
                            : o.state == "moving"
                                ? TextFormat("Station destroyed. Goods move in %.1f h",
                                             remaining / 3600.0)
                            : o.state == "unpaid" ? "Unpaid. Office locks soon."
                                                  : "Locked. Withdraw goods only.",
                            TextStyle::Body().Tint(paid ? t.colors.text : t.colors.bad).Wrap());
                     L.Text(TextFormat("%.0f cr every %.3g days", o.rent, o.periodDays),
                            TextStyle::Small().Tint(t.colors.money).Wrap());
                 });
    }
    L.Text("The treasury pays rent. The CEO or a director can dock at an empty "
           "office and use /corp office close.",
           TextStyle::Small().Tint(t.colors.dim).Wrap());
}

// What building in this system takes, offered where it is granted (#509): docked at the
// holder's station or structure here. Anywhere else it only says where to go.
void Game::DrawLicenceOffer(Ui::Layout& L)
{
    using Ui::TextStyle;
    const Ui::Theme&          t = Ui::CurrentTheme();
    const Proto::LicenceView& l = snapshot_.player.licence;
    if (l.holder.empty())
        return;  // nobody here asks for one
    const double now = worldClock_.Now(GetTime());
    L.Divider();
    L.Text("LICENCES", TextStyle::Label());
    if (!l.atHolder)
    {
        L.Text("Building in this system takes " + l.holder + "'s licence, " +
                   std::string(TextFormat("%.0f cr every %.3g days", l.rent, l.periodDays)) +
                   "; it is sold docked at " + (l.where.empty() ? "its stations" : l.where) + ".",
               TextStyle::Small().Tint(t.colors.dim).Wrap());
        return;
    }
    L.Field("Granted by", l.holder, t.colors.text);
    L.Field("Rent", TextFormat("%.0f cr every %.3g days", l.rent, l.periodDays), t.colors.money);
    const bool paid = l.state == "licensed";
    L.Field(l.party == "you" ? "Yours" : "Held by " + l.party,
            paid                  ? TextFormat("paid, %.0f h more", (l.until - now) / 3600.0)
            : l.state == "unpaid" ? TextFormat("UNPAID: lapses in %.0f h", (l.until - now) / 3600.0)
            : l.state == "trespass" ? std::string("LAPSED: what stands here trespasses")
                                    : std::string("none"),
            paid                ? t.colors.good
            : l.state == "none" ? t.colors.dim
                                : t.colors.bad);
    if (!l.admitted)
    {
        L.Text(l.why, TextStyle::Small().Tint(t.colors.bad).Wrap());
        return;
    }
    if (!l.canPay)
    {
        L.Text("Your corporation's CEO or a director pays its licences, from the treasury.",
               TextStyle::Small().Tint(t.colors.dim).Wrap());
        return;
    }
    if (PaidAhead(l, now))
    {
        L.Text("Already paid for a full period.", TextStyle::Small().Tint(t.colors.dim).Wrap());
        return;
    }
    if (L.Button("licence",
                 TextFormat("%s  %.0f cr", paid ? "Renew licence" : "Buy a licence", l.rent)))
    {
        SendAction(Proto::Act::BuyLicence{});
    }
    L.Tooltip("licence", "Building here requires a licence from the holder. "
                         "After the grace period, anyone may shoot your structures here, "
                         "and the holder may evict them.");
}

void Game::DrawTransfer(Ui::Layout& L, const Entity& structure)
{
    using Ui::Box;
    using Ui::TextStyle;
    const Ui::Theme& t = Ui::CurrentTheme();
    if (!CommandsFor(structure.GetOwner()))
        return;
    L.Divider();
    L.Text("HAND IT OVER", TextStyle::Label());
    L.Row(Box().GrowX().Gap(t.metrics.gap).Align(Ui::Align::Start, Ui::Align::Center),
          [&]
          {
              Ui::TextFieldOptions opt;
              opt.placeholder = "pilot or ticker";
              opt.maxLength = 32;
              L.TextField("transfer_to", structureTransfer_, opt);
              const std::string to = Trim(structureTransfer_);
              Proto::CorpAct    act;
              act.verb = "transfer";
              act.value = std::to_string(structure.GetId());
              if (L.Button("transfer_pilot", "To pilot", false, !to.empty()))
                  act.pilot = to;
              if (L.Button("transfer_corp", "To corporation", false, !to.empty()))
                  act.ticker = to;
              if (!act.pilot.empty() || !act.ticker.empty())
              {
                  SendCorpAct(act);
                  structureTransfer_.clear();
              }
          });
    L.Tooltip("transfer_pilot",
              "Hand it to a pilot who is online now, or to a corporation by its ticker. Its "
              "licence and what is owed on it, its storage and its rules of engagement go with "
              "it; the holder of this system must license the new owner, or it stays yours.");
}
