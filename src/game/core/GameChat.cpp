// Game -- the chat window (#347): the local channel of the system the ship is in, private
// lines to and from one pilot, and the server's operator. Presentation only; who hears what is
// the server's (sim/Chat.h). Part of the Game class; see Game.cpp.
#include "core/Game.h"

#include "sim/Chat.h"
#include "ui/Paint.h"
#include "ui/Theme.h"
#include "ui/Units.h"

#include <algorithm>
#include <cctype>
#include <ctime>
#include <string>

namespace
{
// How many lines the log keeps: an evening of talk, not a transcript.
constexpr size_t CHAT_KEEP = 300;

std::string Lower(std::string s)
{
    for (char& c : s)
        c = (char)std::tolower((unsigned char)c);
    return s;
}

// "HH:MM" in the player's own time.
std::string Clock(long long at)
{
    if (at <= 0)
        return std::string();
    const std::time_t t = (std::time_t)at;
    const std::tm*    tm = std::localtime(&t);
    if (tm == nullptr)
        return std::string();
    char buf[8];
    std::strftime(buf, sizeof(buf), "%H:%M", tm);
    return buf;
}
}  // namespace

// Keep both ends so a list of similar names stays useful.
std::string Game::PilotLabel(const std::string& name, float room)
{
    const auto style = Ui::TextStyle::Small();
    auto       width = [&](std::string_view text)
    { return Ui::MeasureString(style.face, Ui::Px(style.size), text).x; };
    if (name.size() <= 6 || width(name) <= room)
        return name;
    size_t cut = name.size() - 5;
    while (cut < name.size() && ((unsigned char)name[cut] & 0xC0) == 0x80)
        ++cut;
    const auto tail = name.substr(cut);
    return Ui::Ellipsize(std::string_view(name).substr(0, cut), room - width(tail), width) + tail;
}

void Game::AddChatLine(const Proto::ChatLine& line)
{
    // Whom /r answers: the last pilot to write to this one.
    if (line.channel == Chat::PRIVATE && !line.from.empty() &&
        Lower(line.from) != Lower(pilotName_))
        chatReplyTo_ = line.from;
    chatLines_.push_back(line);
    while (chatLines_.size() > CHAT_KEEP)
        chatLines_.pop_front();
}

void Game::ChatNotice(const std::string& text)
{
    Proto::ChatLine l;
    l.channel = Chat::NOTICE;
    l.text = text;
    l.at = (long long)std::time(nullptr);
    AddChatLine(l);
}

// A scripted line uses the same parser without disturbing an in-progress draft.
void Game::SendChat(const std::string& typed)
{
    Chat::Draft draft;
    draft.input = typed;
    draft.Update(chatReplyTo_);
    SubmitChat(draft.Prepare(!corpView_.id.empty()));
}

bool Game::SubmitChat(const Chat::Prepared& message)
{
    if (!message.error.empty())
    {
        ChatNotice(message.error);
        return false;
    }
    if (message.command)
        return CorpCommand(message.rest);
    if (!clientLink_)
        return false;
    clientLink_->Send(Proto::EncodeChatSay(message.say));
    return true;
}

void Game::DrawChatHistory(Ui::Layout& L, const std::string& me)
{
    using Ui::TextStyle;
    const auto& t = Ui::CurrentTheme();
    if (chatLines_.empty())
        L.Text("Nothing said yet. Enter to talk.", TextStyle::Small().Tint(t.colors.dim).Wrap());
    for (const Proto::ChatLine& l : chatLines_)
    {
        std::string s = Clock(l.at);
        if (!s.empty())
            s += "  ";
        Color c = t.colors.text;
        if (l.channel == Chat::LOCAL)
        {
            s += Tagged(l.from) + ": " + l.text;
            if (l.history)
                c = t.colors.dim;
            else if (Lower(l.from) == me)
                c = t.colors.titleText;
        }
        else if (l.channel == Chat::PRIVATE)
        {
            s += Lower(l.from) == me ? "to " + l.to + ": " + l.text
                                     : l.from + " (private): " + l.text;
            c = t.colors.accent;
        }
        else if (l.channel == Chat::CORP)
        {
            // The corporation's channel (#347); the
            // server's word on it -- who joined, who left
            // -- has no name.
            s += "[" + l.corp + "] " + (l.from.empty() ? l.text : l.from + ": " + l.text);
            c = l.from.empty() ? t.colors.dim : t.standing.friendly;
        }
        else if (l.channel == Chat::SERVER)
        {
            s += "SERVER: " + l.text;
            c = t.colors.warn;
        }
        else if (l.channel == Chat::NEWS)
        {
            // A replayed line says when, so a
            // day-old impact does not read as now.
            if (l.history)
            {
                s +=
                    "NEWS (" + Chat::AgeText((long long)std::time(nullptr) - l.at) + "): " + l.text;
                c = t.colors.dim;
            }
            else
            {
                s += "NEWS: " + l.text;
                c = t.colors.accent;
            }
        }
        else
        {
            s += l.text;
            c = t.colors.dim;
        }
        L.Text(s, TextStyle::Small().Tint(c).Wrap());
    }
}

// A roster can change between drawing a row and pressing it. The account is its hit key.
void Game::DrawChatPilots(Ui::Layout& L, const std::string& me, float width)
{
    using Ui::Box;
    using Ui::TextStyle;
    const auto& t = Ui::CurrentTheme();
    const float room = L.U(width - L.ScrollGutter()) - 2 * L.U(t.metrics.rowGap);
    const auto  recipient = Lower(chatDraft_.Prepare(!corpView_.id.empty()).say.to);
    L.Scroll(
        Box().Id("members").Grow().Gap(1),
        [&]
        {
            for (const auto& pilot : chatMembers_.pilots)
            {
                const std::string id = "member/" + pilot;
                const bool        self = Lower(pilot) == me;
                const bool        hover = !self && L.Hovered(id);
                const bool        selected = !recipient.empty() && Lower(pilot) == recipient;
                const auto        ink = self                ? t.colors.dim
                                        : hover || selected ? t.colors.accent
                                        : InMyCorp(pilot)   ? t.standing.friendly
                                                            : t.colors.text;
                L.Row(Box()
                          .Id(id)
                          .GrowX()
                          .Pad(t.metrics.rowGap, 2)
                          .Fill(hover ? t.colors.hover : Color{})
                          .Paint(selected ? Ui::PAINT_MARK : 0),
                      [&]
                      { L.Text(PilotLabel(Tagged(pilot), room), TextStyle::Small().Tint(ink)); });
                if (self)
                    continue;
                L.Tooltip(id, "Whisper to " + pilot);
                if (L.Clicked(id))
                {
                    if (chatDraft_.Whisper(pilot))
                    {
                        chatRoster_ = false;
                        L.TakeFocus("line");
                    }
                    else
                        ChatNotice("Keep this draft or clear it before starting a whisper.");
                }
            }
        });
}

void Game::DrawChatContent(const Ui::Frame& f)
{
    using Ui::Box;
    using Ui::Size;
    using Ui::TextStyle;
    const auto& t = Ui::CurrentTheme();
    const auto& m = t.metrics;
    auto&       L = chatLayout_;
    L.Begin(f);
    if (chatOpening_)
    {
        auto keys = Ui::ReadKeys();
        keys.enter = false;
        L.FeedKeys(keys);
        chatRoster_ = false;
    }

    const std::string me = Lower(pilotName_);
    const float       width = f.Area().width / L.ScaleFactor();
    const bool        split = width >= 374;
    const bool        roster = !split && chatRoster_;
    const float       rail = std::clamp(width * .36f, 136.0f, 232.0f);
    const auto        count = std::to_string(chatMembers_.pilots.size());
    const float       gap = m.rowGap;
    // The editor and channel line have a fixed footprint. Fit complete lines to the
    // remaining height now, even on the first frame after dragging the resize grip.
    const float room = f.Area().height - 2 * (L.U(m.buttonHeight) + L.U(gap));
    const float step = L.LinePx(TextStyle::Small());
    const float logHeight = std::max(1.0f, std::floor(room / step)) * step / L.ScaleFactor();
    bool        send = false;
    L.Column(
        Box().Grow().Gap(gap),
        [&]
        {
            L.Row(Box().Grow().Gap(m.gap),
                  [&]
                  {
                      if (!roster)
                      {
                          if ((f.Wheel() > 0.0f && L.Hovered("log")) ||
                              (f.Down() && L.Hovered("log~bar")))
                              chatFollow_ = false;
                          else if (L.ScrollAtEnd("log"))
                              chatFollow_ = true;
                          if (chatFollow_)
                              L.ScrollToEnd("log");
                          L.Column(Box().Grow().Align(Ui::Align::Start, Ui::Align::End),
                                   [&]
                                   {
                                       L.Scroll(
                                           Box().Id("log").GrowX().Height(Size::Fixed(logHeight)),
                                           [&] { DrawChatHistory(L, me); });
                                   });
                      }
                      if (split)
                          L.Column(Box().Width(Size::Fixed(rail)).Height(Size::Grow()).Gap(gap),
                                   [&]
                                   {
                                       L.Text("In system  " + count,
                                              TextStyle::Caption().Tint(t.colors.dim));
                                       DrawChatPilots(L, me, rail);
                                   });
                      else if (roster)
                          DrawChatPilots(L, me, width);
                  });

            const auto        dest = chatDraft_.Prepare(!corpView_.id.empty());
            const bool        direct = !dest.say.to.empty();
            const bool        corp = dest.say.channel == Chat::CORP;
            const bool        empty = chatDraft_.input.find_first_not_of(' ') == std::string::npos;
            const std::string channel = direct         ? "Private   " + dest.say.to
                                        : dest.command ? "Corporation command"
                                        : corp         ? "Corporation   " + corpView_.ticker
                                        : !empty && !dest.error.empty() ? "Command"
                                                                        : "Local";
            L.Row(
                Box()
                    .GrowX()
                    .Height(Size::Fixed(m.buttonHeight))
                    .Gap(gap)
                    .Align(Ui::Align::Start, Ui::Align::Center),
                [&]
                {
                    const auto size = Size::Fixed(t.fontSize.body);
                    const bool canReply =
                        empty && !chatReplyTo_.empty() && (split || corpView_.id.empty());
                    const bool canCorp = empty && !corpView_.id.empty();
                    const auto ink = direct ? t.colors.accent
                                     : corp ? t.standing.friendly
                                            : t.colors.text;
                    L.Row(Box()
                              .Width(size)
                              .Height(size)
                              .Icon(corp || dest.command ? Ui::Icon::Corp : Ui::Icon::Chat)
                              .Fill(ink),
                          [] {});
                    const float available = width - t.fontSize.body - gap - (split ? 0 : 94 + gap) -
                                            (canReply ? 72 + gap : 0) - (canCorp ? 72 + gap : 0);
                    L.Column(Box().Id("channel").GrowX(),
                             [&]
                             {
                                 L.Text(PilotLabel(channel, L.U(available)),
                                        TextStyle::Small().Tint(ink));
                             });
                    L.Tooltip("channel", channel);
                    if (canReply)
                        L.Column(Box().Width(Size::Fixed(72)),
                                 [&]
                                 {
                                     const auto id = "reply/" + chatReplyTo_;
                                     if (L.Button(id, "Reply"))
                                     {
                                         chatDraft_.input = "/r ";
                                         chatDraft_.Update(chatReplyTo_);
                                         L.TakeFocus("line");
                                     }
                                     L.Tooltip(id, "Reply to " + chatReplyTo_);
                                 });
                    if (canCorp)
                        L.Column(Box().Width(Size::Fixed(72)),
                                 [&]
                                 {
                                     if (L.Button("corp/" + corpView_.id, "Corp"))
                                     {
                                         chatDraft_.input = "/c ";
                                         L.TakeFocus("line");
                                     }
                                 });
                    if (!split)
                        L.Column(Box().Width(Size::Fixed(94)),
                                 [&]
                                 {
                                     if (L.Button("roster",
                                                  roster ? "Messages" : "Pilots  " + count, roster))
                                         chatRoster_ = !roster;
                                 });
                });
            L.Row(Box().GrowX().Gap(m.gap).Align(Ui::Align::Start, Ui::Align::Center),
                  [&]
                  {
                      Ui::TextFieldOptions opt;
                      opt.placeholder = "Enter to chat";
                      opt.maxLength = Chat::MAX_CHARS;
                      opt.cyrillic = true;
                      const auto edit = L.TextField("line", chatDraft_.input, opt);
                      if (edit.changed)
                          chatDraft_.Update(chatReplyTo_);
                      send = edit.submitted &&
                             chatDraft_.input.find_first_not_of(' ') != std::string::npos;
                      L.Column(Box().Width(Size::Fixed(72)),
                               [&]
                               {
                                   const auto message = chatDraft_.Prepare(!corpView_.id.empty());
                                   if (L.Button("send", "Send", Ui::ButtonRole::Primary,
                                                message.error.empty()))
                                       send = true;
                                   if (!empty && !message.error.empty())
                                       L.Tooltip("send", message.error);
                               });
                  });
        });
    L.End();
    L.Draw();
    if (send)
    {
        if (SubmitChat(chatDraft_.Prepare(!corpView_.id.empty())))
            chatDraft_ = {};
        else
            desk_.KeyboardFocus().Take(f.Id(), "line");
        chatRoster_ = false;
        chatFollow_ = true;
    }
}
