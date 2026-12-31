# The client's interface

How a window is declared, laid out, themed and given the mouse. The design and its
reasons are in issue #297; this is the part a new screen needs. Everything named here
lives in `src/engine/ui/`.

The design system (#697) extends the window framework (#297). A screen supplies content
and actions, the widget library decides how to present them, and a theme supplies the
visual values. They all use the same desk, including after a theme or scale change.

## The pieces

| Piece | File | What it is for |
|---|---|---|
| Theme | `Theme.h`, `data/ui_themes/*.json` | every colour, gap, radius, font size and typeface, by name; switchable |
| Paint | `Paint.h` | what a theme's renderer tokens draw: cut and rounded corners, glow, shadow, dashes, stripes, the blur |
| Scale | `Theme.h` (`Ui::Scale`, `Ui::Px`) | how many pixels a layout unit is |
| Fonts | `Fonts.h` | the typeface, rasterised at each size it is used at |
| Desk | `Desk.h`, `DeskLayout.h` | which windows exist, where, which is in front, who has the mouse, Esc |
| Window | `Window.h` | the frame: title bar or tab strip, pin, collapse and close buttons, resize grip |
| Layout | `Layout.h` | rows, columns, text and widgets inside a window, solved by Clay |

## Choosing components

Start with what a pilot is doing. In a dense list, keep rows short and numbers aligned.
Give the selected object room to explain itself in the details pane. A change of selection
should leave the controls for acting on it in reach.

| Intent | Component | Example in the client |
|---|---|---|
| Identify what the details describe | `Subject(name, context)` sets the context in the caption face above a wrapping name in the heading face | Station and role, good and tier, hull and berth, mission and board |
| Read a value | `Field(label, value, color)` puts the value at the far edge | Volume, fee, estimated cost |
| Read a fraction | `Gauge(label, fraction, color, note)` pairs tabular digits with a bar, with an optional short note | The same shield reading on Status and Target |
| Switch windows | `WindowSwitch` marks open windows with a leading stripe. In EconSpace the stripe brightens for the visible tab | The menu uses the desk's slots and fits them to the screen |
| Choose one view | `Tabs` inside a window, or a stack on the desk | Active missions and offers, or the windows at a station |
| Reflect a continuing state | `ButtonRole::Selected` highlights the command and its label. The boolean button overload selects this role when true | The manoeuvre the ship is flying |
| Commit a choice | `ButtonRole::Primary` adds a leading rule in EconSpace. Solid buttons use `accent` with `onAccent` text | Dock, accept a mission, buy the specified quantity, apply a fit |
| Offer another action | `ButtonRole::Normal`, the default | Undock or buy the maximum instead of the chosen amount |

Use one primary action per decision. Keep bulk operations, destructive alternatives
and overrides secondary. A disabled command loses its emphasis and cannot report a click.
Every role uses the same wrapping, input gate and theme corners. Use a word or shape
alongside colour so a setting or status remains legible without distinguishing hues.

Pass an optional `Icon` to `Layout::Button` for a command with a symbol and a
mixed-case label. The entire button is one hit area. Its label wraps beside the symbol.
Use an id that includes the subject and the command when either can change between
frames. On narrow rows, `Gauge` can stack its percentage under the label so the bars
share one baseline.

For example, the market separates public bid and ask from what this pilot pays or
receives. The selected good shows the fee, unit prices, volume and the estimated cost
of the quantity beside the purchase control. The server settles the trade. A price
that can move as units trade is an estimate.

### Extending the system

1. Reuse an existing model, action and window where they fit. Keep window and control ids
   stable when restyling. Leave context, tab membership, focus, shortcuts and persisted
   geometry with the desk.
2. Choose the shared role first. If two views need the same new behaviour, put it on
   `Ui::Layout` and pass in the data. A change to a gauge should reach both ships.
3. Use current theme metrics and colours. To change one look, edit its JSON. For a new
   required token, update the parser, built-in fallback, every theme and the theme tests
   together. Keep the treatment and the low graphics override independent of the theme.
4. Exercise narrow and wide layouts, scale changes, wrapping, pointer ownership and the
   disabled state in headless tests. Inspect real frames with the default and another
   theme. In the dock, move and restack windows, reopen the layout and undock. A background
   picture has no hit target.

## Declaring a window

A window is registered once, in `Game::SetupWindows`, with a spec and a content function:

```cpp
Ui::WindowSpec spec;
spec.id = "missions";              // stable: saved layouts, the menu bar and agents use it
spec.menuLabel = "Missions";       // its button on the menu bar; empty for none
spec.menuTip = "Missions  (J)";    // what the button says when the cursor rests on it
spec.anchor = Ui::Anchor::TopRight;
spec.place = { 16, 360, 264, 264 };  // offset from the anchor, and size -- in units
spec.persist = true;               // where it is and whether it is open are kept per account
spec.resizable = true;             // the corner grip resizes it; the size is kept too
spec.minSize = { 200, 150 };       // units
desk_.AddWindow(spec, "MISSIONS", false, [this](Ui::Frame& f) { DrawMissions(f); });
```

The desk draws the frame and hands the content a `Ui::Frame`: the area to fill, and the
mouse as far as this window is concerned.

## Laying out its content

Each window keeps one `Ui::Layout` (it remembers hover and scroll between frames) and
declares its whole content every frame:

```cpp
void Game::DrawMissions(const Ui::Frame& f)
{
    using Ui::Box;
    const Ui::Theme& t = Ui::CurrentTheme();
    Ui::Layout&      L = missionsLayout_;

    L.Begin(f);
    L.Column(Box().Grow().ScrollY().Id("list").Gap(t.metrics.gap), [&] {
        for (const Mission& m : missions_.Active())
            L.Column(Box().GrowX().Gap(t.metrics.rowGap), [&] {
                L.Text(m.title, Ui::TextStyle::Strong());
                L.Text(m.description, Ui::TextStyle::Body().Wrap());
                L.Bar(ProgressOf(m), t.colors.good);  // a model function, not drawing
            });
    });
    L.End();
    L.Draw();
}
```

- **Boxes.** `Box` is a row by default and a column with `.Column()` (or use `L.Row` /
  `L.Column`). Each axis is `Size::Fit()` (as big as its children), `Size::Grow()` (what
  the parent has left, shared with growing siblings), `Size::Fixed(u)` or
  `Size::Percent(f)`. `.Pad`, `.Gap`, `.Align`, `.Fill`, `.Border`, `.Radius` do what they
  say. `.ScrollY()` clips the children and scrolls them with the wheel.
- **Text** is measured in our font, so a row knows how wide its words are. `.Wrap()` breaks
  at words to the width the text is given. Styles come from the theme: `Small`, `Label`,
  `Body`, `Strong`, `Title`, `Heading`, `Caption`; `.Tint(colour)` changes one.
- **Widgets**: the simple ones are `Bar`, `Field` (label left, value right), `Divider`,
  `Button`, `Chip`; the ones a window lists, chooses and types with are below. A widget is
  a function on `Layout` built from boxes and text, never from coordinates.
- **A form** is `FormRow` lines: `L.FormRow("Resolution", [&] { ...buttons... })` puts the
  label in a column `metrics.formLabel` wide and the controls beside it, so every line of
  the form lines up (a label longer than the column wraps under itself); an empty label puts
  a note under the controls (Settings). Full-width
  buttons under a heading left most of a settings window empty.
- **Adapting.** A layout follows the window, so a window can be any size. For a real change
  of arrangement, branch on the area: the status window puts its two halves side by side
  when it is wide enough (`f.Area().width >= Ui::Px(420)`); the missions window puts its
  list beside the chosen mission at 600, and above it otherwise.
- **A list and its details.** The list keeps a share of the room (`Size::Percent`) and the
  details scroll in a pane of their own, so a long description never pushes the list out of
  the window. Something is always chosen while the list has rows: an empty details pane asks
  for a click nobody knows to make.

Rules:

1. **No coordinates and no numbers.** A size or a colour that is not from the theme is a
   reason to add a token to the theme files, not to write a literal.
2. **Everything is in units.** A unit is a pixel at scale 1; the layout scales it. Never
   multiply by `Ui::Scale()` inside a layout; outside one (a frame, a hand-placed overlay)
   use `Ui::Px(units)`.
3. **Ids are for asking.** An element needs an id only to be asked about later (`Hovered`,
   `Clicked`, `BoxOf`) or to scroll. Ids are unique within one layout; in a loop, pass an
   index: `Box().Id("row", i)`.
4. **The model has no drawing in it.** What a window lists comes from a pure function a
   test can hold and an agent can read (`Overview::Build` is the pattern). The layout only
   draws what that returns.

## The widget library

Every widget takes an id, answers on the frame something happened, and keeps whatever it
must remember between frames (a drag, a number half typed, how long the cursor has rested)
inside the layout. None of them knows what it is showing: the rows, the labels and the
values come from the window's model.

| Widget | Call | Gives back |
|---|---|---|
| Scrolling column | `L.Scroll(Box().Id("list").Grow(), [&]{ ... })` | -- |
| Table | `L.Table(spec)` | `TableEvents`: `hovered`, `clicked`, `rightClicked`, `sorted` |
| Tabs | `L.Tabs("tabs", labels, selected)` | true when `selected` changed |
| Picker | `L.Picker("source", index, count, label)` | selected index, or -1 for an empty list |
| Text field | `L.TextField("name", text, options)` | `EditResult`: `changed`, `submitted` |
| Number field | `L.NumberField("range", value, lo, hi, "%.0f")` | true when `value` changed |
| Whole units | `L.WholeField("units", value, lo, hi)` | true when the integral value changed |
| Slider | `L.Slider("zoom", value, lo, hi, logarithmic)` | true while it moves `value` |
| Tooltip | `L.Tooltip("orbit", "Circle it at this range")` | -- |

- **Scroll** lays its children out top to bottom, scrolls them with the wheel, and puts an
  indicator beside them that shows how much there is and where the view is; it can be
  dragged. Its room is kept even when everything fits, so a list that grows past the window
  does not shift sideways. Its children are laid out exactly as wide as its view was the
  frame before: the view clips sideways, and a clipped axis let them be as wide as they liked,
  so a note meant to wrap ran past the window's edge and took every row with it. Clay keeps at most ten clipping elements per layout, so a window
  scrolls a list, not every cell of it.
- **Table** is headings, a divider and rows in a `Scroll`:

  ```cpp
  Ui::TableSpec table;
  table.id = "overview";
  table.columns = { { "name", Size::Grow(), Align::Start, true },  // sortable
                    { "dist", Size::Fixed(56.0f), Align::End, true } };
  table.rows = (int)rows.size();
  table.cell = [&](int r, int c) { return Ui::Cell{ ..., t.colors.text }; };
  table.rowFill = [&](int r) { return r == selected ? t.colors.selected : Color{}; };
  table.sort = &sort_;       // a click on a heading changes it; the model reads it
  table.tooltip = [&](int r) { return rows[r].name; };  // the whole of a name cut short
  const Ui::TableEvents ev = L.Table(table);
  ```

  A cell too long for its column ends in `..` (`Ui::Ellipsize`). Clicking the sorted
  heading again reverses the order only if `reversible` -- the overview's model always
  lists hostiles first, which a reversed list would put last.
  Supply `rowKey` for a changing list with stable ids. A press follows the row shown
  under the pointer into the refreshed list and is discarded if that row disappeared.
  The event still gives the row's current index.
- **Picker** calls `label(index)` on the new selection in the frame an arrow is pressed.
  Both arrows disappear with fewer than two choices. Store the selected item's identity
  between frames if the list can change.
- **TextField** edits a `std::string` in place. A click takes the keyboard; Enter submits
  and lets go; Esc lets go. `TakeFocus(id)` hands it the keyboard without a click (N on the
  map).
- **NumberField** is text while it is being typed in, starting empty with the old value
  shown dim. Enter, or a click anywhere else, takes the number, clamped to `[lo, hi]`; Esc
  puts the old one back. Paired with a `Slider` on the same value, it is how a window asks
  for a distance (the selected-item window's range).
  **WholeField** takes the same input but drops the fractional part when committing it.
  The resulting units match the integer sent in an exchange order.
- **Tooltip** shows its text once the cursor has rested on the element a moment. It is drawn
  by `Ui::DrawTooltip()` at the end of the HUD, after the popups, so nothing covers it.

## A picture inside a window

The radar is a picture, not a layout, and it is still a proper window: its toolbar is laid
out, and the picture gets a box that takes whatever room is left --
`L.Row(Box().Id("scope").Grow(), [] {})`. After `End`, `L.BoxOf("scope")` is where to draw
it, by hand, clipped to that box; input on it reads the frame (`f.Hovered(box)`,
`f.Pressed`, `f.Down`, `f.Wheel`), never raylib directly, and a drag keeps going outside the
window because a press keeps its owner until release. Sizes drawn by hand follow the scale
through `Ui::Scale()`/`Ui::Px`, and colours come from the theme like everything else -- on an
instrument, `standing.*` for whose a thing is, and shape rather than colour for what it is.

## A setting that resizes the interface

The UI scale's slider moves a draft and applies it on release: applied while held, every
window grows under the cursor and the slider runs away from it. Anything a control changes
that moves the control itself works the same way.

## The keyboard

One text field in the whole client holds the keyboard at a time (`Ui::Focus`, owned by the
desk). A field takes it when it is clicked, keeps it while it is drawn, and loses it to
Enter, Esc, a press anywhere, its window closing, or not being drawn any more. Esc goes to
the field before it goes to any window: `Desk::Escape` lets go of the field and closes
nothing. While a field holds it, keys are text: the game asks `desk_.KeyboardTaken()` before
reading a hotkey or a flight key, so typing a W into a name does not fly the ship.

A field needs a frame from the desk to take the keyboard: a window's content gets one; a
surface that lays out a field of its own (the map's name field) asks for
`desk_.SurfaceFrame(id, area)`.

## Actions

What a player can do about a thing is one list, `Actions::For(target, from)` in
`src/game/core/Actions.h`, and every place that offers an action reads it: the right-click
menu, the selected-item window's buttons, the overview's right click. `Game::Perform`
turns a chosen action into a command. Each action names the econagent tool that does the
same thing, and `actions_tests.cpp` checks those tools exist -- a window cannot offer what
an agent cannot do. The verbs that only change what the interface shows (`Select`,
`SetRange`) need no tool; every other verb has one (`Investigate` is `salvage`). A new verb
that ships before its tool goes on the test's `owed` list, which is empty now, and adding
the tool is the only way off it.

A mission is a thing too: `Actions::ForMission` offers `Accept` (an offer, docked, with room)
and `Hand in` (one the server says is ready), matched by `accept_mission` and
`complete_mission`. Where a mission ends is a station, and the missions window offers that
station's own actions from `Actions::For` -- target it, fly there, dock -- rather than
inventing a "set destination" of its own.

### First delivery (#7)

`Goal::Next` picks the work from the current snapshot. The pilot's selected
active row supplies the destination unless there is work ready to turn in.
`Goal::Guide` adds the next control from the current desk. A hidden tab, a
collapsed window and the wrong side of the board each need a different
instruction. Keys come from the pilot's bindings. An agent's `NEXT` names the
offer number or active index it can send instead.

While the guide is on, `MissionList::FirstDelivery` can put a local delivery
first on an idle pilot's board. It needs a named station and usable volume in
the ship's hold. The offer number survives a change in board order. Keep
the selected action outside the scrolling description, including on the
stacked, narrow layout. A distant destination gets the close warp. A nearby
one gets Follow at a range inside the berth so an orbiting station stays in
reach. The pilot still requests docking and hand-in.

The existing **What to do next** setting owns the guide. Only a requested,
ready job disappearing with its pay in the pilot's balance counts toward
the three hand-ins. A refreshed board or a refused request earns nothing.
There is no saved step to get stuck on after a reconnect.

## The mouse

One thing owns the mouse each frame: the window in front under the cursor, a screen, a
popup, or the world (#297, slice 1). Inside a window's content:

- `Layout::Button` / `Clicked(id)` / `Hovered(id)` answer only when the window owns the
  mouse, against where the previous frame put the element -- one frame behind, invisible
  at sixty frames a second.
- Hand-written widgets read `f.Pressed()`, `f.Hovered(rect)`, `f.Wheel()`; the older
  `Ui::Slider`/`Toggle`/`Button` read `Ui::MouseScope`, which the window sets.
- Nothing reads `IsMouseButtonPressed` directly: that is how a click went through a window.

## Drag and drop

Moving something from one window to another is a mechanic of the framework (`ui/Drag.h`,
#472), not of a window. A drag carries a `Ui::DragPayload` -- a value: its `kind` (`"goods"`
today), the `source` as the source names it, the `item`, the `amount` and a `label` for the
cursor -- because the window it came from may not be drawn on the frame it lands.

- **A source** declares itself where it is drawn: `Layout::DragSource(id, index, payload)` for
  any element, or `TableSpec::drag` for a table's rows. A press *arms* the drag; it starts
  only once the cursor has moved `Drag::THRESHOLD` pixels with the button held, so the press
  is still a click.
- **While dragging** the desk lifts its capture: the mouse belongs to whatever is under the
  cursor, so a target can light up (`Layout::DropHover(id, index, kind)`). The label follows
  the cursor, drawn last (`Ui::Drag::Draw`). Esc cancels.
- **On release** the drop is offered for that one frame. `Layout::Dropped(id, index, kind)`
  takes it if the element is under the cursor, its window owns the mouse and it accepts the
  kind; nothing else sees it then. Over no window, the game may take it as a drop on the
  world (`Drag::Take`). Not taken, it is gone.
- A drop never does something expensive by itself: the inventory moves goods on a drop
  (moving them back undoes it), the market only selects the good with the amount ready.
- `--drag X1 Y1 X2 Y2 FRAME RELEASE` plays one into raylib's input for a screenshot; a
  `RELEASE` of 0 holds it, so the frame shows the drag under way.

## Where a window opens

A spec's `place` is chosen for 1280 x 720 at a scale of 1, and at another size or scale two
defaults can land on each other -- the settings window on the missions, the hangar on the
missions. So a window that opens where its spec puts it is placed by a rule rather than
trusted (`DeskLayout::Arrange`, once a frame): a resizable one is first shortened to end on
the screen, as far as its minimum lets it; then, if it covers a window already shown on its
layer, it moves to the nearest free place beside, above or below one of them, in line with
an edge, `metrics.gap` away (`FreeSpot`) -- or, with no room anywhere, to where it hides
least (`LeastCovering`). What opened first keeps its place, and where the moved one went is
kept like a move. A window the player has moved or resized is never touched: the rule is for
where the game puts things.

The menu bar names each window in a word (`spec.menuLabel`), and says its key when the
cursor rests on it (`spec.menuTip`); it is laid out like a window. Where the ship is -- the
system, its security, who wants the pilot -- is a plate at the top of the screen drawn
*under* the windows, so a window over it hides it instead of the two running into each
other.

## Window behaviour

A window placed on the desk (a spec with a `place`) gets all of this without asking: there is
no flag to turn it on and no code to write in the window. The rules live in `DeskLayout`,
which draws nothing, so `desk_tests.cpp` holds every one of them; `Desk` only turns the
mouse into calls.

| The player | What happens | `DeskLayout` |
|---|---|---|
| drags a title bar near an edge | it snaps to the screen, the menu bar, or another window -- beside it or in line with it, each axis on its own (`metrics.snap` units) | `BeginMove`, `MoveTo`, `SnapOffset` |
| lets go touching another window | the two are a **group**: dragging either moves both, and a press on one brings the group forward | `EndMove`, `Group` |
| holds Shift while dragging | the window leaves its group and goes alone | `BeginMove(h, true)`, `Ungroup` |
| lets go on another window's title bar | it becomes a **tab** of that window: one frame, one place, the tab strip in the title bar | `DropTarget`, `Stack` |
| pulls a tab out of the title bar | it comes away under the cursor as a window of its own | `Unstack` |
| clicks the pin | the window is **pinned**: no drag, no resize, no tab torn out, and Esc passes over it. A group with a pinned window in it stays put; dragging one of the others takes that one out | `SetPinned` |
| clicks the bar button, or double-clicks the title | the window **collapses** to its title bar, keeping its size for when it opens out; the title stays where the top was | `SetCollapsed` |

- **A frame and a group are remembered, not inferred.** Two windows that merely touch are
  not a group, and a group stays one when a collapsed window no longer reaches the next.
- **Stacks share a frame.** Its tabs have one place, one pin and one collapse; the tab in
  front is the open one raised last (`ActiveTab`), and only it is drawn and under the cursor
  (`Shown`). Closing it shows the next; a closed tab drops out of the strip and comes back
  in front when it is opened again. A whole group is not stacked onto anything.
- **A group has one anchor**, chosen from where the whole group is when it is let go, so a
  change of resolution moves it as one rather than pulling the left half left and the right
  half right. Places are in units, so it keeps together at another UI scale too.
- **The menu bar** brings forward a window hidden behind another tab of its stack rather
  than closing it (`Desk::Toggle`).
- **Saved** in `ui_layout.json` with the rest: `pinned`, `collapsed`, and a `group` and a
  `stack` named by the id of one of their windows (plus `tab` order and the `front` tab). A
  group or a stack that comes back with one window in it is forgotten. Reset layout
  restores the default tab stacks and removes manual grouping.
- A surface is an edge to snap against only if its spec says `snapTarget` (the menu bar);
  it never joins a group.

## Settings

The four pages share the existing Settings window and its saved rectangle.
Give independent pages different scroll IDs. Keep long shortcut descriptions
wrapped and group them by the task the pilot is doing.

- **Display** holds window size, fullscreen, graphics and performance sharing.
  Low graphics keeps the detailed choices for when it is turned off.
- **Interface** starts with scale and theme. The controls below them adjust
  window blur and the flight aids. These choices apply to this installation.
- **Pilot** shows whose safety is being changed. That preference follows the
  account on the server. Window positions are local to the pilot and server.
- **Keys** groups general, flight and combat shortcuts. Text entry takes
  precedence over gameplay commands.

Reset layout on Pilot first opens a review. Keep Cancel over the original
button and the final command on the opposite side. Both stay outside the
scroll. Esc cancels the review if Settings would receive it, even when pinned.
Closing, collapsing, covering or leaving the page also drops the review.
Only confirmation calls `Desk::ResetLayout`. Leave the scale, theme, safety,
other accounts and unrelated preferences alone.

### Changing a key

The keys in this document are the defaults. The game identifies each command
by its original raylib key. Look up the physical key with `bindings_.Key`
and its current caption with `bindings_.Label`. Resolve just once, including
in the map and docked input paths. Pass the captions to the code that builds
the prompt. A station name or a mission title may itself contain a key name.

The engine only stores a string map in the optional `bindings` field of
`ui_settings.json`. The client owns the rules. Save deviations under stable
action names, for example `{"map":"K","module1":"Q"}`. Validate the complete
set on load so saved swaps work. A reserved key or duplicate assignment in a
known action falls back to defaults. A conflict during editing leaves both
commands intact. The assignments apply to every pilot on this installation.

Keep Enter, Esc, the arrow keys, debugging, display and editing controls fixed.
The Shift variants follow the primary targeting and gun keys. The prompt takes
the whole keyboard frame, including the press that finishes it. Release held
fire when input moves to a field or key prompt. Thrust, brake and turns held
through text entry or assignment must be released before resuming.

The desk resolves a left press against the mouse owner's visible text and
number fields from the previous frame before the game reads shortcuts. Only
the part inside the layout and its scroll clips counts. The field consumes
the actual text when drawn and must still be present to retain focus.

## Screens cover the windows

A spec with `covers = true` -- the map, the sensor screen -- hides every window on a lower
layer while it is open: they are neither drawn nor under the cursor (`DeskLayout::Covered`).
Both screens have an opaque ground so the ship sprite cannot show through the chart.
The menu bar is on a higher layer and stays.

A screen is a picture with furniture around it. The furniture -- the heading, the legend,
the news -- is a `Ui::Layout` over the whole screen, with a box (`Id("graph")`, `Id("grid")`)
that takes whatever room it leaves; the picture is drawn by hand in `BoxOf` that box, as the
radar's scope is in its window. The layout gets its mouse from `desk_.SurfaceFrame(id,
area)`, so the news scrolls only while the map owns the mouse. A side column is
`metrics.sidePanel` wide, and its text wraps: a long line in the news used to run off the
right of the screen. When the picture has to be made before the legend that lists what is in
it (the sensor screen scans, then lists what it found), it uses the box from the frame
before, and a guess on the first frame.

On the galaxy map (#708), a primary click inspects a system on release. The picture uses
`Ui::PanGesture` to distinguish a click from a pan by the desk's drag threshold in screen
pixels. A pan cannot select the star under the press. Leaving the picture, losing a frame
of input or changing the view cancels the gesture. A secondary click selects and opens the
menu. Show and Locate ship also centre the selection. None of these actions moves the ship.

The map uses the same subject, command icons and theme colours as the other screens.
Its sidebar measures both tab strips and reserves the scrollbar gutter. The active tab
scrolls as a unit so even a long list of waypoints leaves the other tabs reachable.
If the picture would have less than 240 units left, Map and Details share that space.
Selecting a star brings up its details, and Show returns to the picture.
`Layout::ScrollToStart` brings a fresh selection or the name field back into view.
Name keeps the discovery rule and the reason for refusal in flight and at a station.
Plot route prepares an itinerary. Travel starts it, Stop keeps it, and Resume asks to fly
what remains. Rerouting an active flight sends one replacement order. Reopening the game
does not resume travel.

## First flight

Until the first snapshot, only the starting screen can take player input. Keep that
decision for the whole frame. The first snapshot may arrive during the network pump,
and pressing a row sends a choice while drawing. Neither event gives that same press
to a window, the ship or a drag target.

The host supplies the starting systems, their trade hubs and the facts about them.
Each row follows its system ID, with a neutral marker since the new pilot has no
standing yet. Names, stations and local conditions stack on narrow displays. The list
scrolls above the random choice. A host that assigns starts and pilots who already
have a place in the galaxy keep their existing paths.

## Chat and keyboard ownership

The flight and station chat windows keep their saved positions and share a log and a
draft. Enter reveals the window for the current context and gives the field the keyboard
before flight input runs. Only the opening Enter is consumed. Other typed characters in
that frame still reach the field. A covering screen leaves no pending request for focus.

The log and roster share the reading area. Below 374 units, Pilots and Messages switch
between them. The current channel and editor remain in reach. A pilot's account keys the
row, including after a roster update. The channel line keeps the destination visible
when the editor scrolls to the end of a long message.

`Chat::Draft` interprets the existing commands and binds a reply to the sender present
when the pilot starts typing `/r`. Selecting a pilot replaces the address while keeping the
body. A local validation error leaves the draft in place. The server still decides whether
a submitted message can be delivered. A scripted `--say` has its own temporary draft.

## Corporation

The Corporation window keeps one place on the desk in space and at a station. Members
opens first. Treasury holds the balances and ledger. Policy holds the rules, systems,
licences and offices. Each list has its own scroll position. Before joining, a pilot sees
invitations and a separate founding form.

A roster row follows the account name. Keep both ends of a long name in a list. Where a
pilot needs to check the whole name, use `Layout::BreakLongWords` with the actual text
style and the available width in layout units, less the scroll gutter. This gives Clay
breaks inside oversized words while leaving ordinary wrapping to the text style.

Membership changes are reviewed inside the same window. The review holds the exact
command and checks each new corporation view, including views received while hidden.
Switching tabs or hiding the window cancels the review. A change to the roster, relevant
roles or invitations can invalidate it. Going offline alone does not. Leave and disband
share a command, so the review distinguishes them before sending. The host checks every
request, including typed commands.

## Where a window belongs

Some windows only mean something in one place: a market is the station's, an overview looks
at space. A spec says so with `context` (`"docked"`, `"space"`; empty for everywhere), and the
game turns the contexts on and off at the start of every frame
(`desk_.SetContext(CTX_DOCKED, docked)`). Out of its context a window is closed, off the menu
bar and never under the cursor, but **whether it was open is remembered**: undocking puts the
market away and docking again brings it back where it was, and the file keeps it as the
player left it, because where the player is is not something they arranged. Every context is
off until it is turned on. Opening a window out of its context (`--open market` while flying)
only promises to open it when the context returns. The rule is `DeskLayout`'s, and
`desk_tests.cpp` holds it.

## Finding a control

Choose its place from the decision the pilot is making.

| Question | Where to answer it | What to keep out |
|---|---|---|
| Can my ship keep flying and fighting? | The lower instruments, with condition, movement, modules and cease fire always in the same order | Lists, financial details and modal steps |
| What is happening to that ship? | A short callout beside the selected ship, when clear of the pilot and other panels | A second permanent target window or an unlabelled percentage |
| What can I do here? | A nearby command, such as Dock when in reach or Release during a manoeuvre | A command that silently changes its target under the cursor |
| What will I commit? | A movable workspace with the items, quantities, terms and final command together | A one-click bulk operation in the flight controls |
| How do I get back? | The switch for that task, the last window position and the same shortcut | A forced layout change when a different task ends |

The menu groups ship and station controls, navigation, work and exchange, people, then
settings. Context decides availability. In `SetupWindows`, give a switch a stable id, a
short label and a tip explaining what it opens and the key when there is one. Set
`spec.menu` to its `Ui::Icon`, group and optional compact label. The desk preserves
registration order within a group. The open panel repeats the symbol in its title.
A tab strip uses the available width for its names. Add a new symbol to `Icon.h` and
`DrawIcon` in `Paint.cpp`. Use the same silhouette for the same action everywhere.

`WindowSwitch` reserves space for the symbol above the label, beside it on shorter
screens and alone at the smallest sizes. The entire switch is one target. Its id stays
with the window when switching contexts. The position in the strip can change.

## Flight controls

Flight (#700) opens in space. Status keeps the pilot's detailed readings, individual
module controls and saved placement. Both use the same layer values and thresholds.
The lower instrument is a desk entry so scaling, focus, stacking, snapping and saved
placements keep working. Esc passes over it.

- In space the system name, security and cargo shortcut stand over the world.
  Cargo (I) opens Inventory. Menu opens the full list of windows and settings.
  Choosing a window or pressing Esc closes the list. Docking, the map and the sensor
  screen keep the full menu bar.
- Overview starts with a scrollable list of names and ranges. Full shows the filters,
  sort options and extra columns. Compact restores the small view. A pilot's saved
  placement takes precedence over the new default.
- `WindowSpec::instrument` gives a standalone instrument the area below the drag strip.
  Hover to see the pin, collapse, close and resize controls. Drag by the top strip.
  A stack or a collapsed instrument gets the usual title bar.
- `fitBottom` temporarily fits a default bottom anchor in the space other windows leave.
  A newly displaced window, such as Cargo beside Overview, tries a clear spot above
  the instrument if it cannot leave even the minimum width free. With no clear spot
  the windows can overlap. Closing a neighbour restores the width. Moving, resizing,
  pinning, grouping or stacking takes precedence over fitting.
- The left gauges open Status. Each of the ten divisions on a full width gauge represents
  ten percent. On a narrow deck, use the number beside the shorter gauge. The speed tape
  shows the fraction of rated speed. The pointer shows the nose and the dot the actual course.
  The numbered slots on the right switch individual modules as keys 1 to 8 do. A line
  along the bottom of a slot shows the cycle finishing even after switching off. Hover a
  slot for its state, cost, ammunition and reason for waiting when applicable. Where
  the horizontal rack has room next to one or two modules, P opens the scanner.
  In EconSpace a short line above a slot marks hover. A running module changes
  colour and shows On when space permits. A waiting module shows the reason.
  Compact slots with no room for the state use a dot at the top right.
- The manoeuvre follows the ship's destination even if a different object is selected.
  Hover over the speed to see the destination. Click Release there to leave an orbit,
  hold or follow. With Flight put away, the manoeuvre stays in
  the bottom prompt. When the station is in reach, Dock sends the same request as E.
  On departure a mission board opened by docking goes away again. A pilot who had
  Missions open before docking keeps it.
- Hover over Flight to see its commands. Selecting a ship offers lock and fire controls.
  Stop fire stays visible while the guns are on. The active line names the ship the guns
  address. Clicking the line selects it again. Attack checks the latest snapshot for a
  completed, active lock on that selection before switching the guns on. A menu opened
  before a lock change checks again at the click. Stop fire applies to every gun
  regardless of selection. The server still finishes cycles in progress.
- Both mouse buttons pick the frontmost visible object at its rendered position and
  size, including a small ship drawn over a station. With brackets and Flight enabled,
  a selected ship can carry an estimate of effective
  volley damage. It uses the same range, angular velocity and target size as Target. Both ships' positions and velocities come from the same snapshot. The value
  estimates the fraction of full volley damage at that instant. The server resolves shots.
  Press T for the full Target controls. They open on selection automatically
  if the reading would be off screen or obscured. When tracking limits fire on the
  ship being orbited, Target offers a shortcut
  to leave orbit and hold at the shortest optimal range of the fitted guns. The regular
  Hold button still uses the pilot's range field.

## Finding a contact

Overview uses each contact's id in both the compact and full lists. If two rows
trade places between drawing and a click, either mouse button still acts on the
contact the pilot saw. A press on a vanished contact does nothing.

Radar (R) and Scanner (P) start on the left below the shortcuts. Saved placements
take precedence. Drag inside the radar to pan, use the wheel to zoom and press Ship
to centre the scope. A click picks the nearest visible blip at the time of the
press. The last blip drawn wins a tie. Click the name and distance below the scope
to bring the selected contact's Target controls forward.

Scanner shows progress for each partial signal. A material can be known before the
contact is resolved. Once the server has revealed the contact and the client has
its current position, click anywhere on its row to select it or right-click for
actions. An unavailable result leaves the previous selection alone.

Sensors (V) shows the selection above the key, even when the contact is outside
the current grid. The wheel changes range over the grid and scrolls the key over
the sidebar. Click a symbol to select it or right-click for actions. Back to flight
(V) keeps the selection. Open Target (T) also brings its orders forward, including
an inactive or collapsed tab. Both leave the map too if it was open underneath.
Esc closes just the top screen.

## Target and Cargo

Target (T) keeps the selected object's name, symbol and distance above the orders.
In short windows the header scrolls with the orders. `Actions::GroupTargetCommands`
groups the existing menu actions. The first group handles the contact, such as Dock,
Mine or Lock. Unlock stays secondary. Approach and the normal warp share a row with
Release during a manoeuvre. The range control replaces the menu's presets. The other
warp distance and structure actions keep their original parameters. The ship's layers,
incoming lock and estimated volley describe the selected ship. The highlighted lock
identifies the ship the guns address.

Cargo (I, window id `inventory`) opens below the cargo shortcut. At dock the default
position is beside the market. `WindowSpec::offsetContext` and `contextOffset` set this
temporary position. A manual layout takes precedence. Here lists reachable containers,
while Assets shows goods elsewhere. Filter narrows the rows by name. The table shows
each stack's quantity and volume. Local quotes add a value column. The footer follows
the quantity being moved and uses volume where no quote is available. Drag a row onto
a container or use its Move command. Shift takes the whole stack. Actions stay scrollable
when a reservation or additional destinations need more space.

## Docked

`DrawStationHall` frames the docked station or player structure above the default Station
window. The entity describes itself for the same renderer as in flight, with the system's
lights, graphics budgets and 2D fallback. No other world geometry is drawn. Moving a window
leaves the picture in place. Hiding the HUD centres it. A covering screen skips the picture.
The windows in the `docked` context resize, group and stack as tabs like any other.

| Window | Id | What it is for |
|---|---|---|
| Station | `station` | whose it is and what they think of this pilot, the account, a bounty to pay, **Undock** |
| Market | `market` | a table of commodities (price, hold, what the hold is worth here); sell an amount or all |
| Hangar | `hangar` | a table of hulls (flown, owned, or the price here); switch, or buy |
| Missions | `missions` | the same window as in space, opened on the board's offers or on a mission to hand in |
| Trade | `trade` | invite a pilot or review both sides of a direct exchange |
| Contracts | `board` | browse offers, post an exchange or hire a courier |

Status, missions, settings and the map are in no context and stay; the selected item, the
overview, the radar and the sensor screen are `space`'s and come back on undocking as they
were. The station window always opens on docking, because it is where undocking is; the
missions window opens when the station has work or a mission can be handed in.

What the market and hangar list is `StationList` (`src/game/core/StationList.h`), tested in
`station_list_tests.cpp`: a sale pays the price times the trading skill times the standing
multiplier, the server's sum, and a hull whose hold is smaller than the cargo, or that costs
more than the account holds, says so instead of offering a button the server would refuse.

Trade keeps the partner, fee and final actions in view. The two sides stack on narrow
windows. Each change brings the review back to the top. Confirm applies only to the
displayed revision after the review delay. A pilot can take back a line or cancel.

Contracts keeps the chosen contract by id. If it disappears, the pilot must select
another before acting. The courier terms show the route, reward, collateral at risk
and deadline. A posting draft accepts goods dragged from Cargo and tracks the source
and type. Missing goods and assets block publication until the pilot resolves them.
Both forms show the posting charge with the payment due. A click that changes those
terms cannot also publish them. The server validates and settles every order.

## Theme and scale

A theme is one whole file in `data/ui_themes/`, named by its id: colours, metrics, font
sizes, the four faces and how text is set. The player picks one in Settings (Interface,
Theme), and the choice is kept in `ui_settings.json`. Six themes ship. A saved choice, including
Fleet console, takes precedence over the new default.

| Id | Name | Faces | What it looks like |
|---|---|---|---|
| `shipyard` | EconSpace (**the default**) | IBM Plex Sans, IBM Plex Mono | square translucent surfaces, warm white labels, cool highlights, amber flight readings and segmented gauges |
| `fleet` | Fleet console | Barlow Condensed, Barlow Semi Condensed | dense, steel blue, square, 1 px frames, an accent stripe on each title |
| `glass` | Glass HUD | Oxanium, Exo 2 | cyan on dark glass, chamfered corners, a soft glow on titles and the selection; blur behind windows as a setting |
| `industrial` | Industrial | Chakra Petch, IBM Plex Mono for figures | amber, 2 px frames, solid chosen tabs, dashed dividers, striped bars, a hard shadow |
| `clean` | Clean modern | IBM Plex Sans | rounded, a soft shadow, segmented tabs, titles in sentence case |
| `plain` | Plain | Inter | the earlier look |

A new theme is a new file and nothing else -- Settings lists whatever is in the folder and
loads, the default first.

Switching is a reload with no restart (`Ui::UseTheme`): the file is read, the theme in use
is replaced, and every font is rasterised again. It happens between frames (Settings asks
for it while it is drawn, the game switches at the start of the next one), because a
layout half declared in one theme must not finish in another. **Nothing keeps a theme value
past a frame**: windows ask `Ui::CurrentTheme()` as they draw, the colour names in
`UiTheme.h` are references into the theme in use, and the desk is told the title height,
snap and gap every frame. One thing did keep something: Clay remembers what each word
measured, per layout, and after a switch the same face at the same size is another font --
values were cut short and labels ran together until the window was reopened. A layout now
compares `Ui::FontGeneration()` when it begins and makes Clay forget its measures when the
fonts have changed (`layout_tests.cpp` holds it).

The theme loader rejects unknown fields and missing required fields. An optional
`colors.instrument` sets the system symbol, charge, speed ticks and target guidance.
It defaults to `colors.accent` for older themes. A failed load preserves the active
theme. At startup the fallback is the default theme, then the built-in values in
`Theme.h` matching `shipyard.json`. Colours are `"#RRGGBB"` or
`"#RRGGBBAA"`. Keep `colors.panel` opaque for popups and menus in EconSpace.
The `standing` colours are allegiance
as the *instruments* say it -- radar, overview (a chip before each name), sensor screen,
target panel, and the brackets laid over the world view on your own ship and the ships
around it (#361, "Brackets in space" in Settings) -- and never an object's colour in the
world view (#117).

A theme turns a few things in the frame on and off by number: `metrics.titleMark` (an
accent stripe down a title bar), `metrics.tabMark` (how thick the chosen tab's underline
is), `metrics.rowMark` (an accent bar down the left of a table's lit row),
`metrics.radius` (a widget's corner) and `metrics.windowRadius` (a window's). What a number
cannot say is a **renderer token** in `style`: one word from a short list, drawn once in
`Window.cpp` and the widgets through `Paint.h`, so a theme that says "chamfer" gets the same
cut on a window, a button and a tab. A word not on its list is a load error that names the
words that are.

| Token | Words | What it changes |
|---|---|---|
| `corner` | `square`, `rounded`, `chamfer` | every frame and widget: square whatever the radii say; rounded by them; cut at 45 degrees, top left and bottom right, by them |
| `titleBar` | `solid`, `fade`, `clear` | the title bar: `colors.title`; that colour fading out to the right; the panel with a rule under it |
| `tabStyle` | `underline`, `boxed`, `filled`, `segmented` | tabs, in a window and in a stack's title bar: a strip on a rule, the chosen one underlined; separate boxes; boxes in a frame of the border colour, the chosen one solid accent with `colors.onAccent` text; one sunken track with the chosen tab a raised plate |
| `divider` | `solid`, `dashed` | `Layout::Divider` and a table's rule |
| `barStyle` | `solid`, `striped`, `segmented` | `Layout::Bar` draws a solid strip, framed stripes or ten fixed cells with a fractional fill |
| `shadow` | `none`, `soft`, `offset` | under each window: nothing; one blurred square stretched round it (a nine-patch, so it costs one fill); a hard copy down and to the right |
| `panel` | `flat`, `glass`, `overlay` | Glass adds sheen, fading selections and accented corners. Overlay gives windows a translucent surface and leaves standalone instruments over the world. |
| `glow` | 0 to 1 | a halo on titles, the chosen tab's underline, a lit button and bars; 0 draws none and costs nothing |
| `blurPanel` | a colour, or `null` | the panel over the blurred world; `null` is a theme that never blurs |

### EconSpace surfaces

Use compact Overview as the reference. `DrawSurface` draws a single layer for the
title and content of a window. Compact Overview keeps this layer too. `SurfaceColor`
uses the theme backdrop at 88% opacity. The fade ends inside the leading padding
so text keeps its contrast even over a bright station. The desk masks intersections
between ordinary windows to keep text from showing through. Track the windows
actually drawn from BeginFrame through the last overlay, including when the HUD
passes through the screen treatment. The menu strip calls `Desk::CoverWindows`
with its visible bounds so a window under it cannot show text between its
shortcuts. The rest of the strip stays transparent. Window controls appear on
hover and stay visible while pinned or collapsed.

Each new ship loss reveals the existing report and starts its scroll at the top.
Keep the way back to station or flight outside the scroll. Pause the mission
prompt and pointer only while the report is expanded. Show the hull and fit
value, cargo units and actual payout separately. A zero payout says nothing
about coverage and the snapshot does not say whether a wreck survived.

Use the title face and a rule below it. Use mixed-case labels for commands and
`CommandFill` for their idle, hover, selected and disabled states inside windows.
Use `Box::Panel` for an inset sidebar and `DrawPopup` for context menus, tooltips, notifications
and drag labels. Popups use a dense backing and a leading rule because they can
cover other text.

Standalone Flight, the cargo shortcut and the left window switches have no backing,
including on hover and while active. Use `DrawHudText`, `DrawHudIcon` or
`Layout::Draw(true)` to put the shadow on the strokes. Shadow each gauge division
separately. Keep the spaces between readings clear and the full hit areas intact.
Use marks for hover and open windows. Keep the module key, state and cycle legible
independently. A stack containing Flight keeps its ordinary window surface.

Check the whole group with Target, Cargo and Overview open together on bright
and dark backgrounds. Include an overlap and a stack when reviewing the frame.
Move Flight across a lit station ring and check idle, hovered and running modules,
the scanner shortcut and the open menu.

A widget asks for its corners with `Box::ThemeCorners()` rather than `Radius(metrics.radius)`,
and a box can ask the painter for more with `Box::Paint(Ui::PAINT_...)` -- the flags travel
through Clay untouched to `DrawCommand::paint`. Fleet console and Plain are these tokens set to
what they drew before, and their frames are pixel for pixel what they were.

**Blur behind windows** is a setting (Settings, Interface; `"blur"` in `ui_settings.json`;
`--blur` for one run), off by default because it is paid for every frame. While it is on, in
flight, in a theme with a `blurPanel`, the game draws the world once into a texture of its
own (`Render::Backdrop`), halves it twice and blurs the quarter-size copy across and down with
bloom's blur shader, then draws that texture where the world would have been drawn. Every
window samples the same small texture under its own shape (`Ui::CurrentBackdrop`) and lays
`blurPanel` over it. The blur is opaque, so the window behind never shows through, only the
world. Without the shader the copy is shrunk to a sixteenth instead and bilinear filtering
blurs it more coarsely -- the setting never needs a shader. Docked, there is no world under
the windows and the setting does nothing.

`Ui::Scale()` is the player's setting (Settings, saved in `ui_settings.json` next to the
executable) times the display's DPI. It sizes every window frame, every window's place
and size on the desk (kept in units, so a layout made at one scale is the same layout at
another), and everything inside a `Ui::Layout`. `--uiscale S` sets it for one run.

Until the player chooses a scale, the setting is **automatic** (#362, `Ui::AutoUserScale`):
at least what the monitor's height suggests -- 1080 lines 1.25, 1440 1.5, 2160 2 -- with the
display's own DPI counted first, so a 1080p laptop at 125% gets 1.25 from Windows and a
factor of 1, and the same laptop at 100% gets the factor 1.25. Settings shows it as the
"Automatic" button. Only a chosen scale is written to `ui_settings.json` (version 2), and
it always wins; a version-1 file wrote 1 whether or not anyone had chosen it, so a 1 in one
reads as no choice.

## Legibility

Held by `theme_tests.cpp` for every theme in the folder, so a new theme that fails them
fails the build (#362):

- **Contrast.** Every colour text is written in -- `text`, `dim`, `accent`, `good`, `warn`,
  `bad`, `money`, each `standing` -- is at least 4.5:1 (WCAG AA) against the panel laid over
  the backdrop, `titleText` and `dim` against the title bar, and `onAccent` against
  `accent` for primary commands and filled tabs. `Ui::Contrast` computes it.
- **Size.** `fontSize.body` and `fontSize.title` are at least 13 px at a scale of 1.
- **Standing is never colour alone.** "Own" is cyan in every theme, not the green that a
  deuteranope cannot tell from hostile red, and each standing is a shape as well
  (`Ui::Mark`, `Game::StandingMark`): you a dot in a ring, friendly a circle, neutral a
  diamond, hostile a triangle. The same shapes are the radar's ship blips and the
  overview's chips; a hostile station on the radar and a hostile-held system on the map
  carry the triangle over their own shape, and a hostile ship's bracket in the world view
  has a notch. The radar labels the blip under the cursor with its name, distance and
  standing in words.
- **Colour-blind palette** (Settings, Interface; `"colourBlind"` in `ui_settings.json`;
  `--cblind` for one run): `Ui::ColourBlindStanding()`, orange and blue with a white "own",
  laid over whichever theme is in use (`Ui::AdoptStanding`) and taken off again. It is
  checked against every theme's panel like the theme's own colours.

## Fonts

A theme names four faces (`Ui::Face`), each a file in `data/fonts/` with two settings, its
`case` and its `tracking`:

| Face | For | Fleet console |
|---|---|---|
| `regular` | body text, labels | Barlow Semi Condensed |
| `strong` | a value that matters | Barlow Semi Condensed SemiBold |
| `heading` | window titles, tabs, buttons, column headings, a screen's heading | Barlow Condensed SemiBold, capitals, tracked 0.1 em |
| `numbers` | figures in a column aligned to the end | Barlow Semi Condensed with tabular figures |

`case` is `as-written`, `upper` (capitals, whatever the text says) or `sentence`: the first
letter a capital, and a run written all in capitals -- the code names its windows
"SELECTED ITEM" -- set as a sentence, "Selected item"; a run with any small letter in it is
a name ("Jita IV") and keeps the rest as written (`Ui::SetCase`, tested). `tracking` adds room
between letters (in ems, between letters only -- never after the last, or a centred label sits off
centre). Both belong to the face, so every heading follows without a widget knowing.
`TextStyle::Caption()` is the heading face at the label size: what names a control rather
than a value.

**Sizes are ems, as CSS means them**, whatever the font: 13 px Barlow and 13 px Inter look
the same size, where raylib's own size (ascender to descender) made a font with long
descenders look smaller. A face is rasterised at exactly each size it is drawn at, the first
time, so text is never a scaled bitmap; every glyph is rasterised three times a third of a
pixel apart and each advances by its exact width plus the font's kerning, so the spacing is
the designer's rather than the rounding's, with no filtering to blur it. There is no
hinting; `text.gamma` thickens the edges, which pale text on a dark ground otherwise loses.

**Text is centred on its capitals, from the font's own metrics** (`Ui::CentredTop`): the
middle of the capital height -- read from the outline of an H, since the OS/2 table that
also says it is optional -- sits on the middle of the box. Centring the text's box instead
(ascender to descender) put labels low by however much more room a font keeps below the
baseline than above its capitals; every widget, title bar and menu goes through this one
rule. A line of text is `text.lineHeight` times its size tall.

Barlow's own figures are proportional, and raylib applies no OpenType features, so the
numbers face is a copy with its tabular figures made the default, once, with fontTools:

```sh
pip install opentype-feature-freezer
pyftfeatfreeze -f tnum -S -U Tnum BarlowSemiCondensed-Regular.ttf BarlowSemiCondensedTnum-Regular.ttf
```

The other styles' fonts, and what was done to each:

| File | From | Done to it |
|---|---|---|
| `Oxanium-SemiBold.ttf` | google/fonts `ofl/oxanium`, a variable font | the 600 instance, with `fonttools varLib.instancer Oxanium[wght].ttf wght=600 --update-name-table`; its figures are tabular already |
| `Exo2-Regular.ttf`, `Exo2-SemiBold.ttf` | google/fonts `ofl/exo2`, a variable font | the 400 and 600 instances, the same way |
| `Exo2Tnum-Regular.ttf` | `Exo2-Regular.ttf` | `pyftfeatfreeze -f tnum -S -U Tnum`, as Barlow; Exo 2's tabular four is 615 units wide where the other figures are 620, so its advance was set to 620 and the outline moved 2 units right (fontTools, a few lines) |
| `ChakraPetch-Regular.ttf`, `-SemiBold.ttf` | google/fonts `ofl/chakrapetch` | nothing; Industrial sets figures in Plex Mono |
| `IBMPlexMono-Medium.ttf` | google/fonts `ofl/ibmplexmono` | nothing: monospaced |
| `IBMPlexSans-Regular.ttf`, `-SemiBold.ttf` | IBM's own release, `IBM/plex` `packages/plex-sans/fonts/complete/ttf` | nothing; its figures are tabular already |

Google Fonts has IBM Plex Sans only as a variable font, and an instance cut from it is a
Modified Version under the OFL -- which may not carry the reserved name "Plex". IBM's own
static files are shipped unmodified instead.

The fonts are under the SIL Open Font License: `data/fonts/OFL.txt` (Inter),
`OFL-Barlow.txt`, `OFL-Oxanium.txt`, `OFL-Exo2.txt`, `OFL-ChakraPetch.txt` (none of which
reserves a name, so the instanced and renamed copies may be shipped) and `OFL-IBMPlex.txt`
(Plex Mono and Sans, reserved font name "Plex", shipped unmodified). `Ui::Text(text, x, y, px, colour)` remains for the editor's screens placed
by hand; new code uses `Layout::Text`. World glyphs that grow with the camera use
`Ui::GlyphFont()`, one large filtered atlas.

## Checking a theme

`--theme ID` runs the client in a theme for one run (not saved), `--blur` turns the blur on,
and `--click X Y FRAME` (repeatable) plays a left click into raylib's own input state on that
frame -- a click sent to the window from outside never reaches it, and a shot's window is
hidden. With them a theme switch is checked the way a player makes it: Settings open, a click
on Interface, a click on a theme, a shot. Every theme was switched to and from at runtime that
way, the blur toggled in glass, and back to Fleet console with nothing out of place.

What the HUD costs, measured in a Release build at 1920 x 1080 with the status, selected-item,
overview, missions, settings and radar windows open (median of three runs, CPU and GPU ms of
the HUD phase, and the whole frame): every theme is within a millisecond of Fleet console's on
the CPU; the soft shadow and the glow cost a little GPU; the blur costs one extra copy of the
world and four small passes. The HUD's CPU time is mostly per-frame text work that does not
depend on the theme -- see #297 for the numbers and what to look at.

## Clay

Clay (zlib, pinned in `CMakeLists.txt`) solves the layout. Its header refuses C++ before
C++20, so it is compiled in `ClayBridge.c` and nothing else includes it: `Ui::Layout` talks
to the bridge's plain structs. If Clay ever limits us, the bridge is the seam to replace;
no window is written against Clay itself.

## Still placed by hand

On `Ui::Layout`: status, overview, the selected item, missions, radar (its toolbar; the
scope is a picture in a box the layout gives), the scanner, chat, the corporation,
settings, F10's screen treatment, the
station, market and hangar, and the map's and the sensor screen's heading, legend and news.
The pictures themselves -- the map's nodes and their labels, the sensor grid, the radar's
scope -- are drawn by hand in the box their layout gives them. No window is placed with
coordinates any more.

## A window on the overlay layer

F10's panel is an ordinary placed window -- it moves, resizes, collapses and is kept in
`ui_layout.json` -- on `Layer::Overlay`, which the game draws after the screen treatment:
a settings window seen through the effect it adjusts cannot be read while adjusting it.
Grouping and stacking are per layer, so it never joins a window below it. It has no
`context`: it is there in space and docked alike. Its content is
`Render::TreatmentPanel`, which the editor's gallery draws too, in a box of its own since
the editor has no desk. A change is written to `look.json` when the mouse lets go of it,
not on every frame of a slider's drag.

## Seeing a window

Synthetic input does not reach the client's window, so a picture of one is asked for on the
command line: `econspace connect ... --open radar,missions,settings --uiscale 1.5 --shot
f.png`. `--open` takes the desk's ids, and opening a window this way is remembered in
`ui_layout.json` like opening it by hand. The docked windows are there once the ship is
docked: `--dock` flies to the nearest station and docks, so `--dock --frames 900 --shot
s.png` is a picture of them.
