# Frame timing in Grabbed by the Ghoulies (default.xbe, US)

Found 2026-11-17 by static analysis (`tools/cfg.py` + LLVM disassembly). Addresses are virtual addresses in the retail XBE.

## Clock sources
- The game never reads the hardware directly. It uses XAPI's `QueryPerformanceCounter` (`0x14C29C`, `rdtsc`) and the frequency captured at startup.
- `main` (`0x32390`) stores the start count at `0x50E0D8` and the frequency at `0x50E0E0`, runs init, then loops forever calling the per-frame function **`0x33B50`**.
- `0x1077D0` = seconds since start (x87 result: `(QPC - start) / freq`).

## Delta time: variable timestep, driven by vertical blanks
- **`0xFC3B0`** is a D3D vertical-blank/swap callback (its address is stored as an immediate at `0xFC3A1`, i.e. registered with D3D). Unless paused (`0x4E5CD8`/`0x4E5CDC` flags), it increments a vblank counter (`0x5096D8`). When the callback data says a frame was presented (flag bit 0), it stores **vblanks since the previous present** in `0x5096D0` and remembers the current count in `0x5096D4`.
- **`0xFC030`** is the first call of every frame:
  - `rate` = 50 (PAL mode, flags `0x5096E0`/`0x5096E4`) or 60.
  - `dt = vblanks / rate`, clamped to `5.0 / rate` (≈83 ms at 60 Hz) → **`0x5096C0`** (float seconds). Raw QPC delta since start → `0x5096BC`.
  - `x = dt * 300 + carry` → integer ticks this frame **`0x5096C4`**, fractional carry **`0x5096C8`** (a 300 Hz tick accumulator).
- `dt` (`0x5096C0`) is consumed across the frame, e.g. countdown timers `t -= dt` in `0x33B50`, and passed into the Rare audio layer (`0x15B780`).
- On the Xbox the game presents every 2nd vblank → dt = 2/60 (30 fps).

## Busy-wait loops (replace for efficiency)
- **`0x32680`** spins on `QueryPerformanceCounter` until a target time. It burns a full CPU core.
- **`0x32700`** is the disc-error screen, where about 150 places that open or read a file go when they can't: it draws its message into the front buffer and loops at 50/60 Hz using that spin-wait, for good.
- In the port these become real sleeps (`std::this_thread::sleep_until` with a short final spin), important on low-end boards and laptops.

## The frame rate unlocked (v0.40.0)

`0xFC030` is replaced natively (`frame_clock` in `recomp/runtime/host/d3d.cpp`): with the settings' `frame_rate = original` it computes exactly what the original does (vblanks since the last present over the rate, the 5-vblank clamp, the 300 Hz ticks, the counter's low word at `0x5096BC`); with `60`, `display` or `unlimited` the host clock's time since its last call stands in for the vblanks (the first frame two vblanks, as the console's), with the same clamp and ticks. Nothing in the game reads the tick count, and the step is passed on as a float, so the game moves by real time at any rate.

**Pacing** (`frame_pacing`, at the end of `Swap`): original, the console's vblank after the game's interval (2: 30 fps); 60, sixty a second by the clock; display, the screen's refresh rate (`Window::refresh_rate`), with vsync by taking the window's next image early (`Renderer::acquire_early`: it waits for the refresh, so the game reads its input just after one; with the render thread, the default but on Apple's systems, the clock keeps that rate instead; `shortest_delay` can have the game wait for its own frame before that, `graphics.md`); unlimited, no wait without vsync. Every frame gives up the guest processor for 2 ms at least, and the wait for the display is a sleep until just before the refresh: the game's other threads run only while the main one waits, as on the console in Swap's vblank wait. The vblank callback still runs for each real vblank that passed.

**Latent bugs a shorter step finds.** The console never gave the game a step under 1/30 s. The screen transitions' updates (`0x12BC80`, `0x12BDD0`) count a timer down only while it's above zero and move on only once it's below: a timer landing on exactly zero stalls them for good. The transition opened at `0x12BD2C` starts at 1/60, so a step of exactly 1/60 left the game on its loading screen before the first fight. Both are replaced natively (`game_fixes.cpp`), as the originals but for a timer landing on zero counting as just past it. Checked at 30, 60 and unlocked (lavapipe, about 40 frames a second in the menus, 18 in the fight): the story, the loading and the first fight play through. Other code that assumes a long step may still turn up; `frame_rate = original` is the console's timing exactly. `QILIN_FIXED_STEP=seconds[,after]` gives the game that step every frame (from `after` seconds in) whatever the time, to try a 144 Hz step (0.00694) on a machine that can't draw that fast.

**What went by the frame** in the game's own code is mended beside the lifted functions (`game.hpp`'s hook lists; a change to one needs the game lifted again), except with `frame_rate = original`: the shadows, cloths and imps' marks in `game_fixes.cpp` (`graphics.md`), and in `time_world.cpp` the camera of the scenes where buttons are pressed in time (`0x84E50`), whose jolt at each beat drew a new random angle every frame, and now does 30 times a second.

**What moves by the frame.** Some of the game's code adds, shrinks or rolls a chance once a frame without the time step, right only at the console's 30 frames a second. Unless `frame_rate = original`, and only for steps under 1/30 s, the runtime gives each frame its share of that amount; under `game_speed` (`runtime.md`) also with those, the share then being that of the slowed time. For the characters, effects and scenery it does so in `time_actors.cpp`, beside the lifted functions (`game.hpp`, `kTimeActorHooks`, so a change to that list needs the game lifted again). With s the frame's step times 30:

| Function | On the console, each 1/30 s | Now, each frame |
|---|---|---|
| `0x48F90` camera shakes | the offset changes side; once its time is up it shrinks every second frame | the same on 30 frames a second (a tick), else held |
| `0x3FB80` pieces of broken things | speed added to the place, 0.05 off its height, spin × 0.95 | s of the speed, 0.05 s, 0.95^s; the same arc through the same places |
| `0x44A90`, `0x446A0`, `0x10CFE0` bits of scenery thrown off | speed added, a damping, at rest below 0.0003 (squared) moved | s of the speed, the damping over that time, at rest below 0.0003 s² |
| `0x6EA00` ghouly key | rises 0.2, turns 0.06 | s of each |
| `0x6CFD0` breaking key | turns by an amount that shrinks to 0.992 | the sum of those turns over s, 0.992^s |
| `0x76720` electric sparks | 40% chance of another picture | the same, on a tick |
| `0x57450` portrait | 1% chance of a blink | the same, on a tick |
| `0x5D710` rippling cloth | phase + 0.01 a draw | + 0.01 s, whole turns left out |
| `0x76390` dust from a character's bones | three bones puffed every second frame, over once none is left | the same, on ticks |
| `0xCBD90` a thing thrown at its target | off the aimed arc by 1.5 frames' fall for each second flown | the missing 1.5 (1 - s) of a console frame's fall added at the throw; the same arc |
| `0x1488D0` its flight | its speed's way and its own radius (about 2) on top, each frame | the way and s of the radius |
| `0x80200` a leap, `0x133E50` a knock-down | below its arc by half a frame's fall for each second in the air | the missing (1 - s) of the console's added to the height; the same arc |
| `0x9FA80` the blunderbuss with the trigger held | the recoil's animation (about 0.42 s), its end found at the 13th frame, the shot at the 14th (0.467 s) | its end kept back until the shot falls on that frame of the console's |
| `0x7D5A0` the right stick let go with a gun in hand, in the first 0.2 s | noticed if it falls by more than 0.05 in a frame: a blow with the gun, not a shot | also compared with where it was at the last tick |
| `0x78630` the camera brought round by itself, near walls | its goal is 1/30 s of turning (21 degrees) ahead of it, and it goes there the faster the farther that is | the goal as far ahead (from `0x78840`, one of `kComfortHooks`) |

A tick is counted at `0x33C80`, which runs once a frame just after the clock.

**The game's total times** are sums in floats: `0x4DEA60` (every frame's whole step), `0x4312C8` (all scenes', at the game's speed; textures with several pictures go by it), `0x4312CC` (the scene's) and `0x4312D0` (its play's). The first two are never set back. By arithmetic, at a step of exactly 1/240 s they run 5.5% fast from 68 minutes on, 6% slow from 2 hours 13, 88% fast from 19 hours and stand still from 29; at 1/144 s 12.5% fast from 4 hours 36 and still from 33 hours; at 1/60 s never more than 6% off within three days. Unless `frame_rate = original`, `time_actors.cpp` keeps the sums in doubles from `0x33C80` and gives the cells the nearest float.

**Interface, light and effects by the frame.** Some of the game's code counts frames, or does something once a frame, whatever the time step. `time_ui.cpp` times six such functions beside the lifted originals (`game.hpp`, `kTimeUiHooks`: a change to that list needs the game lifted again). A tick is a frame in which one of the console's 30 a second starts, counted from `0x4DEA58` (the frame's number) and the step. Unless `frame_rate = original`, and only for steps under 1/30 s:

| Function | On the console, each 1/30 s | Now, each frame |
|---|---|---|
| `0x109810` shaking the stick to break free | shaken if it moved more than 0.3 since the frame before | judged at a tick by how far it moves in 1/30 s |
| `0x1185E0` the level's light flickering (scripts) | a new brightness every second frame | every second tick |
| `0xFDDA0` lamps of random colour or reach | a new one when the frame's number has none of the lamp's bits | the tick's number, at a tick |
| `0xEE560` an effect's particle landing | a sound if more than 5 frames since the last | more than 5 ticks |
| `0x19B40` a step's sound (the player's) | from standing, the walk's slow gear gives way to the fast one before its first footfall | that footfall now comes first: the fast one's is left out if it follows within 0.1 s |
| `0x11B7F0` the shimmer over a level's marked surfaces | its noise moves by 0.002 | by 0.002 of the step x 30 |
| `0x1301A0` the health roulette | another number | at a tick |

**Counted in frames.** Six functions count their own calls and never read the step; `time_more.cpp` has them count ticks instead (`game.hpp`, `kTimeMoreHooks`, lifted again after a change), under the same conditions:

| Function | On the console, each 1/30 s | Now, each frame |
|---|---|---|
| `0x1137E0` a pair of curtains drawn open or shut | 0.008 of the way, 100 times (3.3 s) | the same, on a tick |
| `0xD9640`, `0xE62F0`, `0xDDF20` menu screens whose large picture fades in once loaded | 1/20 more of it, after 7 frames, 1 or 10 | the same, on a tick |
| `0x12C340` the screen between scenes, `0x475B0` another | 15 frames (0.5 s), or 5, until the picture is drawn under the text and effects instead of over them | as many ticks |

## Consequences for the port
1. **High refresh rate (144 Hz etc.)** (done in v0.40.0, above): override `0xFC030` with host C++ that sets `dt` from real elapsed time (high-resolution clock), keeps the 5-frame clamp and runs the same 300 Hz tick accumulator. No render interpolation needed for the common case. The existing Windows Ghoulies recomp also runs at 60 fps/uncapped at correct speed after replacing its frame timer, which supports this.
2. **Risk:** the Xbox never produced dt < 1/60 s. Any code that applies a per-frame (not per-dt) factor, such as damping, would run faster at 144 Hz. Mitigation: playtest at 30/60/144/240 Hz against xemu; keep an optional fixed-step mode (logic at 60 Hz plus render interpolation) as a fallback if specific systems misbehave.
3. **Vsync/presentation:** our Vulkan presenter calls the game's vblank callback semantics directly (or the override bypasses them); frame pacing comes from the swapchain (FIFO / mailbox / VRR), not from spin loops.

## Measuring stutter: `QILIN_PROFILE`

`QILIN_PROFILE=1` (or `=<file>`) samples the game thread's call stack about a thousand times a second, each sample with the frame it fell in, and records every frame's time (`host/profiler.cpp`). At exit it writes `profile.txt` (or the file named): the run's average, 1% and 0.1% lows as the overlay counts them, the frame-time percentiles, the game's part of a frame by percentiles (what is left of a steady rate's time), the slowest 1% of frames against the rest by function (inclusive and leaf), the 25 slowest frames each with its heaviest functions (frames alike to half a millisecond by the game's part, as at a steady rate all of them are), and `<file>.folded`, every stack folded (`slow;` or `other;` first) for flame-graph tools. `<file>.frames.csv` has every frame's times, one a line, to graph or to compare two runs. Elsewhere than on Windows there are no stacks: the report has the frame times' part alone, and the CSV. `QILIN_PROFILE=0` is off, and a file that can't be written is said at the start. An F9 capture's frames are left out. Names need the build's PDB, or afterwards `tools/check/profile_names.py BUILD profile.txt`, which finds each function of a plain build in its object files: configure with `/Zi` in `CMAKE_CXX_FLAGS_RELEASE` and `/DEBUG` in `CMAKE_EXE_LINKER_FLAGS_RELEASE`. Lifted functions are named by their guest address (`fn_0011C240`). With the scripted self test it is how the mansion's slow frames were found (the vertex arena, `graphics.md`) and the stalls from files: a file the game wrote, closed on Windows, can take seconds while the antivirus looks at it, so closes and the save history's copies happen on a thread of their own (`kernel_io.cpp`'s `Closer`).

After the percentiles come consistency (the frame times' standard deviation, and how much a frame's time differs from the one before on average: judder at a steady rate) and how late frame waits ended, in all and the scheduler's part; each of the 25 slowest frames says the same of its own wait. `<file>.worst.folded` has the five slowest frames' stacks, `frame <n>;` first. `QILIN_PROFILE_THREAD=render` samples the render thread (`gfx::make_threaded`) instead of the game's, each sample still in the game's frame. `QILIN_PROFILE_LINES=<part of a name>` adds where the functions so named spent their own time, by source line (code inlined into them by its own file and line), over every frame and over the slowest 1%. `QILIN_PROFILE_FROM=<frame>` leaves the frames before it out, so a room is measured without the title, the menus and the loading before it; with `--headless --virtual-time --press` two builds then sample the same frames.

Self test, GTX 1080 Ti, 60 fps cap, 4× resolution, 64:27 (before → after these changes): average 56.1 → 59.9 fps, 1% low 26.3 → 59.0 fps, 0.1% low 21.4 → 51.8 fps (what is left there is the save's frame, 72 ms: about 60% the game's own code, the rest new textures, shaders and pipelines for the scene after it, and scene loads of 18 to 25 ms), 99th percentile frame 32.6 → 16.69 ms, 99.9th 16.70 ms, no frame wait more than 0.04 ms late. Uncapped: 205 fps average, 1% low 67.3 → 76.0 fps, 99th percentile 14.1 → 12.6 ms.

### Where a start's time goes: `QILIN_START_STEPS`

`QILIN_START_STEPS=1` has the log say each step of the start as it is reached (the game's program read, the settings, window and controllers, the sound device, the disc and the hard disk, the graphics card, the first picture handed over, the first that isn't black; `start_steps.hpp`), with the milliseconds since the program began and since the step before (on Windows its loading by the system included). For the last one each picture is read back until one isn't black, which makes these few pictures slower than a player's. Unset, a step costs one test. The first start after the computer's is the slow one: the files aren't in the system's memory yet.

### The pause menu

The game draws the whole room behind its pause menu, so there `limit_now` holds 60 frames a second at most (a lower limit still holds; the original rate, photo mode and virtual time are left alone).

### Ending a frame's wait on time

With a frame rate cap (`frame_pacing`), a frame that has time to spare sleeps in the scheduler (`sched::pace_until`) until 2.5 ms before its time, the guest's other threads running meanwhile, then waits the rest on the host (`sched::precise_wait_until`: a high-resolution waitable timer on Windows for any part over 2 ms, then a spin). The scheduler gives the thread back up to about 2 ms late (its clock thread's wait), and Windows' high-resolution timer ended sub-2 ms waits up to 1.7 ms late, so the last stretch spins, holding the guest's processor; the other threads have the rest of the frame. On Windows the spin keeps the host processor too, at `THREAD_PRIORITY_HIGHEST` for those 2 ms, rather than yielding it at each look at the clock: with a build running beside the game, a thread that yielded got no boost back and waited up to 2.8 s for its turn (Windows rescues a starved thread after about 4 s). When `pace_until`'s time is up the game thread goes first among the threads of its priority and takes the processor from the running one if it shares that priority; otherwise it waited for that thread's next wait or the end of its 20 ms quantum. A frame that's already late gives way for up to `kYield` (2 ms) through `sched::yield_until`, which ends as soon as no other guest thread is ready and no DPC is waiting. Elsewhere than on Windows the last stretch is as long as sleeps there have lately needed, 0.2 to 2 ms (twice how late they ended, longer at once and shorter over some 16 waits), which leaves the processor idle for most of what was spun. `frame_limit` (30-500, with `display` and `unlimited`) and `unfocused_limit` (15-500, while another window has the focus, with `60` too) are kept by the same clock (`clock_rate`); `battery_limit` (15-500, while the computer runs on its battery, asked of the system every ten seconds, with `60` too) joins them, the smallest that holds counting (`limit_now`); a limit at the display's rate or above leaves the pacing to the display, and `original` has none of them. On Windows the spin follows the timer's lateness as well (0.3 to 2 ms, `sched::spare_processor`; up to v0.54.0 only while `battery_limit` or `unfocused_limit` held), at the price of a late frame when the timer is suddenly later than it has been; with `original` it is always the 2 ms. On a computer kept full by compilers the wait took 3.5 million processor cycles a frame, not 6.9, at 60 a second, and 4.5, not 6.1, at 144, and its frames ended no later (99% within 0.011 ms either way). `cool_when_hot` (Android and iOS; off) caps every setting at 30 while the device says it is hot. Without a cap the 2 ms yield every frame is kept as it was; Original mode waits for its vblank the same precise way.
