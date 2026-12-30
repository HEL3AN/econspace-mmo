// The scanner (#346). A signature can be known before its layout arrives, or outlive
// the object for a snapshot. Only the server's visible contacts can become targets.
#include "core/Game.h"

#include "sim/Overview.h"
#include "ui/Units.h"
#include "raymath.h"

#include <algorithm>
#include <string>

void Game::DrawScannerContent(const Ui::Frame& f)
{
    using Ui::Align;
    using Ui::Box;
    using Ui::Face;
    using Ui::Size;
    using Ui::TextStyle;
    const auto&       t = Ui::CurrentTheme();
    const auto&       m = t.metrics;
    const auto&       c = t.colors;
    Ui::Layout&       L = scannerLayout_;
    const auto&       pilot = snapshot_.player;
    const auto&       scan = pilot.scan;
    const double      left = scan.until - worldClock_.Now(GetTime());
    const bool        running = left > 0 && scan.seconds > 0;
    const bool        flying = mode_ == GameMode::Flying && !pilot.docked;
    const bool        canScan = flying && pilot.warpPhase == 0;
    const bool        here = layout_.systemId == snapshot_.systemId;
    const std::string key = "scan/" + snapshot_.systemId;
    const TextStyle   code{ Face::Numbers, t.fontSize.label, c.dim };

    auto destination = [&](const std::string& id)
    {
        for (const auto& si : universe_.systems)
            if (si.id == id)
                return si.name;
        // An internal system id is never a substitute for an uncharted name (#427).
        return std::string("an uncharted system");
    };

    auto pass = [&]
    {
        if (running)
        {
            L.Row(Box().GrowX().Align(Align::Start, Align::Center),
                  [&]
                  {
                      L.Text("Scanning", TextStyle::Strong());
                      L.Spacer();
                      L.Text(TextFormat("%.1f s", left),
                             { Face::Numbers, t.fontSize.body, c.accent });
                  });
            L.Bar((float)(1 - left / scan.seconds), c.accent);
            return;
        }
        const char* label = !flying             ? "Undock to scan"
                            : !canScan          ? "Wait for warp to end"
                            : scan.sigs.empty() ? "Scan system"
                                                : "Scan again";
        if (L.Button(key, label, Ui::ButtonRole::Primary, canScan, Ui::Icon::Scanner))
            SendAction(Proto::Act::Scan{});
        L.Tooltip(key, "A pass covers the whole system. Scan again to resolve partial signals.");
    };

    auto signal = [&](const Proto::SignatureView& g)
    {
        if (g.progress < 1)
        {
            // A field may reveal its material before it reveals an object (#617).
            // Never round a partial signal up to a completed pass.
            L.Row(Box().GrowX().Gap(m.gap).Align(Align::Start, Align::Center),
                  [&]
                  {
                      L.Text(g.code, code);
                      L.Column(Box().GrowX(),
                               [&]
                               {
                                   L.Text(g.matter.empty() ? "Unresolved" : g.matter,
                                          TextStyle::Body().Wrap());
                               });
                      L.Text(TextFormat("%d%%", (int)(g.progress * 100)),
                             { Face::Numbers, t.fontSize.body, c.accent });
                  });
            L.Bar(g.progress, c.accent);
            return;
        }

        // Target uses the current snapshot, while a layout delta can already have
        // removed the proxy. A stale hit must leave the pilot's previous target alone.
        Entity* contact =
            here && g.id > 0 && layout_.byId.count(g.id) ? FindEntityById(g.id) : nullptr;
        const auto& objects = snapshot_.entities;
        const auto  it = std::find_if(objects.begin(), objects.end(),
                                      [&](const Proto::EntitySnapshot& e) { return e.id == g.id; });
        if (!contact || it == objects.end())
        {
            L.Row(Box().GrowX().Align(Align::Start, Align::Center),
                  [&]
                  {
                      L.Text(g.code, code);
                      L.Spacer();
                      L.Text("Unavailable", TextStyle::Label());
                  });
            return;
        }

        const std::string name = Overview::LabelOf(*it);
        const std::string range = Ui::Distance(Vector2Distance(pilot.pos, it->pos));
        std::string       detail = g.dest.empty() ? g.kind : "To " + destination(g.dest);
        for (const auto* part : { &g.matter, &g.richness, &g.phase })
            if (!part->empty())
                detail += ", " + *part;

        // A click belongs to the contact that was shown, even if another signature
        // takes its place between frames. The whole row is the selection control.
        const std::string id = key + "/" + std::to_string(g.id);
        const bool        chosen = selected_ == contact;
        const bool        hot = L.Hovered(id);
        L.Row(Box().Id(id).GrowX().Gap(m.gap).Pad(0, m.rowGap).Align(Align::Start, Align::Center),
              [&]
              {
                  L.Open(Box()
                             .Width(Size::Fixed(m.rowMark))
                             .Height(Size::Grow())
                             .Fill(chosen ? c.accent
                                   : hot  ? c.dim
                                          : Color{}));
                  L.Close();
                  L.Column(Box().GrowX(),
                           [&]
                           {
                               L.Text(name,
                                      TextStyle::Strong().Tint(hot ? c.accent : c.text).Wrap());
                               L.Text(g.code + "  " + detail, TextStyle::Label().Wrap());
                           });
                  L.Column(Box().Align(Align::End, Align::Center),
                           [&]
                           {
                               L.Text(range, { Face::Numbers, t.fontSize.body, c.text });
                               L.Text(chosen ? "Selected" : "Select",
                                      TextStyle::Label().Tint(chosen ? c.good : c.accent));
                           });
              });
        L.Tooltip(id, name + "  /  Click to select, right-click for actions");
        if (L.Clicked(id))
        {
            selected_ = contact;
            ShowSelection();
        }
        else if (hot && f.Pressed(MOUSE_BUTTON_RIGHT))
            OpenContextMenu(contact);
    };

    L.Begin(f);
    L.Column(Box().Grow().Gap(m.gap),
             [&]
             {
                 pass();
                 L.Divider();
                 L.Scroll(Box().Id(key + "/results").Grow().Gap(m.gap),
                          [&]
                          {
                              if (scan.sigs.empty())
                                  L.Text(running ? "Searching for signals..."
                                                 : "No signals yet. Scan for wormholes, hidden "
                                                   "bases and rich belts.",
                                         TextStyle::Label().Wrap());
                              for (const auto& g : scan.sigs)
                                  signal(g);
                          });
             });
    L.End();
    L.Draw();
}
