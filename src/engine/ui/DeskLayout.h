#pragma once

#include "raylib.h"  // Rectangle, Vector2: plain structs, nothing here draws
#include "ui/Icon.h"
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

// The half of the window manager that a test can hold (#297): which windows exist, which
// is in front of which, who owns the mouse this frame, what Esc closes, and where everything
// is kept between sessions. No raylib drawing call and no input call is made here -- the
// caller hands in the mouse and the screen size, so every rule below is a function of its
// arguments. `Desk` is the half that reads the mouse and draws.
namespace Ui
{

// Bottom to top. A window on a higher layer is in front of every window on a lower one,
// whatever order they were raised in; within a layer the last one raised is in front.
enum class Layer
{
    World,    // reserved: the world view itself is whatever no window claims
    Panels,   // the windows a player arranges: status, overview, radar...
    Screen,   // something that covers the world view: the map, the sensor screen, a station
    Modal,    // above the screens: the menu bar that opens them
    Popup,    // the context menu
    Overlay,  // F10's panel and the loss report, never treated
    Session,  // full-screen game menu, even above reports arriving while it is open
};

// The corner or edge a window keeps its distance from. A window on the right stays on the
// right when the screen gets wider, which an absolute position cannot do.
enum class Anchor
{
    TopLeft,
    Top,  // horizontally: from the centre
    TopRight,
    BottomLeft,
    Bottom,
    BottomRight,
};

// What Esc does to a window when it is the top one open.
enum class EscRule
{
    Close,     // closes it
    Ignore,    // passes over it to the next one down (the menu bar)
    Block,     // stops there and closes nothing: leaving a station is an order to the server
    Fallback,  // a full-screen menu: closes as usual, opens when nothing else takes Esc
};

// The menu and the open window share their symbol. The game orders the groups.
struct MenuStyle
{
    Icon        icon = Icon::Module;
    int         group = 0;
    std::string shortName{};
};

struct WindowSpec
{
    std::string id;         // stable: the key for persistence and the menu bar
    std::string menuLabel;  // its button on the menu bar; empty for none
    std::string menuTip;    // what the button says when the cursor rests on it: its key
    Layer       layer = Layer::Panels;
    Anchor      anchor = Anchor::TopLeft;
    // Distance from the anchor (x, y) and size (width, height), in layout units: pixels at
    // a UI scale of 1 (SetUnit). Zero size means the desk does not place it: its owner says
    // where it is every frame (SetRect), in pixels.
    Rectangle place{ 0.0f, 0.0f, 0.0f, 0.0f };
    EscRule   esc = EscRule::Close;
    bool      persist = false;  // its place and open state are kept per account
    // Whether a saved "open" is given back next session. Its place is kept either way; a
    // settings window is something opened for a moment, and finding it open on the next
    // login is finding it in the way (#364).
    bool    reopen = true;
    bool    resizable = false;         // a saved size is restored only if the player could make one
    Vector2 minSize{ 160.0f, 96.0f };  // units; a resizable window is never made smaller
    // While it is open, every window on a lower layer is hidden: it is drawn over the whole
    // view, and a panel showing through it is a panel nobody can use and that hides part of
    // it (the map, the sensor screen, the station).
    bool covers = false;
    // A surface whose edges a dragged window snaps to (the menu bar). A placed window always
    // is one; a surface that covers the view or comes and goes under the cursor is not.
    bool snapTarget = false;
    // Where it belongs: empty for everywhere, otherwise a context the game turns on and off
    // ("docked", "space"). Out of its context a window is closed and not on the menu bar --
    // a market is the station's, an overview is space's -- and whether it was open is
    // remembered, saved as it was, and given back when the context returns.
    std::string context;
    // Starts as a tab of this window (its id), at that window's place: a default layout that
    // tiles rather than piles, such as the station's market and hangar (#364). Only a
    // default -- a saved layout that names the window decides, and the player can pull the
    // tab out. Either window may be registered first.
    std::string tabOf;
    // At its default Bottom anchor, fit the gap left by other windows each frame.
    // The fitted rectangle is temporary until the player places the window.
    bool      fitBottom = false;
    MenuStyle menu{};
    // A standalone instrument leaves the world visible behind its controls. A stack
    // or a collapsed window needs its usual frame to tell the pilot what is there.
    bool instrument = false;
    // A compact instrument that can open out into a regular window. Its saved size
    // tells the two views apart, even after a change of screen or scale.
    Vector2 expandedSize{};
    // An alternate default offset from the same anchor while this context is active.
    // The window remains available in both places. A player's placement takes precedence.
    std::string offsetContext;
    Vector2     contextOffset{ 0.0f, 0.0f };
};

// The smallest move, no longer than `reach` on either axis, that lays an edge of one of
// `moving` on an edge of the screen or of one of `others` -- beside it or in line with it.
// Each axis is decided on its own, so a window can snap into a corner. Pure: the drag and
// the tests call the same thing.
Vector2 SnapOffset(const std::vector<Rectangle>& moving, const std::vector<Rectangle>& others,
                   float screenW, float screenH, float reach);
// Two windows share an edge: one ends where the other begins, and they overlap along it.
bool Touching(Rectangle a, Rectangle b);
// Two windows cover some of the same ground; sharing an edge is not overlapping.
bool Overlapping(Rectangle a, Rectangle b);
// Where a window of `want`'s size can stand on the screen without covering any of `others`:
// `want` itself if it is free, otherwise the nearest of the places a player would choose --
// `gap` beside, above or below one of the others, in line with one of its edges, or in a
// corner. False, and `out` is `want`, if there is no such place.
bool FreeSpot(Rectangle want, const std::vector<Rectangle>& others, float screenW, float screenH,
              float gap, Rectangle& out);
// FreeSpot's place if there is one; otherwise the place on the screen that covers the least
// of `others`.
Rectangle LeastCovering(Rectangle want, const std::vector<Rectangle>& others, float screenW,
                        float screenH, float gap);

class DeskLayout
{
public:
    static constexpr int NONE = -1;
    static constexpr int VERSION = 1;  // of ui_layout.json; a newer one is not read

    // Registers a window and returns its handle; NONE if the id is already taken.
    int               Add(const WindowSpec& spec, bool open);
    int               Find(const std::string& id) const;
    int               Count() const { return (int)entries_.size(); }
    const WindowSpec& Spec(int h) const { return entries_[h].spec; }

    bool IsOpen(int h) const { return entries_[h].open; }
    // Out of its context, opening a window only promises to open it when the context returns.
    void SetOpen(int h, bool open);
    void Raise(int h);      // to the front of its layer
    void SelectTab(int h);  // the player brings an open tab forward and keeps it there

    // Turns a context on or off (WindowSpec::context). Off, its open windows close and are
    // remembered; on, they open again where they were. Nothing saved changes either way: a
    // context is where the player is, not something they arranged. Every context is off
    // until it is turned on.
    void SetContext(const std::string& name, bool active);
    bool ContextActive(const std::string& name) const;
    bool Available(int h) const;  // in a context that is on, or in none

    // Every window, bottom to top: by layer, then by when it was raised.
    std::vector<int> Order() const;
    // Open, but under something on a higher layer that covers the view: not drawn, and
    // never under the cursor.
    bool Covered(int h) const;

    // The screen the windows are placed on; a change re-places every placed window from
    // its anchor, so a resolution change keeps each one at its edge.
    void SetScreen(float width, float height);
    // How many pixels a layout unit is: the UI scale (#297). A change re-places every placed
    // window, so a larger interface has larger windows; what is saved stays in units, and
    // a layout made at one scale is the same layout at another.
    void      SetUnit(float pixels);
    float     Unit() const { return unit_; }
    Rectangle Rect(int h) const { return entries_[h].rect; }
    // Where a window is now: dragged, or drawn somewhere its owner decided. Keeps its anchor;
    // a placed window is kept reachable.
    void SetRect(int h, Rectangle r);
    // The player is dragging its corner: a new size with the top left kept, no smaller than
    // the spec's minimum and no larger than the screen.
    void Resize(int h, float width, float height);
    // A drag has ended: the window takes the anchor nearest to where it was left, so it
    // stays in that corner from then on.
    void Settle(int h);
    void Reset();  // every placed window back where its spec puts it, tabs in their stacks

    // A window that opens where its spec puts it is first made to end on the screen if it
    // can be resized, then, if it is over a window already shown on its layer, moves to the
    // nearest free place (FreeSpot), `SetGap` units from its neighbour -- or, with no room
    // anywhere, to where it hides least -- and stays there. The places in the specs are
    // chosen for one screen at one scale; this is what keeps a settings window from opening
    // on top of the missions at another, or a radar from running off the bottom of a larger
    // interface. What opened first keeps its place. A window the player has placed is never
    // moved: the rule is for where the game puts things, not where the player did. Once a
    // frame, after the screen and the unit are known.
    void SetGap(float units) { gapUnits_ = units; }
    void Arrange();

    // The open window in front at a point, or NONE for the world.
    int HitTest(Vector2 p) const;
    // Chooses this frame's owner of the mouse. A press keeps it until every button is up,
    // so a drag that leaves the window it started in is still that window's drag, and a
    // window opened under a held button does not take it over.
    int UpdateOwner(Vector2 mouse, bool anyButtonDown);
    int Owner() const { return owner_; }

    // Esc: the top window whose rule is Close is closed and returned. A Block stops the
    // search, Ignore is passed over, and so is a pinned window: it was put there to stay.
    // At the end, open a registered Fallback. NONE if no window took Esc.
    int Escape();
    // A window can offer to cancel a pending edit even when pinned. Find out
    // which window would receive Esc before changing any open state.
    int EscapeTarget(int includePinned = NONE) const;

    // --- Window behaviour (#297) ----------------------------------------------------------
    // Every placed window has all of it; a spec asks for none of it.
    //
    // A *frame* is what the player sees as one window: a window on its own, or a stack of
    // them sharing one place and shown as tabs. A *group* is frames snapped edge to edge,
    // which move together. Both are remembered, not worked out from where things are: a
    // group stays a group when one of its windows is collapsed and no longer touches the
    // next, and two windows that merely happen to touch are not one.

    // The title bar's height in units, for a collapsed window and for dropping onto a title;
    // how near (units) a dragged edge has to come to another to snap to it.
    void SetTitleHeight(float units) { titleUnits_ = units; }
    void SetSnapDistance(float units) { snapUnits_ = units; }

    // Pinned: not moved by a drag, not resized, not torn out of its stack, not closed by Esc.
    // Collapsed: only the title bar is shown; the size is kept for when it opens out. Both
    // belong to the frame, so they apply to every tab of a stack.
    bool Pinned(int h) const { return entries_[h].pinned; }
    void SetPinned(int h, bool pinned);
    bool Collapsed(int h) const { return entries_[h].collapsed; }
    void SetCollapsed(int h, bool collapsed);
    bool Instrument(int h) const;
    bool CanToggleSize(int h) const;
    void ToggleSize(int h);  // keep the anchor and remember a custom full size for this session

    // The windows of h's frame, in tab order, open or not; just {h} when it is on its own.
    std::vector<int> FrameOf(int h) const;
    // The open windows of h's frame in tab order: what its tab strip shows.
    std::vector<int> Tabs(int h) const;
    // The tab in front: the open window of h's frame raised last. NONE if none is open.
    int ActiveTab(int h) const;
    // Drawn and under the cursor: open, not covered, and the tab in front of its frame.
    bool Shown(int h) const;
    // h (with its whole frame) becomes tabs of onto's frame, in front, at onto's place.
    // Refused (false) for a window that is not placed, onto another layer, or onto itself.
    bool Stack(int h, int onto);
    // h leaves its stack and its group, where it is; a stack left with one window is none.
    void Unstack(int h);
    // Every window that moves with h, h's frame included.
    std::vector<int> Group(int h) const;
    // h's frame leaves its group, where it is.
    void Ungroup(int h);

    // A drag of h's title bar. `alone` takes h's frame out of its group first (the player
    // held Shift); a group with a pinned window in it does not move, so h leaves it the same
    // way. False if h is pinned: nothing moves.
    bool BeginMove(int h, bool alone);
    bool Moving() const { return move_.h != NONE; }
    int  MovingWindow() const { return move_.h; }
    // h's top left would be here: everything moving goes by as much, snapped to an edge
    // within reach.
    void MoveTo(Vector2 topLeft);
    // The drag is let go with the cursor at `mouse`. Over another window's title bar, a
    // single frame is stacked onto it (and that window is returned); otherwise whatever it
    // now touches joins its group, and the group takes one anchor so that it keeps together
    // when the screen changes. NONE when nothing was stacked.
    int EndMove(Vector2 mouse);
    // The window whose title bar the cursor is over, that the frame being moved would be
    // stacked onto if it were let go here; NONE if none, or if a whole group is moving.
    int DropTarget(Vector2 mouse) const;

    // Something kept per account moved, opened or closed since the last call.
    bool TakeChanged();

    // One account's windows: { id: { open, anchor, offset, size, pinned, collapsed, group,
    // stack, tab, front } }; a group or a stack is named by the id of one of its windows.
    // Load ignores an unknown id or a field of the wrong type, keeps every window reachable,
    // and forgets a group or a stack that comes back with one window in it.
    nlohmann::json Save() const;
    void           Load(const nlohmann::json& windows);

    // The file holds every account that played on this machine. Read refuses a file from
    // a newer build (and says so), and is otherwise content with nothing to read; Write
    // replaces one account and keeps the rest. With nothing under `account`, Read takes what
    // is under `fallback`, if that is given: a key that has changed shape (#427).
    static bool ReadFile(const nlohmann::json& file, const std::string& account, DeskLayout& into,
                         std::string& error, const std::string& fallback = std::string());
    static void WriteFile(nlohmann::json& file, const std::string& account, const DeskLayout& from);

    static const char* AnchorName(Anchor a);

private:
    struct Entry
    {
        WindowSpec spec;
        bool       open = false;
        int        z = 0;
        Anchor     anchor = Anchor::TopLeft;
        Vector2    offset{ 0.0f, 0.0f };
        Vector2    size{ 0.0f, 0.0f };
        Vector2    lastFull{};  // the size before switching to the compact view
        Rectangle  rect{ 0.0f, 0.0f, 0.0f, 0.0f };
        int        stack = 0;  // 0: alone; otherwise every window with the same number
        int        tab = 0;    // its place in the stack's tab strip
        int        group = 0;  // 0: in no group
        bool       pinned = false;
        bool       collapsed = false;
        bool       held = false;  // open, but out of its context: opens when it returns
        bool       seek = false;  // has just opened: Arrange looks for room for it
    };
    bool AtDefault(const Entry& e) const;  // where its spec puts it, alone
    bool FitsBottom(const Entry& e) const;
    bool FitsPreset(const Entry& e) const;
    // With a trial window, only ask if its proposed place leaves the minimum width free.
    bool FitBottom(int h, int trial = NONE, Rectangle proposed = {});
    void StackDefaults(int h);  // h's WindowSpec::tabOf, and any that name h

    bool      Placed(const Entry& e) const { return e.spec.place.width > 0.0f; }
    void      Place(Entry& e) const;    // rect from anchor, offset and size, kept reachable
    void      Unplace(Entry& e) const;  // offset from rect, for the anchor it has
    Rectangle Reachable(Rectangle r) const;
    float     TitlePx() const { return titleUnits_ * unit_; }
    Anchor    AnchorFor(Rectangle r) const;
    void      SettleAll(const std::vector<int>& windows);  // one anchor for all of them
    void      Dissolve();                                  // a stack or a group of one is none
    void      Touched(const Entry& e);  // something kept per account may have changed

    struct Move
    {
        int                    h = NONE;
        std::vector<int>       windows;  // everything that moves, h's frame included
        std::vector<Rectangle> start;    // where each was when the drag began
    };

    std::vector<Entry> entries_;
    int                nextZ_ = 0;
    float              screenW_ = 1280.0f, screenH_ = 720.0f;
    float              unit_ = 1.0f;
    // The screen and scale a loaded layout was kept at ("_screen" in the file; 0 for an older
    // file, which is judged by nothing). The first Arrange after a load compares them with now
    // and, if they differ, lets every open window at its default place find room again (#649).
    float                    savedScreenW_ = 0.0f, savedScreenH_ = 0.0f, savedUnit_ = 0.0f;
    bool                     judge_ = false;
    int                      owner_ = NONE;
    bool                     captured_ = false;
    bool                     changed_ = false;
    float                    titleUnits_ = 26.0f;
    float                    snapUnits_ = 12.0f;
    float                    gapUnits_ = 8.0f;
    int                      nextStack_ = 0, nextTab_ = 0, nextGroup_ = 0;
    Move                     move_;
    std::vector<std::string> contexts_;  // the ones that are on
};

}  // namespace Ui
