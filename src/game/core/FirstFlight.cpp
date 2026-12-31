// First flight (#342, #649, #712). The host supplies the facts about a capital.
// A new pilot has no standing yet, so the station symbols stay neutral.
#include "core/FirstFlight.h"

#include "core/Faction.h"
#include "ui/Layout.h"
#include "ui/Paint.h"
#include "ui/Theme.h"

#include <algorithm>
#include <string>

namespace FirstFlight
{
std::optional<Proto::ChooseStart> Choices(Ui::Layout& L, const Proto::Starts& starts)
{
    using Ui::Box;
    using Ui::Size;
    using Ui::TextStyle;
    const auto& t = Ui::CurrentTheme();
    const auto& m = t.metrics;
    const float width = L.Area().width / L.ScaleFactor();
    const bool  manual = !starts.randomOnly &&
                         std::any_of(starts.options.begin(), starts.options.end(),
                                     [](const auto& option) { return !option.system.empty(); });
    const bool  compact = width < 600;
    const bool  shortScreen = L.Area().height / L.ScaleFactor() < 470;
    const float side = t.fontSize.heading;
    const float gap = m.gap;
    const auto  muted = TextStyle::Small().Tint(t.colors.dim).Wrap();
    std::optional<Proto::ChooseStart> choice;
    auto                              icon = [&](Ui::Icon glyph, float size, Color color)
    {
        L.Row(Box().Width(Size::Fixed(size)).Height(Size::Fixed(size)).Icon(glyph).Fill(color),
              [] {});
    };

    L.Column(
        Box().Grow().Gap(gap),
        [&]
        {
            L.Row(Box().GrowX().Gap(m.padding * 2).Align(Ui::Align::Start, Ui::Align::Center),
                  [&]
                  {
                      icon(Ui::Icon::Ship, compact ? side : 1.65f * side, t.colors.instrument);
                      if (compact)
                          L.Text(manual ? "Choose your start" : "First flight",
                                 TextStyle::Title().Wrap());
                      else
                          L.Subject(manual ? "Choose a starting system" : "Ready to launch",
                                    "First flight");
                  });
            L.Divider();
            if (manual)
            {
                L.Scroll(
                    Box().Id("capitals").Grow(),
                    [&]
                    {
                        for (const auto& option : starts.options)
                        {
                            if (option.system.empty())
                                continue;
                            const std::string id = "start/" + option.system;
                            const bool        over = L.Hovered(id);
                            FactionId         faction = Factions::Unaffiliated();
                            Factions::Find(option.owner, faction);
                            const auto  ink = over ? t.colors.titleText : t.colors.text;
                            const auto  location = option.station + "  /  " + FactionName(faction);
                            const float pad = m.padding;
                            const float end = compact ? t.fontSize.body : 74;
                            const float available =
                                width - L.ScrollGutter() - 2 * pad - side - end - 2 * gap;
                            const float left = compact ? available : 0.39f * (available - gap);
                            const float right = compact ? available : available - left - gap;
                            auto        name = [&]
                            {
                                L.Text(L.BreakLongWords(option.name, TextStyle::Title(), left),
                                       TextStyle::Title().Tint(ink).Wrap());
                                L.Text(L.BreakLongWords(location, muted, left), muted);
                            };
                            auto facts = [&]
                            {
                                L.Text(L.BreakLongWords(option.about, TextStyle::Body(), right),
                                       TextStyle::Body().Wrap());
                            };
                            L.Row(Box()
                                      .Id(id)
                                      .GrowX()
                                      .Gap(gap)
                                      .Pad(pad, shortScreen ? pad : pad * 1.5f)
                                      .Align(Ui::Align::Start, Ui::Align::Center)
                                      .Fill(over ? t.colors.hover : Color{})
                                      .Paint(over ? Ui::PAINT_MARK : 0),
                                  [&]
                                  {
                                      icon(Ui::Icon::Station, side,
                                           over ? t.colors.accent : t.colors.dim);
                                      if (compact)
                                          L.Column(Box().GrowX().Gap(m.rowGap),
                                                   [&]
                                                   {
                                                       name();
                                                       facts();
                                                   });
                                      else
                                      {
                                          L.Column(Box().Width(Size::Fixed(left)).Gap(m.rowGap),
                                                   name);
                                          L.Column(Box().GrowX(), facts);
                                      }
                                      L.Row(Box()
                                                .Width(Size::Fixed(end))
                                                .Gap(m.rowGap)
                                                .Align(Ui::Align::End, Ui::Align::Center),
                                            [&]
                                            {
                                                if (!compact)
                                                    L.Text("Start", TextStyle::Caption().Tint(ink));
                                                icon(Ui::Icon::Next, t.fontSize.body, ink);
                                            });
                                  });
                            if (L.Clicked(id))
                                choice = Proto::ChooseStart{ option.system };
                            L.Divider();
                        }
                    });
            }
            else
                L.Scroll(Box().Id("assigned").Grow(),
                         [&]
                         {
                             L.Text("The server will choose a starting system for you.",
                                    TextStyle::Body().Wrap());
                         });
            L.Row(Box().GrowX().Gap(gap).Align(Ui::Align::End, Ui::Align::Center),
                  [&]
                  {
                      if (manual && !compact)
                          L.Text("Select a system above or let the server choose.", muted);
                      if (!compact)
                          L.Spacer();
                      L.Column(Box().Width(compact ? Size::Grow() : Size::Fixed(188)),
                               [&]
                               {
                                   if (L.Button("randomStart", manual ? "Random start" : "Begin",
                                                manual ? Ui::ButtonRole::Normal
                                                       : Ui::ButtonRole::Primary,
                                                true, Ui::Icon::Map))
                                       choice = Proto::ChooseStart{};
                               });
                  });
        });
    return choice;
}
}  // namespace FirstFlight
