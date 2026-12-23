# Input: controllers and the keyboard

Last updated 2026-12-23 (unreleased: a layout for one kind of controller, shared controllers, one-handed play, the gyroscope, the sticks without the game's dead zone, the sticks' and triggers' response, the mouse, controls that stay on or repeat, a walk key, paddles, ready-made layouts, gamecontrollerdb.txt, pausing when a controller is lost; v0.52.6: each control's controller input chosen in the settings menu and ghoulies.ini; v0.36.0: the keyboard's keys set in the settings menu and ghoulies.ini, rumble switch; v0.34.0: Windows' own XInput read directly when SDL lists no controller; v0.24.0: controllers through SDL3, the keyboard as controller 1).

The game reads the Xbox's four controller ports through XInput (the XDK's XPP library), which the runtime replaces natively (`recomp/runtime/host/xinput.cpp`) over SDL3's gamepad API (`recomp/runtime/platform/input.*`).

## What the game does

It asks about one device type, gamepads (`XDEVICE_TYPE_GAMEPAD`, the descriptor at `0x1FCDC8`); any other type has no devices. At start-up (`0x155540`) it calls `XInitDevices`, then `XGetDevices` for the ports with a controller, and opens each. Each frame (`0x1555B0`) it asks `XGetDeviceChanges` what was plugged in or removed, closes and opens ports to match, reads every open port with `XInputGetState`, and, when its vibration option is on, sends each port's rumble with `XInputSetState`.

| Function | Replacement |
|---|---|
| `XInitDevices` | Nothing to reserve here |
| `XGetDevices` | The ports with a controller; what XGetDeviceChanges counts from |
| `XGetDeviceChanges` | Insertions and removals since the last call (or XGetDevices) |
| `XInputOpen` | A handle for the port, or `NULL` with `ERROR_DEVICE_NOT_CONNECTED` (through XAPI's own `SetLastError`). A slot other than 0 is not connected, a pad already open is `ERROR_SHARING_VIOLATION`, and polling parameters without `fAutoPoll` stop the runtime |
| `XInputClose` | Closes the port, stopping its rumble |
| `XInputGetState` | `XINPUT_STATE`: the packet number (it steps when the state changes), the digital buttons, the eight analog buttons, both sticks; `ERROR_DEVICE_NOT_CONNECTED` once the controller is gone |
| `XInputSetState` | The two motors' speeds to the controller's rumble. The original sends it asynchronously and returns `ERROR_IO_PENDING`; here it's sent at once, so the request's status is already `ERROR_SUCCESS` and its completion event, if any, is signalled |

## Controllers

Any controller SDL3 knows (Xbox, PlayStation, Switch and generic pads, over USB or Bluetooth) is read through SDL's standard layout and mapped onto the Xbox controller's:

| Xbox controller | SDL (an Xbox One pad's names) |
|---|---|
| A, B, X, Y | The face buttons by position: bottom, right, left, top (A, B, X, Y) |
| Black, White | Right and left shoulder buttons (RB, LB) |
| Left and right triggers | The triggers, 0–255 |
| Sticks, stick clicks | The sticks (y turned to positive up), stick clicks |
| D-pad, Start, Back | D-pad, Menu (Start), View (Back) |

**Choosing the buttons.** That's the default layout. In the settings menu's Controls page each control has a controller button next to its keys: click it (or choose it with A), then press the button, or push the trigger or stick direction, it should read (Escape, or five seconds with nothing, leaves it as it was). A control reads one input, so the control that had it takes the other's old one. A stick direction or trigger given to a button presses it from halfway and lets go of it below three eighths (so one resting near halfway doesn't press it over and over); a button given to a stick direction or trigger pushes it fully. The choices are `[controller]` in `ghoulies.ini` (each control named as the input it is by default: `a = b` puts A on the B button; black is the right shoulder button, white the left; `none` for nothing), the same for every controller, Windows' XInput included; a file without the section has the defaults. *Default keys and buttons* resets the keys and the controller's layout.

**A layout of its own for one kind of controller.** *This kind of controller has its own buttons* gives controller 1's kind (its maker's and its own number) the layout the page then shows and changes; the others keep `[controller]`. In the file it is a section of its own, `[controller 057e:2009]`, written like `[controller]`; a control it doesn't name is at the default. Two controllers of the same kind share it. One read through Windows' XInput has no number and uses `[controller]`.

Buttons an Xbox controller doesn't have can be chosen too: the paddles of a Steam Deck, an Elite or an Edge (`paddle1` to `paddle4` in the file), a touchpad's click (`touchpad`) and the share or microphone button (`misc`). The page names each button as the first controller itself does as well (Cross, L1, ZR). Five buttons change the whole layout at once, whatever it is: *Swap the sticks*, *Swap A with B, X with Y* (Nintendo's letters are placed so) and the right stick turned round either way; the same button again undoes each.

A fifth, *Turn the camera with the right stick* (`turn_with_stick`), puts the right stick's left and right in the place of the two triggers, which turn the camera on the console, by as much as the stick is pushed. The right stick then no longer hits; `fight_button` does, set to the right trigger if none was chosen. The same button again puts all of it back.

**The sticks and triggers** (`Input::respond`). In order: a trigger's own range (`trigger_deadzone`, `trigger_full`), each stick's response, then the layout (so the right stick's settings stay the right stick's when the sticks are swapped). The response: the dead zone round the middle (`stick_deadzone`, and `right_stick_deadzone` where the right one needs another), the outer one for a stick that no longer reaches its edge (`stick_outer`) and the curve (`stick_curve`: the push to that power, in hundredths). At the defaults the values pass through untouched. The page draws the first controller's sticks and triggers, grey as they are and yellow as the game reads them, and *Dead zone from the sticks at rest* measures where they rest and sets the zone three percent past it.

**The game's own dead zone.** The game reads each axis by itself, 9800 to 32700 for nothing to full (`0xFA4F0`), so the first 30% does nothing and a slanting push bends towards the nearer axis. `stick_direct = on` (*Sticks without the game's own dead zone*, off by default) sends each axis past it (`past_game_zone`), with at least 8% of the stick's own round zone kept so that a stick at rest doesn't move. The mouse's push and the gyroscope's are always sent so. What the game then does with a corner: it takes the length of the two axes and holds it to 1 for walking (`0x923D9`, `0x96412`, `0x908F6`), so the keyboard's diagonals, longer than a round stick reaches, walk at full speed and no faster.

**Several controllers as one.** With `shared_controllers = on` every controller plays controller 1, a button on any of them counting and the larger push of each axis; ports 2 to 4 are empty for the game, and each controller feels controller 1's rumble. For two people, or a controller in each hand.

**One hand.** `stick_shift` names one of the controller's buttons (*Held: the left stick is the right one*): while it's held the left stick is the right one, and the button isn't also the control it would press. A single Joy-Con, with one stick, can hit this way too. With *Stays on* and *Repeats* below, a control needn't be held; with `stick_shift_stays` one press changes the stick over and the next changes it back. `stick_keep` names a button that keeps the left stick's push after it's let go (straight ahead if there was none): pushing the stick most of the way turns it, and the button again ends it. `menu_hold = on` opens the settings menu when Back alone is held for a second.

**The game's button pictures** (`own_buttons`, off by default; `ui/button_pictures.*`). Eight of the game's textures are pictures of the Xbox controller's buttons. With the setting on they are drawn at run time as the player's own, and given in the textures' place as a texture pack's would be (`TexturePacks::set_own`): the first key or mouse button of the control on the keyboard, the letters or signs of the controller that is used (its `[controller]` changes counted), RB and LB for Black and White. What was used last decides, looked at every twelve frames; with the on-screen controls the game's own stay, but for what the layout exchanges. In the scary scenes' row each picture lies over the right third of the one before: the long-named keys (Space, Enter, Shift, Backspace, Tab, Caps Lock) have the sign that keyboards have on them, all of it in the part that is seen, and other names keep to that part.

The game's texts aren't changed. Where a message names a stick or a button ("Press the A Button"; `ui/named_controls.hpp` has the words of the five languages), a line under its words says for as long as the message is up which of the player's own is meant. With an Xbox controller laid out as it comes there is nothing to say.

**Hands that tremble** (`platform/steady_hands.hpp`; all 0, off). `shortest_press`: a button counts once it's been held so many milliseconds. `ignore_repeats`: nor does one pressed again within so many after it was let go. Both act on what the controller and the keyboard give together, before *Stays on*. `steady_sticks` makes the controller's sticks follow the hand up to a third of a second behind.

**Turning the controller.** `gyro = right` or `left` (off by default) makes a controller's gyroscope push that stick, the faster it turns the further: three radians a second are a full push at `gyro_speed = 100`. `gyro_button` names a button to hold for it (none: always). What the gyroscope reads lying still is learnt and taken off. Not for controllers read through Windows' XInput, which has no gyroscope.

**Held buttons.** Each button and trigger can be set, in the Controls page's last column, to stay on once pressed until it is pressed again (`toggled` in `[controls]`) or to be pressed ten times a second while held (`repeated`). This is applied last, to what the controller and the keyboard give together, and rests while the window has no focus; the menu's picture of the controller doesn't change it.

The original controller's face, Black and White buttons are pressure-sensitive; SDL's buttons aren't, so a press reads fully pressed (255). Controllers take the lowest free port as they connect and keep it until they're removed; the player light, where a controller has one, shows the port. *Make it controller 1* on the Controls page exchanges a controller's port with the first (`Input::make_first`), for when a virtual controller or one put aside took it. The page shows the battery of a controller that runs on one, and a line in the game says once when it is down to 10%. Controllers are read while the window is in the background, too. Since v0.46.0, a gamepad waiting at the four-port limit automatically takes a port when one opens; already assigned pads keep their ports.

Rumble: the Xbox's left motor is the low-frequency one, as SDL's. SDL's rumble runs for a set time (at most about a minute), so one the game leaves on is asked for again before that and lasts until the game changes it, as on the console. *Try it* on the Controls page plays the motors for a moment at the strength set.

**Controllers SDL doesn't know.** A joystick without a mapping can't be read as a gamepad: the log and the Controls page name it. A `gamecontrollerdb.txt` in the data folder (beside `ghoulies.ini`), in the format of the community's SDL_GameControllerDB, is read as the game's first frame shows; a controller it maps then takes a port. The Controls page's button by a controller it doesn't know reads the file again, so a mapping put there while the game runs works at once. Only lines with this system's `platform:` count.

**Which is which.** The Controls page lists each controller with the port it plays as, and any that has none. With `pause_controller_lost = on` (*Pause when a controller is disconnected*, off by default) the settings menu opens, pausing the game, when one goes: port 1 always has the keyboard, so the game itself doesn't see that controller leave.

**Windows' XInput as a fallback** (v0.34.0). On one Windows machine with an Xbox controller connected, SDL listed no controller at all for the whole run, while the keyboard worked. When SDL has no gamepad open, the runtime reads Windows' own XInput directly (`XInput1_4.dll`, else 1.3 or 9.1.0, loaded at run time): its four slots are the four ports, and its buttons and sticks are the Xbox controller's own layout, with the shoulders as White and Black and rumble through `XInputSetState`. An empty slot is asked about once a second (asking costs a device scan). As soon as SDL opens a gamepad, SDL's controllers are used and XInput isn't read, so a controller is never read twice. At start the log says what SDL sees, and when SDL sees nothing, whether XInput does (`controller 1: Windows' XInput slot 1, read directly (SDL didn't list it)`). Such a controller also works the settings menu: Back and Start together open it, Start closes it, and its d-pad, sticks and buttons move about it; the Controls page lists it as read through Windows' XInput, and its buttons can be set by pressing them.

## The keyboard

Since v0.36.0 the keys are settings ([controls] in `ghoulies.ini`, SDL's key names, which name a key by its place on a US keyboard, several to a control; the Controls page shows each key as your keyboard's layout names it), set in the settings menu by pressing them; Escape, F1, F3, F9 and F11 are kept for the program (F10 takes a screenshot, F6 twice starts the scene again and F8 is photo mode, each unless a control is set to it). The table is the defaults. Rumble can be switched off there too.

The keyboard is controller 1 (port 0): merged with the controller there, and on its own when none is connected, so the game can be played without one. Port 1 always has a device, as a console with a controller in its first port.

| Keyboard | Controller |
|---|---|
| W A S D | Left stick |
| Numeric keypad 8 4 5 6 | Right stick |
| Arrow keys | D-pad |
| Space, K | A |
| L | B |
| J | X |
| I | Y |
| Q | White |
| E | Black |
| Left Shift | Left trigger |
| Right Shift, O | Right trigger |
| Enter | Start |
| Backspace, Tab | Back |
| F, H | Left, right stick click |

**Ready-made layouts.** The Controls page has four: the defaults; one for a keyboard without a number pad (the right stick on the arrow keys, the D-pad on 1 to 4); one for moving with the arrow keys and hitting with W, A, S and D; and one with the mouse.

**The mouse.** Its buttons can be set like keys (`Mouse Left`, `Mouse Middle`, `Mouse Right`, `Mouse Back`, `Mouse Forward` in the file), and so can the two ways of its wheel (`Mouse Wheel Up`, `Mouse Wheel Down`: one short press for each step, four waiting at most). A click counts as held for at least 50 ms, so a touchpad's tap isn't lost between two looks of the game's. With `mouse_stick = on` its movement pushes the right stick: each move adds to the push, up to full, which falls back within a fifth of a second or so, at `mouse_speed` (pushes under 30% are left out, as the game does, but the direction is the mouse's); the pointer is held in the window while the game plays and has the focus, and is free in the menu.

**The mouse turning the camera** (`mouse_camera`, off by default; `mouse_turn` in `host/comfort.cpp`). The game's triggers only move the place its camera is on its way to, which it reaches about a quarter of a second later. With the setting on, before the game works that place out (`0x78840`) the camera is turned round Cooper by what the mouse moved since the last frame, 0.08 degrees a count at `mouse_speed = 100`, whatever the frame rate; the game then keeps it out of the walls as after any move. It no longer swings round by itself, and isn't brought round for a second and a half after a move. `mouse_invert` turns it the other way. There is no looking up and down: the game's camera has none. What the mouse moved while the game didn't ask (a menu, a cutscene, a loading screen) is dropped. It goes before `mouse_stick`; in photo mode the mouse looks round as the right stick does. Not with `frame_rate = original`. In Japan's layout, where the camera isn't reached, the mouse pushes the right stick instead.

**The game's menus by mouse** (`mouse_menus`, off by default; `Input::mouse_use`). While the pause menu, a message or a page of the book is up, or there is no level and no cutscene, the left button is A, the right one B, and the wheel or a stroke of the mouse (80 counts one way) presses the D-pad once; what the buttons are set to doesn't count there. A button held as that begins or ends is nobody's until it's let go. There is no pointer: the game's menus have no places to point at. Not with `frame_rate = original`, nor in Japan's layout.

**Play with keyboard and mouse**, a button on the Controls page (`play_with_mouse`), sets all of it at once: the two settings above, `fight` on the left button with `fight_ahead`, `own_buttons`, A on Space, E and the right button, B, X and Y on F, R and Q, Black and White on X and Z, the left stick's click on G and `walk` on the left Ctrl. The same button again puts back what was there before, which `ghoulies-before-mouse.ini` beside the settings keeps for a later start; without that file it puts back the default keys.

**Walking.** A key pushes a stick fully. While a key of `walk` is held (none by default), the keyboard pushes the left stick half way.

**Fighting with one button.** While a key of `fight` or the controller's `fight_button` is held (none by default; *Held: fights the nearest ghoul* on the Comfort page, the key at the foot of the Controls page), the right stick is pushed towards the ghoul the game has Cooper look at, as the picture shows it, or the way he faced as it went down if there is none (`host/fight_nearest.cpp`). What he holds is used the same way. With `fight_ahead = on` (*It hits where the camera looks*, off by default, not with `frame_rate = original`) it is the nearest ghoul within 35 degrees of the picture's middle and 24 of the game's units, or straight ahead if there is none. Pushing the right stick yourself goes first, and nothing is pushed in cutscenes, messages and menus. In the USA's and Europe's layout only.

With `[comfort] fight_auto = on` (*Cooper fights by himself*, off by default) the same is done without a button for the nearest ghoul in sight within 12 of the game's units, and Cooper only has to be moved. It keeps to the rules of the room or the challenge (`ghoul_to_hit`, `self_play.cpp`): a kind that mustn't be hit is left alone, so is every ghoul where none may be beaten, where a weapon is asked for and he has none, or bare hands and he holds something; and where attacks are counted or nothing may be broken it does nothing at all. The left stick pushed away from the ghoul lets it be.

F11 and Alt+Enter switch fullscreen (the window, not the game); that Enter isn't Start, even if Alt is let go first. F1 or Esc, or Back and Start together on a controller, open the settings menu (on Android, the system's Back too); in it the shoulder buttons or Ctrl+Page Up and Ctrl+Page Down turn the pages, B leaves it, and Ctrl+F looks for a setting. Three fingers at once on a touch screen open and close it. With `pause_unfocused = on` (the Display page) it also opens when another window takes the focus; that is the default on Android and iOS, where `pause_phone` (on; the Controls page) also opens it when the headphones are unplugged and, on Android, for a call. The button that closes the menu isn't the game's until it's let go and pressed again. Start pressed twice to skip a cutscene doesn't open the pause menu: for half a second after a cutscene that ended within a second of a press, a new press of Start is kept from the game (`hold_back_start` in `host/xinput.cpp`; not with `frame_rate = original`, nor in Japan's layout). Without `mouse_stick` the pointer hides over the window after three seconds' rest.

**On an iPhone or iPad** without a controller or a keyboard the controller's sticks and buttons are drawn on the screen, as the Android app draws its own. `touch_controls` (`auto`, `always`, `never`), `touch_size` (50 to 200 percent), `touch_opacity` (10 to 100) and `touch_height` (0 to 100: how far up a large screen's sides they stand, 35 at first; a phone's fill its height) are on the Controls page there. **Menu** among them opens the settings.

## Not modelled yet

Memory units and other devices in a controller's slots, the voice communicator, keyboards and other device types as the game would see them (none of which the game asks about).
