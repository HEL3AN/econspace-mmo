# Performance: the budget and the bench

EconSpace is meant to run on weak hardware, and to keep running on it as the look grows
(solid built objects, the wormhole shader, the gate field). This page is the budget, the
repeatable measurement that holds the game to it, and how to read it. The tracking issue is #363.

## The budget

A **minimum spec**: integrated graphics of the Intel UHD 620 / UHD 770 class, 1920x1080, default
settings, a busy scene: 60 fps with headroom, which is a frame of at most about 12 ms. Settings
below the default (2D built objects, treatment off) must reach 60 fps on the weakest of the class.

Only a **Release** build says anything (`-O3`; a Debug build is two to five times slower and
points at the wrong costs).

## Low graphics

On a slower machine, turn on **Settings → Display → Low graphics**. The client draws
built objects in 2D, skips screen treatment and window blur, and limits both paint
budgets to 0.5 million pixels each. A lower budget stays lower. The switch is saved
on this machine in `ui_settings.json`. Turn it off there in Display or choose
**Restore graphics settings** in F10 to return to your previous choices.

The bench ignores this switch so a saved preference cannot change a reference run.
With the shipped paint budgets, use the last command below to measure the same
rendering choices as Low graphics.

## The bench

```sh
cmake -S . -B build-release -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build-release
python tools/bench.py ./build-release/bin                       # every scene, as a table
python tools/bench.py ./build-release/bin --scenes battle,hud --frames 600
python tools/bench.py ./build-release/bin --notreat --builtlook 0 --json lowest.jsonl
```

The script starts a private server on a free port with a throwaway world, runs the client once
per scene and stops the server. The client's own interface is `econspace connect HOST PORT
ACCOUNT SECRET --start random --bench SCENE|all [--warmup N] [--frames N] [--builtlook 0-4]
[--notreat] [--size W H] [--theme ID]`; it prints **one line of JSON per scene** on stdout and
nothing else there, so a line can be pasted into an issue as it is.

**What is fixed.** The client cannot exist without a server, so the bench is a connected client;
but the world it draws is not the server's. Each scene is built in the client from a few
numbers (`src/game/core/GameBench.cpp`) and put in place of the layout and the snapshots, so
the same frames are drawn whatever seed the server has and whoever else is in the system. The
camera, the zoom, the pilot's ship and the selection are fixed, the world clock is frozen (a
material that turns or pulses is drawn at the same moment every frame), nothing reads the
keyboard, and the built-object governor is off. The window is 1920x1080 unless `--size` says
otherwise, hidden, with vertical sync cleared, and the machine's saved settings (built look,
paint budgets, blur) are not read: the defaults are measured, and the JSON says which. Frames
are uncapped: 120 warm-up frames, then 300 measured.

| Scene | What it covers |
|---|---|
| `station` | a trade hub as solids at the default look, near (it fills the screen) |
| `station_far` | the same, far: one object among a planet, traffic and the sky |
| `gate` | a jump gate, a wormhole mouth and a roaming hole, with a few ships |
| `battle` | a dozen ships firing, three locks held, two on the pilot; overview, target and radar open |
| `crowd` | 160 ships and 12 pilots in one system, brackets and names on all of it |
| `hud` | six windows: status, selected item, overview, radar, chat, scanner |

**The line.** `gpu` names the card as the driver does (`GL_RENDERER`, `GL_VENDOR`,
`GL_VERSION`): that is how a line says which GPU really ran. `settings` has the built look, the
treatment (on or off, off also when its shaders failed to compile), the theme. `cpuMs` and
`gpuMs` have, per phase, the mean, median, 95th and 99th percentile over the measured frames, in
milliseconds:

- `update` (input, prediction, the snapshot), `world` (sky, objects, markers over them),
  `treatment` (the screen passes and the copy to the screen), `hud`, `present` (the swap).
- `built3d` is on the CPU only: the time spent handing built objects over as solids, which is
  inside `world`; the GPU has no mark inside a phase.
- `work` is every phase but `present`; `total` is the whole frame. A driver or a display can hold
  the swap to a refresh, and then `present` is the wait, not the game's cost: **read `work`**, and
  on the GPU side `gpuMs.work`, which is what a faster or slower card changes.

GPU times are timer queries between the phases, read back a few frames later, so a phase that is
cheap on both sides reads as its CPU time (the GPU was waiting for it).

**Determinism.** What is drawn is identical from run to run; what is not is the machine. The
numbers move with whatever else runs on it (a compiler, another game), with the GPU's clock
state, and with the driver, so measure on a quiet machine, run twice, and compare the medians
(`p50`) rather than the means and the p99s, which a single hitch moves.

## Finding why, not how fast

The bench says that a scene is slow and in which phase. To find out why, use a frame analyser on
the same scene: Intel GPA (frame analyzer and its experiments) on an integrated GPU, RenderDoc
(per-draw cost, overdraw) anywhere, NVIDIA Nsight on a discrete card. In the game, F9 shows the
same phases live, with counters (objects, material binds, passes, scissor changes) and sections.

## Data from players' machines

The client reports to the server it plays on, every five minutes while flying: it times 600
frames, then sends the GPU and driver names, the window size, the settings that decide a frame's
cost (built look, treatment, theme) and the median, 95th and 99th percentile of CPU and GPU time
per phase (update, world, treatment, hud, present, total). The server logs one line, at most one a
minute per pilot, and keeps nothing else:

```
perf: pilot gpu="Intel(R) UHD Graphics 770" vendor="Intel" driver="4.6.0 - Build ..." res=1920x1080 look=2 treat=1 theme="fleet" frames=600 update=0.10/0.20/0.40(gpu ...) world=... total=8.30/9.10/14.00(gpu ...)
```

(each phase: CPU p50/p95/p99 in ms, then the GPU's in brackets). After a playtest, `grep "perf:"`
the server log. The player can turn it off in Settings ("Share performance data with the
server"); it is on by default for the playtest. `econagent` sends nothing.

## Reference numbers

A desktop discrete GPU (NVIDIA RTX 3060 Ti, driver 621.40), Release, 1920x1080, default settings
(built look Shadows, treatment on, theme fleet), 400 frames, medians. On a card this fast the
GPU's work is small and the driver holds the swap to the display's refresh (a frame of 8.3 ms
whatever the scene), so the CPU columns here read the wait, and the figure to read is the GPU's
work:

| Scene | GPU work, default | GPU work, 2D built objects and no treatment |
|---|---|---|
| station | 0.8 ms | 1.1 ms |
| station_far | 1.8 ms | 0.6 ms |
| gate | 1.4 ms | 1.3 ms |
| battle | 1.7 ms | 0.3 ms |
| crowd | 1.9 ms | 0.7 ms |
| hud | 1.3 ms | 1.0 ms |

The treatment's passes are the largest single GPU cost in most scenes (0.5-1.3 ms of the
default's 1-2 ms here); the HUD is the largest CPU cost in `battle` (about 5 ms of CPU: the overview, the
radar and the target window) and `hud`. Two runs one after the other agree to within about
0.1-0.9 ms on these GPU figures and 0-15% on the CPU work, on a machine that was also compiling.

**Not yet measured on an integrated GPU.** The desktop these were taken on has an Intel UHD 770 as
well, but its display is on the discrete card, and a Windows OpenGL context follows the display's
adapter: setting the per-app graphics preference to "Power saving" for `econspace.exe` (registry
key `HKCU\Software\Microsoft\DirectX\UserGpuPreferences`, `GpuPreference=1;`) did not move the
bench off the discrete card (the line's `gpu.renderer` said so). The 12 ms budget on the
reference integrated GPU is therefore still to be confirmed by running `tools/bench.py` on a machine
whose display is on the integrated GPU (the playtest laptop, or this desktop with its monitor on the
motherboard output), and the playtest's `perf:` lines will say the same from every machine. The
defaults have not been changed on a guess.

## Software rendering in CI

The separate **Software rendering** workflow compares graphics pull requests with their
base on the same Linux runner. A manual run compares the selected commit with its first
parent. Both Release builds finish before measurement. Each runs the six scenes with its
own data under Xvfb at 1920×1080 with Mesa llvmpipe, two rendering threads, 30 warm-up
frames and 90 measured frames per scene. Both runs explicitly select Fleet so a change
to the default theme still gives a like-for-like comparison. To test another theme
locally, pass its id to `tools/bench.py` with `--theme`.

The job summary shows median frame time on the CPU clock, including presentation.
Presentation is also listed separately so a wait at the swap is visible. A scene that
takes at least twice as long gets a warning. Rerun a surprising result and check it on
hardware. Missing scenes, mismatched settings or a different renderer invalidate the
comparison. This check is independent of the required Linux build and the 12 ms target
on integrated graphics.

## Reference integrated GPU

The gate for a release is the bench on a desktop's integrated GPU (Intel UHD 770; Windows
Settings > System > Display > Graphics, a per-app preference of "Power saving" for the
Release `econspace.exe`). The bench line's `gpu.renderer` confirms which card ran.
