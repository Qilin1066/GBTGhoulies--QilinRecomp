# Changelog

All notable changes to this project are recorded here, newest first. Past entries are never rewritten.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and versions follow [Semantic Versioning](https://semver.org/spec/v2.0.0.html):

- **0.x.y** while the recompiler is being built. A **minor** bump (0.**x**) is a milestone, for example a new lifter slice or the runtime booting. A **patch** bump (0.x.**y**) is a fix.
- **1.0.0** will be the first build that plays the game end to end at original spec.

Each release is a git tag (`vX.Y.Z`) with a matching GitHub release. The version is set once, in `project(... VERSION ...)` in `CMakeLists.txt`, and `qilin --version` prints it.

## [Unreleased]

- This update builds the whole game once more, as at the first start; your saves and settings stay as they are.
- The launcher says where the unpacked disc and the compiled files go as you choose your disc, and lets you pick another folder there.
- Linux and Steam Deck: the downloads read Nintendo's Switch 2 controllers by USB cable (they need the system's libusb, and leave to open the controller, which the `steam-devices` rules give).
- Setting the game up in Recomp Launcher, or with `--setup`, says before the disc is unpacked, not minutes later, that Vulkan 1.3 or room on the drive is missing. A folder with too long a path is named as the reason when a build fails.
- Recomp Launcher no longer asks for another disc when the drive is too full to unpack the one you chose: it says so.
- Linux: started by a program that is an AppImage, the launcher no longer takes that program's libraries for a missing graphics driver.
- Reports leave out your account name in Windows' short form (`ALICES~1`), where the home folder is reached by a link, and where the name has accents, too.
- When the game froze and Windows closed it, the launcher says so.
- "This download is incomplete" is said only when a file is gone. A file that an antivirus holds for a moment is waited for.
- The launcher starts faster from FAT and exFAT drives (many USB sticks and cards): the game's files are no longer read whole each time.
- Files that Finder or Explorer leave in the download's folder no longer have the game built again.
- Linux: the game is compiled for one C library version (2.35) instead of your system's own. It keeps starting after Bazzite, Silverblue or SteamOS go back to an earlier image, and inside a Flatpak's or Steam's container.
- Linux on ARM: the game is compiled for every 64-bit ARM processor, no longer for what the compiler takes yours to be. On some, such as the Snapdragon 8 Gen 2, that could end a game with "illegal instruction".
- Android: with another window over or beside the game (a floating panel, a chat bubble, a split screen), touching the game puts it in front again. The controls stayed dead for as long as that window had the focus. While the game is still loading it isn't paused for such a window any more: the menu stood on a black screen.
- Android: back from another app, the picture goes to the window's new surface at once, also on phones whose driver doesn't say that the old one is gone.
- Android and iPadOS: when the system runs short of memory the game lets go of the texture packs' pictures it holds ready. It was never told.
- Windows: the game no longer stands still for good when the graphics driver asks something of the window while the game waits for the picture or for another of its threads, as a switch to full screen can bring about.
- Android: a window surface that is lost again as soon as it is made (the app left just as it came back) no longer ends the game.
- The settings menu keeps saying why it paused the game when another message comes meanwhile.
- A scene with more models than the graphics memory set aside for them holds no longer costs the processor time for each model that finds no room (#2).
- Windows: in a data folder with a very long path (some 145 characters and more) saves are written at once and with their earlier copies, and are backed up and put back. Your progress was only written late there, and other changes to a save were refused.
- A save cut off in its middle, by a crash or a power cut as the game saved, is put back whole at the next start. Only one left empty was before.
- A short lack of memory while the compiled shaders are saved no longer ends the game.
- NVIDIA cards: a crash that could follow when the graphics card stopped and was started again is mended.
- FSR 3 and its frame generation: the first pictures after turning them on show the game alone, nothing left over from what the graphics card's memory held before.
- A stick or a button that hangs as the settings menu is closed no longer holds back the other controls.
- The full screen takes the refresh rate of the monitor it is on, also after it was moved to another one.
- Windows: texture packs can load PNG files from folders with very long paths.
- Mute: a switch on the Game page, and a key or a spare controller button of your choice for it.
- Least delay (Display page): one button for the settings with which a press is seen soonest.
- The frame rate counter (F3) says what holds the picture rate back when it falls behind: the graphics card or the processor.
- The settings menu, left open, takes less of the computer while a controller is connected too.
- The game no longer writes the graphics driver's compiled shaders in the middle of play, but while the settings menu is open, or when you quit; the window closes at once.
- Texture packs: PNG textures load faster.
- Sound: when the system changes to another playback device (a Bluetooth headset connecting), the game no longer stands still until that one is open.
- Steam Deck: in game mode the full screen box in the menu is the desktop's setting only, F11 leaves the game over the whole screen, and the screen's refresh rate is left to game mode.
- A message the game writes for the console's debugger goes into the log. It ended the game.
- When one of the game's own checks fails, the message names the check and what the game said of it.
- A sound group let go of while one of its sounds still plays goes on until that sound is over, as on the console. It ended the game.
- The first press of Enter, or of a controller's A, does what the menu's highlighted button says, in its questions too, and a key held since the game answers nothing. It did nothing where a mouse or the program itself had opened the question. The same goes for the launcher.
- Launcher 48: moving the files folder, or unpacked discs, to another place no longer loses the rest of a file the drive couldn't read to its end. Such a file stays where it is, and the launcher names it.

## [0.56.0] - 2026-12-27

- Laptops and handhelds: while the game waits for its next picture the processor can rest. A clock woke it a thousand times a second.
- Mac: the game's picture is shown in its window. The window could stay black, with the game running and heard behind it.
- The launcher prepares the game's graphics right after building it (a few seconds). The very first start no longer has to look for them on the disc while you play, and doesn't halt for them as its first pictures appear.
- Windows: the start after one that showed no picture leaves other programs' overlays out from the beginning, and so does `QILIN_VULKAN_LAYERS=off`. They were loaded once before.
- Less work for a graphics card with memory of its own: it keeps the rooms' and characters' shapes there instead of fetching them from the computer's memory for every picture. The pictures are the same.
- Music and filtered sounds are mixed in about two thirds of the time, with the same sound bit for bit.
- Sounds with a place in the room take a little less of the processor, and sound exactly the same.
- Sound: on a Bluetooth headset whose microphone is in use, and other devices of a low sample rate, music and voices no longer have a harsh hiss or ringing over them. Every other device sounds exactly as before.
- Backups of the saves: after your computer's clock was set back, a new one is the first in the list. It was listed as an older one, and was removed before older ones were.
- A saves backup keeps each file's time exactly, and putting one back restores it. It could be a second or two off.
- The launcher's download line and building time are wholly in German, French, Spanish and Italian. The time left was in English.
- The launcher calls a disc image damaged only when it is. A full drive or a folder that can't be written to is named for what it is.
- Windows: a download or update in the launcher that breaks off goes on where it stopped. It began again from the start.
- The launcher finishes an update that was cut off (a power cut, say) the next time you start it, and its leftover folder of over 1 GB is removed. A "Play ..." file to start is always there.
- The launcher's Update button finishes. 0.55.0 and 0.55.1 still stay at "Unpacking and installing..." when updating to this version, though it is in place by then: end the launcher (on Windows with Task Manager, or restart the computer) and start it again.
- The launcher waits longer for an antivirus that is still reading the game it has just built, and tries once more when one is in the way, where the build used to fail.
- The launcher says so when its folder is on a drive that was taken out during a build, or when the drive with the temporary files is the full one.
- Linux, Steam Deck, Mac and Android: on a device busy with other programs the game's work goes first, as it already did on Windows. On Android the system is also told how much time the game's pictures need, so that it gives them fast enough processor cores.
- Building leaves less on the disk: the recompiled code goes once the game is built (not on a Mac), and on Linux no second copy of it stays in your home folder.
- "Room on the disk" in the launcher also shows the download itself and what updates that didn't finish left beside it, which can be removed there.
- The launcher's line on which file to choose is in German, French, Spanish and Italian too.
- Windows: the launcher finds a disc's files in a very deep folder, on a network drive too.
- Windows: the game plays from a disc image in a very deep folder (paths of more than 260 characters), and saves can be restored from one.
- Windows: the game no longer keeps one core of the processor busy as long as it runs, so a laptop stays cooler and its battery lasts longer.
- Mac, iPad and iPhone: textures seen from far away have the detail the game asks for, and FSR 3's sharper textures work. Metal ignored both.
- Android: a phone that goes off or restarts just after the game was built no longer leaves half a game that counts as ready. The app sees that it isn't whole and offers to build it.
- Android: when memory is short and Android ends a part of the build, that part is started again, up to twice, instead of the whole build stopping. After that the app says that memory ran out.
- Android: Play pressed right after leaving the game waits up to eight seconds for it to end. After three, the new game could be closed together with a last one that was still saving.
- RecompLauncher shows a whole disc image that matches Redump's record of the USA, European/Australian or Japanese/Asian disc as verified.
- A `gamecontrollerdb.txt` saved in Windows' Notepad is read in full. One saved as "Unicode" gave no layouts, one saved as "UTF-8 with BOM" lost its first.

## [0.55.1] - 2026-12-25

- Android: when the game is closed it gets up to five seconds to finish what it is writing. After one second a save or the settings still being written could be cut off.
- Linux: the launcher builds the game properly where it was started from another program's AppImage or in a shell with a developer's compiler settings (NixOS, say), and says plainly when the system's security rules (SELinux, AppArmor) refuse a program. On Bazzite and Silverblue its advice on Vulkan drivers names the right command.
- Messages about other releases of the disc say plainly that they aren't officially supported.

## [0.55.0] - 2026-12-25

### Updating from 0.54.0

- The game has to be built again after the update, a few minutes as the first time. The launcher does it by itself and doesn't unpack the disc again; the Android app asks for "Build game"; on an iPad or iPhone, "Play on iPad" on the Mac installs the new one, and the disc there stays.
- Your saves and settings stay as they are: every setting of 0.54.0 is read with the value you gave it. Going back to 0.54.0 for a while and returning loses none of them, new ones included.
- Keep a disc image or an extracted disc outside the download's own `kit` folder, and move it out before you update: the launchers up to 0.54.0 delete what they don't know there. The new one leaves a disc alone, or says where it is and to move it first.

### Changes you will notice without turning anything on

New options that change how the game looks or plays are off, or neutral, until you turn them on, but for the first three here.

- Controllers: the one you press a button on plays, where a second one, or one that came back on another port, did nothing. **The controller in your hands plays** on the Controls page turns it off (`any_controller`; not at the original frame rate).
- The game pauses when the computer slept, or on Windows when its screen went dark, instead of a fight going on before you are back (`pause_asleep`, on unless turned off; phones and tablets do so already).
- F6 twice starts the scene again and F8 opens the photo mode, unless you gave these keys to a control.
- On screens wider than 16:9 play was drawn too small (a quarter at 21:9, half at 32:9): the view opened up and down as well as to the sides. Everything has its size again. "Width of the view" on the Display page brings a wider view back; 133% is how 21:9 was.
- Distance lowers the sounds in the world, and sounds that fade out fall as on the console, quickly at first and then slowly, where they stayed loud for most of the way.
- Above 30 frames a second these keep the console's speed: thrown bottles, pots and other things (they flew too fast), the camera coming round Cooper near walls (at 60 it took twice as long), the blunderbuss (it fired up to 10% faster), and characters who leap or are knocked down (they rose a little too high).
- "Reaper's time" reaches every room he comes to, and "Damage taken" every kind of harm.
- Plainly wrong words in the disc's German, French, Spanish and Italian texts (and a few English ones) are mended as they are read, but for `frame_rate = original`; the settings menu uses the game's own words.
- The game's pause menu runs at 60 frames a second at most, whatever the frame rate in play: about 44% less work for the processor there than at 144.
- A game started for the first time, with no settings yet, takes the computer's language.
- The line that names the keys to begin with shows at the first start only, and while a controller is there that the game doesn't know.

### Added

- Display page: shade in corners, glow around lights, smoother HUD and text, and soft colours beside the storybook's pages in place of black.
- Controls page: the game's button pictures can show your own keys or your controller's buttons, a line under a message that names a button says which of yours it is, and the right stick can turn the camera. A button or key can fight the nearest ghoul for you.
- Playing with keyboard and mouse only, by one button on the Controls page: the mouse turns the camera and works the game's menus, its left button hits where you look, and the wheel can be set like a key.
- Comfort page, all off unless turned on: an arrow to what the scene waits for, Cooper fighting by himself, what a locked room asks, in words and with what is left of it (`room_rules`; the Extras page lists it always), a bar with the health of the ghouls in view (`ghoul_health`), and less damage after each defeat in the same part of the story (`defeat_help`).
- Holding Start plays the rooms' short cutscenes about eight times as fast (Comfort page, off by default). Nothing of them is left out.
- Extras, a page of the settings menu for the tools for playing: this scene again (F6 twice), a photo mode (F8), the game's last messages to read again, a clock with best times for each scene, the medal in reach in challenges, an arrow to the scene's bonus book, and a list of the books found.
- Other ghouls in the rooms (Extras page, off by default): in 19 rooms of the story imps, ninja imps, skeletons and zombies take each other's places, by a number you can share with a friend.
- Goals to reach (Extras page): 40 achievements, for the story, books, medals, skill, odd weapons and ghouls. They are kept on your device only, and what your save has already counts.
- A clock for a whole run through the story (Extras page), with how far ahead of or behind your best run you are after each scene, and the best run written for LiveSplit.
- Play the story as Amber (Extras page), as the game's last challenge does.
- Mods: folders in the data folder's `mods` stand in for the disc's files, chosen and ordered on the Game page; damaged files are left out and named. `docs/mods.md` is for those who make them, and `tools/mod_files.py` takes the game's bundles and texts apart and puts them together again.
- Width of the view (Display page): see more of the room in play, on screens wider than 4:3.
- Sharper textures (Display page): the game's own textures with crisper outlines and more of their detail.
- Display page: "Shortest delay" (`shortest_delay`, off unless turned on) lets the controls answer sooner where finished pictures pile up, with vsync and the frame rate unlimited or on a graphics card at its limit. The price is a stutter more often.
- Display page: "Graphics card" chooses which one draws, where the computer has more than one (`graphics_card`; the best one unless you choose).
- Controllers: the light can show Cooper's health, the triggers can rumble (Xbox One and later) or resist (DualSense), the D-pad can walk, worn sticks can be measured, and five more buttons can be assigned.
- For developers: `--virtual-time`, `--dump-scene`, `--log-sounds`, `--dump-heard`, and `--play SECONDS`, with which visited scenes play themselves.
- Display page: "Full screen at a multiple of 60 Hz" (`match_refresh`, off unless turned on) shows every picture for the same time at 30 and 60 frames a second, on a 144 Hz screen by switching it to 120 Hz.

### Fixed

#### Saves and settings

- A save the disk doesn't take is kept and tried again, and said on the screen; closing the game no longer loses one still waiting, nor what a medal had just unlocked, and a crash gives it a last try. Saves a console or an emulator signed, which the game calls damaged, are no longer put over your own.
- An older copy of a save that couldn't be put into the history at once is kept for the next time. A backup you renamed or copied is never deleted to make room, and one dated ahead of the clock no longer makes a new copy at every start, which pushed older backups out.
- The settings file: edited by hand with the menu open it is taken up, notes behind values are read everywhere, and a folder for the save backups on a network drive or pasted with quotes works. On Windows, a file held open by another program for a moment as the game starts no longer means a whole run with the defaults.
- "Save as profile" asks again after another page before it replaces one.
- Changing a setting or moving the window no longer stops the picture for a moment on a slow disk.
- Windows: signing out, shutting down or restarting with the game open ends it as its close button does, with the save it was writing and the settings kept, where it was cut off.
- Windows: settings and other files marked read-only (copied from an archive or another computer) are written over again, where every change to them was lost.
- A second damaged settings file is kept beside the first one's copy (`ghoulies.ini.damaged.1` and on), and so is the copy of a file with lines that couldn't be read (`.bak`, `.bak.1`): the newer one replaced the older.
- Windows: a crash waits two seconds at most for a save being written; it could be six.
- Mac: saves and settings are on the drive itself, not still in its memory, when a power cut comes.

#### Picture

- Wide screens: the pause menu, the room behind it, the HUD and long lines of text keep their shape and place, "21:9" fills a 3440x1440 screen, and in the scenes where buttons are pressed in time the bat is on the button to press again, not beside it.
- A dark spike across the picture for a single frame, now and then, when something such as a curtain passed right beside the camera.
- FSR 3: with upscaling, Cooper's upper half and ghouls' hearts vanished while an imp's end showed, and the lamps' halos were cut off while a button scene's panel showed; a cut to another view could leave the last one's outlines on the picture; rooms with a mirroring floor took their camera and movement from the reflection; and only the first third of the Basement (chapter 1) was taken in. The storybook's pictures keep the upscaling's sharpness.
- Changing the picture's shape or turning FSR 3 off no longer shows one wrong frame.
- Full screen: a monitor that sleeps or drops out no longer leaves the game on another screen, and with two monitors of the same model it goes back to its own. On Windows, a maximised window sent to another screen in full screen stays there as full screen ends. A window moved to a smaller screen keeps its title bar in reach.
- The storybook skipped while a message is up no longer turns over a black page, and with "Keep the health on the screen" the heart no longer flashes over a message as it opens.
- Names of sound devices, screens and folders in letters other than Latin ones are drawn in the settings menu.
- The limit the menu offers for G-Sync and FreeSync is right with frame generation on (it was twice too high), and the help says that such a limit shortens the delay.
- FSR 1 sharpens the outermost row of the picture like the rest.
- A pipeline cache damaged on the disk is made anew, where the graphics driver could crash over it at every start.

#### Sound

- Films in stereo are no longer lopsided, nor in mono with surround speakers, and looping sounds no longer tick.
- Clicks: a sound the game cuts off, or gives its place in the room while it plays, no longer ends or jumps in a step, nor does the sound where some of it is left out because the device fell behind (the first two stay with the frame rate set to "original").
- Night mode, a volume above 100% and mono on more than two speakers come in without a click, and closing the window in play fades the sound out.
- With `frame_rate = original`, nearly every effect was silent for the first half minute.
- Above 30 frames a second, Cooper's first two steps from standing no longer sound on top of each other.
- Sound that was kept further ahead after gaps comes back to its setting once it has played well for ten minutes; it stayed late until the game was closed.

#### Controls

- A controller that falls asleep unused no longer pauses the game, buttons can be set on a Steam Deck with a thumb on a stick, more controllers' buttons have their right names, and with controller 1 gone another's stick is enough to play on.
- A very quick mouse click or touchpad tap could be missed.
- At low frame rates, a button or key pressed and let go within one frame is no longer missed, the mouse wheel's steps in menus are counted right, also with "shortest press" on, and buttons set to repeat, "shortest press", the story's skip and the marks for sounds work as at 60. (Not with `frame_rate = original`; a controller read through Windows' XInput can still miss such a press.) The frame counter's lows cover 25 seconds at most.
- Buttons that stay on, repeat, change the sticks over or keep the push are their normal selves where the game asks for buttons: in scary scenes, messages and menus. One set to "Repeats" repeats from its press on, so that a quick tap is never lost, and no longer skips the whole story from a story page.
- The marks of sounds fade as fast at 240 frames a second as at 60.
- Pressing Start twice to skip a cutscene no longer opens the pause menu.
- The right stick let go gently with a gun in hand is a blow, not a shot, above 30 frames a second too.
- A key given to walking no longer does its function key's work too.
- Opening the settings menu with Back and Start together no longer presses either of them in the game first. Pressed alone, they reach the game about a seventh of a second later.
- The number pad's Enter works with Alt for full screen too.

#### The game itself

- The garbage yard (chapter 3c) could stay shut for good when all its chairs were broken early. The challenge of all the challenges starts afresh when it is chosen again after it was finished.
- A slower game speed (Comfort page) no longer slows the pause menu's book, the screens between scenes and the walk into a room.
- The Comfort page says what skipping with Start really covers: the book's story pages, not the short scenes in the rooms.
- With the Japan/Asia disc the menu says which settings do nothing there and hides the Comfort page's.
- Several explanations in the menu, `ghoulies.ini` and the README say what is so: 30 save backups are the newest 20 and the last of each day before.
- For newcomers: the start names the keys when there is no controller, where fighting is on a keyboard without a number pad, and says when it doesn't know the controller there is.
- After hours of play at high frame rates, pulsing lamps, glows, moving textures and rippling cloth keep their pace. At 240 fps they ran nearly twice as fast after about 19 hours and stood still after about 29.

#### When something goes wrong

- A game that ends before its first picture says why in a box, where it closed without a word when started by a double click; that box and the others before the game's window are in your language. Where the game has to stop later, a box says why, that it goes on from your last save, and which file has the whole report (`crash-report.txt`).
- After a crash or a freeze without the launcher, the next start says when it was, that the game goes on from the last save, and where the report is (`crash-report.txt` in the data folder). An end by a driver or a system library now leaves a report too and waits for a save under way; a library's failure as the game closes isn't told as a crash.
- A graphics card that stops in play (its driver reset or updated, a card pulled out) no longer ends the game: it stands still until the card, or another one, draws again, and goes on where it was. The third time in ten minutes it still ends, as before. Not on Apple's systems.
- A render resolution the graphics card has no memory for no longer ends every start: a lower one is drawn, the screen says so and the setting stays. SMAA, FSR 1 and frame generation go off alone when there is no memory for them, and what the card can't do is said on the screen. Where the best card can't be started, the next one draws. A start whose driver fails right after the first picture now counts as failed, so the default settings are offered.
- Fewer sudden ends for want of memory in play: the render resolution goes down instead, extra images, a screenshot or a film's read are left out, and FSR 3 goes off alone. Effects that were off for want of graphics memory come back once the resolution is lower or they are turned off and on.
- After a sleep, a drive or network share with the game's files is given half a minute to come back, and the frame counter no longer shows the night as its worst frame.
- A disc image that is cut short is told as that.
- Linux and macOS: crash reports and copies of the saves no longer carry your account's name, and closing the terminal's reader no longer ends the game. On Linux a speech server that doesn't answer no longer holds up closing.
- With too little graphics or computer memory the game goes on where it ended before: large textures, vertices and pictures take slower ways, and effects, the render resolution and textures come back by themselves once there is room, also beside a large texture pack.
- A computer so short of memory that it can't start another thread no longer ends the game: what the thread was for is done another way, or waited for.
- Two parts of the game failing at the same moment no longer cut each other's crash report short.
- The Display page says when the graphics card you chose isn't the one that draws, and why.
- SMAA uses a feature of the graphics card that the game hadn't asked for; most drivers allowed it anyway.
- A graphics driver that hangs ends the game after half a minute, with the reason, where the window stood still for ever.
- After a start that showed no picture, the next one leaves other programs' overlays and recorders out (Steam's, OBS's, RivaTuner's and others can keep the window black). `QILIN_VULKAN_LAYERS=off` does so at every start, `on` never; the log names those it finds.
- FSR 3 and frame generation stay off, with the reason, on a graphics card whose limits are too small for them.
- Android: a window that comes back a moment late after another app no longer ends the game.
- Windows: closing the console window, or Ctrl+C in it, ends the game as its own close button does; and a crash inside the C library is told instead of ending the game without a word.
- Windows: the game opens its files in folders deeper than 260 characters too, where Windows' long paths are switched on.

#### Launcher

- Moving the disc folder or image no longer builds the game or unpacks the image again. An image is refused for want of room only if its files don't fit either.
- Slow drives: checking, unpacking and writing to the drive show how far they are, Stop is answered soon in all of them, and a drive that is full, damaged or was taken out is said, with what to do. What a cut-off unpacking left goes before the free space is asked. A disc on a FAT drive is read only once in a build.
- Poor connections: a download whose connection breaks goes on where it stopped, for up to five minutes without anything arriving.
- A power cut just after unpacking, building or an update no longer leaves empty files that count as whole (Android too), and settings and the remembered disc are on the disk before they replace the old ones. An update that was cut off is mended with `--setup` and from RecompLauncher too.
- It no longer deletes a disc image or extracted disc kept in the download's `kit` folder, nor one kept in `work` with "Remove the game". On Windows it removes a link in a folder it deletes, not the files the link leads to. "Remove the game" says when the folder was a link and where the rest still is.
- It says at once when there is no Vulkan 1.3 driver, and explains a refusal by Smart App Control or an antivirus.
- It closes at once while a disc is being read, is no longer "already open" at every start on some network drives and RAM disks, nor after a start with sudo, and leaves no `.old` file when you renamed it. A crash of its own leaves a report (`launcher-crash.txt`), and `--setup` says how far it is.
- Windows: a disc folder or image whose path is longer than 260 characters is found, unpacked and played, where the launcher said it wasn't there. A pasted `file://server/share/...` is the network path it names.
- Linux: it builds the game when the program that started it ignores its children's ends, and copies the saves to the home folder where there is no Documents folder.
- The downloads' instructions match what the launcher and the Android app do.

#### Mac, iPad and iPhone

- "Play on iPad" speaks all five languages, has a Stop button, keeps the Mac awake while it works, says at once if a device's iOS is too old, keeps the iPad and team you chose, and names the next step where something fails: a full disk, an iPad unplugged, Xcode moved.
- The Mac's screen about Apple's compiler speaks all five languages, and "Not now" there no longer leaves the window waiting. On Macs the renderer asks for the features it uses.
- On iPadOS a call ringing in a banner pauses the game, crashes are recorded, and a freeze ended by swiping the app away is told at the next start.

#### Phones and tablets

- A pen counts as a finger, not as the mouse. The drawn controls, a kept push and the build's notifications follow what is really there.
- Settings are written as the app is left, on Android and iPadOS, which can end it then without a word.
- Android: the drawn controls come back when a keyboard goes, a stick isn't pushed as the thumb lands on it, an arrangement of the controls is kept when you leave the app, a control moved to where the editor's panel lies can be taken again, and Reset can be undone. A controller that connects while the phone rumbles rumbles too.
- Android: reading aloud keeps to the speed set in Android, tries again when the speech engine didn't start, and comes back after the engine was updated.
- Android: "Back up" keeps the goals, best times, settings profiles and your own keys too, and a backup that fails no longer costs the older one it was to replace.
- Android: a game waiting in the background is no longer lost by the app's "Play" shortcut or its "ready to play" note, a copy or build that failed while you were away says why when you come back, a double tap on "Build game" no longer stops the build, and full storage, a drive pulled out or a file that is only online are said in your language.
- Android: the game stays in landscape on a phone held upright, and leaving the app can't stop the game with "the window's surface was lost". A question on the screen is asked again after the device is turned or its theme changes, and "Stopping..." no longer waits for a cloud app that doesn't answer.
- Android: a disc folder in a cloud app is waited for until its list of files is whole, where some files could be left out of the copy.

#### Texture packs

- Large texture packs: pictures are read within a limit set by the computer's memory (four of 16384x16384 took 10 GB), those that don't fit on the graphics card leave the game's own texture in place where the driver tells how much there is, and the game says on the screen when a picture is left out. Phones and iPads that run short of memory get some back.
- When the graphics card runs short of memory, a pack's pictures give way first: those not seen for a while, then the largest a size smaller. Only then does an effect go off or the render resolution go down. They come back once there is room, and a picture too large to fit is drawn smaller rather than left out.
- A picture made to unpack to gigabytes is refused, links in a pack aren't followed, pictures on paths over 260 letters are read on Windows, very long folder names no longer hide the textures after them, and F3 says how many replacements were drawn. A picture made smaller by "Largest replacement" no longer keeps its full size's memory. A file with a damaged name in the folder no longer stops the game from starting (Windows).

### Changed: speed and heat

- The game's shaders and pipelines are made ahead of their first use, so rooms and effects seen for the first time stutter less.
- Scenes begin with a shorter stop, the game starts sooner, and the largest rooms take about half the processor time.
- A short stop every ten seconds is gone, and so are stops while sounds and films were read from the disc.
- Scenes start sooner on slow or busy disks: their files no longer wait behind sounds. Opening the pause menu, asking for the next scene, and the screens between scenes, no longer stop the game for the disk, nor does leaving a page of the book as it opens.
- Less work for the graphics card in fights: the floor under each character's shadow is drawn again only where the shadow can fall (not with anisotropic filtering, unless shadows are softened).
- With many characters' shadows in view, the picture is no longer stored and fetched again for each: less memory traffic, which counts most on phones and graphics built into the processor.
- Phones, tablets and Apple's chips: a frame moves about half as much picture data to and from memory at 4x (126 to 46 MB loaded, 276 to 149 MB stored in the scenes measured), with the same picture.
- Windows: the wait for a frame's time takes about half the processor's work at 60 frames a second, for less heat and a longer battery life.
- With frame generation, vsync and low latency on, one finished frame waits for the display instead of two where none was generated (many Linux and Android drivers).
- Each graphics card keeps its own compiled pipelines, and the log names single missed pictures at 60 frames a second (it began at 42 ms).
- Building the game takes less time: its files no longer read system headers they don't use.

### Known

- A scene's first frame can still take a little longer than the rest (about 22 ms on a fast PC, where a usual one has 16.7).

## [0.54.0] - 2026-12-23

New options that change how the game looks or plays are off, or neutral, until you turn them on.

### Fixed

- Characters' shadows no longer flicker, or change their flicker with movement, and have settings for softness, strength, resolution and distance.
- At 60 frames a second and above, many things ran at the wrong speed (broken pieces, camera shakes, spinning keys, sparks, shaking free of a hold). They keep the console's speed at any frame rate; `frame_rate = original` is as it was.
- FSR 3: a very busy scene could end the game with the graphics device lost.
- Saves: a save that can't be written (a full disk, a drive gone for a moment) is put back as it was, and said on the screen. An import that fails part way leaves nothing behind. "Copy the saves now" no longer deletes the copy chosen to go back to.
- Launcher: "Remove" never takes your own disc, also after the download's folder was moved. An unpacked disc that lost files, or was removed half way, isn't taken for a whole one. A cut-off update puts the old version back.
- Android: a disc folder you put on a card yourself isn't tidied away, a failed backup leaves the one before it, and a card that isn't ready yet doesn't lose the chosen image.
- Controllers: buttons pressed for another program in front no longer change settings, open the menu or leave Cooper walking.
- Conversions of numbers out of range follow the processor's rule in builds made with GCC 14.

### Added

- Settings menu: a new layout with common settings first, a dot at what you have changed, single settings put back to their default, Find by everyday words, explanations for the settings, and German, French, Spanish and Italian.
- Comfort page: the menu and messages read aloud, marks over the ghouls, arrows for where sounds come from, the camera's distance and height, the damage taken and given, easier button scenes, and quicker screens between scenes.
- The game plays straight from a disc image (.iso, .xiso), and no longer copies the disc's files into its data folder. Copies made by earlier versions are removed.
- Saves are copied at the start when they have changed (the newest 30 are kept), and can be put back from the menu or the launcher.
- Launcher: four more languages, read aloud with F2, saves taken in and put back, a look for newer versions if you want it, and plainer messages about antivirus programs, room and folders.
- Android: on-screen controls that can be moved and sized, playing from an image without copying it, memory cards and drives, and Android TV.
- Sound: a voices slider of its own, and all speakers used on four-speaker and 7.1 systems.
- Texture packs: BC7 DDS files, and replacements read ahead of the room that needs them.
- For developers: `--visit SCENE[/FRAMES],...` starts any scene in a hidden run on a hard disk of its own, `--press scene:...` times presses by its frames, and `QILIN_CHECK_UNIFORMS=1` checks what the renderer no longer compares.

### Changed

- Less work for the processor, less graphics memory (vertex memory is taken as it is needed), and shorter loading at the start.
- `ghoulies.ini` edited while the game runs is taken up when you come back to its window.

### Known

- The first time a room or an effect is seen there can still be a short stutter.
- One report, not yet explained, of an invisible picture when starting in full screen. If you see it, set `fullscreen = off` in `ghoulies.ini`, or start with `--windowed`.

## [0.53.2] - 2026-12-21

- Add support for the Europe/Australia and Japan/Asia retail releases alongside the USA release.
- Use the language menu and runtime layout shipped on the selected disc.
- Redact local profile paths in crash reports and GPU captures.

## [0.53.1] - 2026-12-18

- Tests: `qilin_menu_preview`'s ctest run draws and presents in a hidden window (`--hidden`), so running the tests never puts a window on the desktop or takes the focus
- Scripts: the packaging, check and shader scripts clear `CDPATH`, so with it set a relative `cd` no longer goes to a folder of that name elsewhere or prints the folder into a path (`$(cd ... && pwd)` held it twice); a new test, `qilin_shell_syntax_test`, parses every shell script with sh and bash (bash alone for bash scripts)
- FSR 3: a start of its upscaler that failed for lack of memory is taken up again next time without writing through an unmapped buffer (a crash) or leaking a sampler each try
- `qilin identify --allow-disc-image` on a folder holding the right disc image says to choose that image (the Windows launcher takes it), instead of sending the player off to extract it with another tool
- `qilin_run --mute` and `--headless` say "no sound device (muted)" at the start, not "to stereo", and name `--dump-audio`'s file as stereo (it is, whatever the speakers)
- Linux and macOS player READMEs name F3's frame times, as the Windows one does
- Host tests: XcSHAInit/Update/Final and XcHMAC against FIPS 180 and RFC 2202 vectors, fed in pieces from guest memory; RtlCompareMemoryUlong counts whole ULONGs
- Controllers: a stick direction or trigger given to a button (the D-pad on the stick, Start on a trigger) presses it from halfway and lets go a little below, instead of at one line, so one resting near halfway no longer presses it over and over
- Settings menu: keys on the Controls page are shown as your keyboard's layout names them (AZERTY's Z for the key saved by its US place, W); a full-screen switch the system refuses isn't saved as full screen for the next start; two sound devices with the same name are listed apart ("Name", "Name (2)") and either can be chosen
- A settings file with a line that can't be read (a hand edit such as `vsync = of`) is kept as `ghoulies.ini.bak` before the menu writes it again
- Temporary files a crash or power cut left in the data folder mid-write are removed at the next start
- Graphics: LoadVertexShader at an address other than 0 loads the program at that slot (it took the address as a word); the CPU's frame-buffer copies are checked against guest memory; a pixel shader with an output mapping or alpha test the GPU can't do is named as such instead of an exception
- Kernel: NtOpenSymbolicLinkObject finds a drive letter named under ObDosDevicesDirectory() ("D:"); asking for 0 bytes of contiguous memory no longer prints an out-of-memory line
- `qilin`: a generated file cut short by a full disk is an error, not a later compiler failure; `--help` lists the exit codes; tools/difftest shows qilin's error when the lift fails
- "Play Ghoulies.bat" from a clone remembers the disc folder as soon as it checks out (a failed build asked for it again) and stops when a game function didn't recompile, instead of building a game that stops when it's reached
- `qilin_menu_preview --data-dir` takes a folder named outside the Windows code page
- macOS: the app asks for macOS 14.5 or later, which its compiler needs (it opened on 13.3 and failed at the build); the README says so
- macOS, Linux and Android: the game's threads get a 16 MB stack, as on Windows (they had the system's default: 512 KB on macOS, about 1 MB on Android); Linux and macOS: a crash from a stack overflow is now said in run-errors.log (the crash handler runs on a stack of its own)
- A stop the port reports (a part of the game it doesn't do yet) first finishes writing the files the game wrote and the save history's copies, so a save the game had just begun rewriting isn't lost with its backup
- A save that can't be written because the disk is full is reported to the game as a full disk, not as "access denied"
- XcSHAUpdate and XcHMAC (the save signatures) hash the game's memory where it is, and a length past the end of the address space stops with a message naming it instead of an out-of-memory exception
- Kernel: NtYieldExecution gives way to a ready thread of lower priority too, as the console's does; an alertable wait on an object that is already signalled returns it, leaving a queued APC for the next alertable wait; a thread suspended while waiting takes nothing it waits on until it's resumed
- Kernel: NtQueryDirectoryFile refuses a buffer too small for an entry before resetting its event, and on a short buffer gives the name's length as written; RtlTimeToTimeFields reads a time before 1601 (an unset FILETIME) as 1601-01-01 instead of stopping the game; NtQuerySymbolicLinkObject's buffer too small is STATUS_BUFFER_TOO_SMALL, an error, as the kernel's
- Sound: play-cursor notifications follow Stop, Play and SetCurrentPosition made between mix blocks (a Stop signalled every position past the cursor, a jump every position between, and the first block after a Play none); the 60 ms cushion ahead of the sound device is put back when the game's sound starts and after the settings menu closes; SetNotificationPositions on a playing buffer gets DSERR_INVALIDCALL instead of stopping the game; GetVoiceProperties reads a pitch past the mixer's range at its end, not wrapped
- `qilin_run` refuses options that would be ignored or replaced without a word: `--press ""`, an option given twice, two scripts for one controller port, `--frames 0` and `--dump-every` without `--dump-frames`
- `aspect` in ghoulies.ini outside 4:3 to 4:1 is named in the log and left at its default, as the file's comment says
- `qilin identify` finds the disc's folders where a file of the same name in other capitals is beside them (a case-sensitive folder: `Bundles` the file, `bundles` the folder)
- `qilin anchors`: a pattern whose address is past its last byte keeps its `|`
- SetTextureState_BumpEnv with a state number that isn't a bump-environment one stops with its name instead of writing another state's slot
- docs: recompiler-core.md and the roadmap give `qilin cfg`'s 8,830 functions (111 data-as-code functions dropped)
- Launcher settings: the full-screen choice says `on`/`off`, as the game writes `fullscreen` in ghoulies.ini (it said `true`/`false`, so once the game had saved its settings neither of the launcher's choices showed as the one set)
- Settings: lines from a newer version, or sections this version doesn't know, are kept when the settings are saved; a key given to two controls by hand is named in the log and on the Controls page; a settings file that exists but can't be read (a cloud copy not downloaded, no permission) is no longer replaced with the defaults when the menu closes or F3/F11 is pressed
- Rumble: a long rumble no longer stops after about 65 seconds, and the game's rumble resumes after the window gets the focus back or the settings menu closes
- Settings menu: a controller Windows reads through XInput, which SDL doesn't list, opens the menu with Back and Start, works it, is listed on the Controls page and can have its buttons set; the button that closes the menu (Start, A on Close, Enter) no longer also pauses the game or picks an item in its menus; a key with no name says so while binding
- Sound: a stream held to start in step with others keeps its fade-in
- `qilin identify`: a folder holding several disc images reports the right disc (or this game's other release) whichever order the folder lists them in, and says how many other images there are; several extracted discs one folder down are all named
- The game and `qilin`, given a folder that holds only a disc image, name the image and say to extract it first
- `qilin lift` removes stale `lifted_NNNN.cpp` chunks past 999 too, and stops with an error if one can't be removed; `qilin cfg`'s coverage percentages no longer exceed 100%, and its switch-table analysis knows the registers `cbw`, `cwd`, `xlat`, `cmpxchg`, `rdtsc`, `cpuid`, `leave`, `push` and `pop` write
- The disc warm-up at start reads only the game's own folders, not the bonus trailers' (`Videos`, `cdxmedia`, `Other PNGs`: about 390 MB on the USA disc) or other files kept in the disc folder
- A save-history copy left half-finished by a stop is completed the next time that save changes, instead of staying in a hidden staging folder
- Kernel events, mutants and semaphores the game creates are freed when their last handle closes, as timers already were, and their handle is made under the same lock that made them (a close on another thread could free it first)
- A window larger than the display allows (or on some HiDPI and Wayland setups) no longer rebuilds the swapchain every frame, which cost a GPU wait each frame
- A texture-pack image larger than the GPU allows is drawn shrunk to fit instead of ending the game, and a render scale too large for the GPU (8x on many phones) is lowered to the largest that fits
- Screenshots of a window in an RGBA-order format no longer swap red and blue; a PNG whose write fails leaves no truncated file (nor spoils one already there); frame-capture archives keep their date when extracted (they showed 1970)
- From the source on Windows (`Play Ghoulies.bat`, `Update Ghoulies.bat`): Visual Studio 2026 works, and a Visual Studio without the C++ tools or older than 17.10 is named with what to add; the disc is checked with `qilin identify` before the long build (another game, release or a changed `default.xbe` is named and the folder asked for again; a disc image is told to be extracted); a remembered disc folder that has moved is asked for again instead of stopping; a game already running is said, and an update while it runs stops with "close it" instead of a link error; a disc folder with accented letters is remembered correctly by Windows PowerShell; `Update` explains a folder that isn't a git clone and builds with the freshly pulled script; both work from a network-share folder
- README: the save folder is `partition1/UDATA/4d530053/` in the data folder (it said `hdd/partition1/...`); the function counts are today's; `docs/platforms.md` gives the launcher's version (21), the USA disc's certificate version (1) and the lift's 42 files
- Tools: the shader `.inc` generators no longer truncate the committed file and hide the compiler's error when a shader fails; `kernel_exports.py` and `xdk_ret_bytes.py` write LF on Windows; the packaging scripts give their usage when arguments are missing; the analysis and x87 check scripts print usage instead of tracebacks and clean up their temporary folders
- Texture packs: a PNG that can't be used says why in the log (too short, not a PNG, the picture's size, damaged), and the game's own texture is drawn
- Direct3D: a frame or depth buffer whose row isn't a whole number of 64 bytes is padded as on the console, so a CPU write to the frame stays inside it; a back buffer of 0 or more than 4096 pixels a side is refused by name
- Direct3D: CopyRects, pixel-shader constants, vertex-program loads, BeginStateBig and vertex counts no longer wrap on out-of-range values and write outside their buffers (or crash out of memory); the run stops naming the call instead
- A data folder that can't be used (a file in its place or on its path, no permission) is named at start with the reason; with `--data-dir` the game stops instead of running without saves. A `--game-dir` with no `default.xbe` at its top is warned about (it showed only the game's disc-error screen), and a hard-disk partition folder that can't be made is named in the log once
- Waits and sleeps that should run queued I/O completion routines always do now, whatever the caller left above the wait-mode byte
- Kernel: asking for a file's attributes under a missing folder answers "path not found", as `NtCreateFile` does and as the game asks at start; an I/O request given a semaphore or timer as its event is refused instead of changing it
- Crash and stop reports name the exception or signal (division by zero, illegal instruction, SIGSEGV/SIGBUS...) and the guest thread that was running
- `qilin identify`'s answer, and `qilin info`/`cfg --json`, are always valid JSON, even for a file or folder name (Linux) or an XBE's section, library or debug path that isn't UTF-8; `info`'s `title_id_str` gives the number when the title ID's top bytes aren't letters (it printed a NUL)
- A disc image whose `default.xbe` is damaged is said to be damaged, with a new copy of the disc to make, instead of being told to extract the disc again
- `qilin` refuses to write an output (`--json`, `image`, `insns -o`) over the game's own `default.xbe` or disc image
- Clearer `qilin` command-line errors: a missing game, an unknown command, an option before the game, `lift --out` naming a file (said before the analysis, not as an internal error after it), `lift --only` where no function starts (it lifted nothing and succeeded), `identify --build` without a title, and an output pipe closed early
- `qilin extract --only` takes a path starting with `/`, as `qilin disc` lists it
- Settings file: one saved as UTF-16 (Notepad's "Unicode") or with old Mac line endings now reads correctly (every setting fell back to its default, with a warning a line); `;` comment lines are allowed; each warning says what the setting takes (`0-100 expected`, `"vsink" isn't a setting in [display]`)
- A `ghoulies.ini` that is a link to a copy elsewhere (a synced folder) is saved through the link instead of being replaced by a file
- Settings menu: F11 and Alt+Enter switch full screen while the menu is open; a key can be removed with the keyboard or a controller (choose it), not only by right-clicking; pressing a reserved key while binding says why nothing happened; binding a controller button with no controller connected says so instead of waiting; an unplugged sound device is marked "not connected"; an anisotropy level above the GPU's maximum is labelled
- The log names an unknown key name, and a fifth controller, once instead of on every settings change or reconnect
- Sound: a voice routed at above full volume no longer reports itself silent to the game, and releasing a submix buffer that a finished, released stream still pointed at no longer stops the game

## [0.53.0] - 2026-12-17

- `qilin identify` names the release with `build.hpp`'s `select_build`: the USA build by its `default.xbe`'s SHA-256 (it went by the title ID and timestamp, leaving a changed `default.xbe` to `qilin_run`); a Europe and Japan disc as an unchecked release, with its SHA-256, timestamp, title ID and regions, and that it can't be built yet (exit 3); the USA certificate on another SHA-256 as changed or damaged. Its JSON adds `"build"` and `"checked"`. `qilin_run` runs the `default.xbe` the game was lifted from (the lift records its SHA-256 in `gen/build.cpp`, `kBuildSha256`), not only the USA one.
- Licences: XbSymbolDatabase is compiled into the download's `qilin` now. Its library is MIT, but its signature database files are marked ODbL-1.0, whose text upstream doesn't ship: `third_party/xbsymboldatabase/ODbL-1.0.txt` is added, and every download carries `LICENSES/XbSymbolDatabase` with `LICENSE.txt`, `ODbL-1.0.txt` and a README saying what is included (it said "None of its code is included"). The Windows, Linux and macOS checks and the Android packager look for them.
- README, "Your disc": the releases (USA supported, Europe and Japan unchecked), what identify says about each, what to report, and the shared save folder (same title ID; whether another release takes USA saves depends on its signature key).
- Groundwork for the European and Japanese releases: `build.hpp` describes each release (the USA build pinned by its SHA-256, Europe and Japan unchecked, known by their certificate), picked by hash, then title ID, region and timestamp. `qilin lift` runs XbSymbolDatabase's scan itself (now vendored in `third_party/xbsymboldatabase`) instead of reading the committed `xdk_symbols.inc`, finds every code address `game.hpp` records by its XDK symbol or a byte pattern (`recomp/src/anchors.inc`, made by the new `qilin anchors`), derives `.text`'s regions and the libraries' ranges from them, and writes what it found into `gen/build.cpp`, from which the runtime takes its XDK symbols, D3D's globals (the device pointer, render-state, texture-stage and stream tables) and the addresses it hooks. On the USA build every finding is checked against the recorded value (the lift output is byte-identical); an unchecked build stops with what wasn't found and what the runtime still knows only by the USA addresses. `qilin xdk-symbols <game>` prints the scan.
- The window opens at three quarters of the screen's usable area each way (it opened at 90%: about 2985x1289 on a 3440x1440 screen, nearly all of it).
- The Windows download takes the Xbox disc image (.iso or .xiso) as well as the extracted folder: the launcher has the download's `qilin extract` unpack it once, into its data folder (`qilin identify --allow-disc-image`, as The Simpsons: Road Rage's)
- `qilin identify` names what a wrong choice is: an Xbox disc image, chosen or lying in the folder chosen, is read for its default.xbe (another game or release named, the right one told to be extracted), and another game's message says whether it is an extracted disc or an image, with its version; another release's gives its ID. The README's new "Your disc" section says which disc works, what to choose and what the check says; the players' READMEs give the memory needed (2 GB)
- A settings file that can't be written (a full disk, the file held by a sync client or a virus scanner) is said on screen when the menu closes, not only on a console the launcher doesn't show, so the player knows the changes last only until the game closes
- Settings menu: "Quit the game" asks first ("Keep playing" is focused; Esc or the controller's cancel button keeps playing). It sits beside Close, where a controller press or a slip of the mouse lands, and used to quit at once, losing what the game hadn't saved
- A texture drawn from a picture the game rendered earlier (a render or depth target) can no longer be drawn from freed GPU memory: the renderer kept its texture bindings for a target after the target was given back and destroyed, and a new one that happened to get the same handle used them (wrong textures, or a crash with VK_ERROR_DEVICE_LOST)
- The settings menu and the frame-time overlay are no longer rewritten while the GPU still draws them: their buffers were a ring as long as the window's images (two with vsync on), not the three frames the renderer keeps in flight, which with vsync turned off and the GPU behind could garble the menu or crash
- A Vulkan failure that stops the game names the error (`VK_ERROR_DEVICE_LOST`, `VK_ERROR_OUT_OF_DEVICE_MEMORY`, ...) and says what to try (update the driver, lower the render resolution), not only a bare number such as -4
- With FSR 3 upscaling (Quality, Balanced, Performance), depth-offset decals such as projected shadows sit on their surfaces as at native resolution: the offset no longer grows by the upscale factor (up to twice in Performance mode)
- The log lists every Vulkan device (its index for `--gpu`, kind and Vulkan version) and which one draws; when none can, a driver older than Vulkan 1.3 is named with a hint to update it, and a wrong `--gpu` number lists the ones there are
- Read `ghoulies.ini` whatever the case of its sections, names and words (`VSync = On`, `[Display]`), as a hand edit may write them; they were ignored with a warning before
- `run-errors.log` no longer fills with disc reads that ran at an ordinary disk's speed: a read is logged as slow only past 3 ms plus its bytes' time at 50 MB/s
- `--game-dir` naming something that isn't a folder is refused at start with a clear message, rather than the game showing its disc-error screen
- Alt+Enter switches full screen without also pressing Start (Return's default control)
- Closing the window while the settings menu is open keeps that visit's changes
- Starting once with `--fullscreen` no longer makes full screen the saved setting for every later start
- Choosing a controller input on the Controls page waits until the controller is let go, so a stick still pushed isn't taken as the choice
- With no sound device the log says so once instead of every second
- If the game's window can't be opened (no Vulkan 1.3 driver, a broken display) it says so and stops, instead of running on unseen with no way to close it
- A disc or data folder given as a relative path (or default.xbe started from its own folder) works: the game's open of the disc's root no longer fails
- A second copy of the game on the same data folder says the game is already running and stops, instead of the two writing over each other's saves and settings
- Binding a key on the Controls page takes it off a control it was written on by hand in another case ("space" and "Space")
- Controller rumble through SDL (every pad on Linux and macOS, non-XInput pads on Windows) lasts as long as the game asks, instead of stopping after 250 ms
- The launcher: a build that fails because the drive filled up says so, naming the drive and its free space (it said only "failed (exit code 1)", with "No space left on device" in build.log), and its text wraps only between words (a file type such as `.wbfs` was split as "(." and "wbfs").
- Windows: the data folder's `.lock` file is no longer left behind after the game closes. It is deleted when it is let go, by the game or by Windows however the game ends, as in Billy Hatcher; a player took the one left there for a sign the game hadn't closed properly.
- Android: every release now has an APK (`-android.apk`) that builds the game on the phone from your own disc, with no PC needed. It's signed with the same key every release, so updates install over it; the earlier preview APK must be uninstalled first. The game is now linked without OpenGL ES (it draws with Vulkan), which the phone's build was missing and couldn't finish without. CI builds the APK and runs its on-device toolchain (the recompiler, zig's compiler and the link with the runtime) in an Android emulator before each release.

## [0.52.6] - 2026-12-16

- Choose which controller button, trigger or stick direction presses each control in the settings menu's Controls page (saved in `[controller]` in `ghoulies.ini`; Back to the defaults resets keys and buttons)
- The build's version and platform are now the first line of every log and crash report
- Take controller and keyboard input in the settings menu every time it is opened, not only the first time
- Stop F3 from being bound to a game control, since it always toggles the frame-time overlay
- Fix the build script not saving the chosen disc folder, and `-Run` / `-Play` not starting the game, when the project path contains [ or ]
- Say what to do when the game path is wrong, the disc is not the supported release, or a disc file is missing
- Start Play sooner: the launcher remembers fingerprints of the game's files instead of reading them all again on every start
- Keep Windows builds going when an antivirus or the search indexer briefly holds a file, and start correctly from frontends that pass `\\?\` paths or extra arguments of their own
- Clear away folders left by an interrupted update at the next start, and replace the unpacked copy of a changed disc image instead of keeping both

## [0.52.5] - 2026-12-15

- Include the runtime and player-kit fixes integrated on main since the last release candidate.

## [0.52.3] - 2026-12-14

- Fix Windows launchers reporting a complete player kit as incomplete
- Handle long Windows launcher input and tool paths
- Fix Windows launcher reopening player kit files
- Keep the active Android game intact until its replacement is ready
- Recover Android on-device builds and serialize game imports
- Keep settings navigation in focus and consume picture preview presses
- Route Escape to active settings widgets and reset menu state between visits
- Track settings shortcuts in event order and honor binding deadlines
- Keep settings menus usable after resizing, reopening and controller changes
- Allocate enough sampled-image descriptors for the Vulkan settings menu
- Cancel queued texture dumps when their destination changes
- Preserve PNGs through failed replacement and report blocked texture dumps
- Bound texture dump memory while PNG writes are pending
- Keep texture-pack workers running after load or mip allocation failures
- Avoid a duplicate surface when loading RGBA textures
- Protect existing texture dumps and validate replacement PNGs
- Read saved disc paths consistently across launcher modes
- Validate RecompLauncher options and route disc inputs
- Preserve current launcher files during legacy cleanup
- Verify object cache files and compiler inputs
- Validate and preserve shared disc extraction caches
- Validate installed games against the actual input bytes
- Preserve installed games when launcher publication fails
- Handle long save names, invalid paths and temporary Windows locks
- Harden controller input and reduce frame timing overhead

## [0.52.2] - 2026-12-14

### Fixed

- Fixed Windows launchers reporting a complete player kit as incomplete when opening the icon object or another file with an extended-length path.

## [0.52.1] - 2026-12-13

### Added

- **AMD FSR 3** (FidelityFX Super Resolution 3.1.6, from AMD's FidelityFX SDK v2.4.0, MIT): temporal anti-aliasing and upscaling of the 3D scene, the HUD drawn whole after it (`antialiasing = fsr3`, `fsr3_mode = native | quality | balanced | performance`, and the settings menu's Anti-aliasing list; off by default), and frame generation (`fsr3_frame_generation = on`, in a window: a frame made between each two). The scene is drawn with AMD's sub-pixel jitter, and smaller in the upscaling modes (1.5, 1.7 or 2 times). Motion vectors come from the game's own vertex constants: its 3D programs place each object by rows that hold the camera's view too, so each 3D draw whose position constants differ from last frame's at the same draw is drawn again into the motion image with its program run on both frames' (the imps' walking and the camera's turns alike), over a reprojection of the depth buffer by the shared projection, which also gives the lens (`host/scene_motion.hpp`, `nv2a::motion_vertex_program`, `gfx/fsr3/`). In the Grand Hallway at 3× (1920×1440) on a GeForce GTX 1080 Ti, under `--virtual-time` with vsync off: the GPU's time per frame is 0.95 ms without it, 3.2 ms with FSR 3 at quality and 2.9 at performance, and about 7.5 ms with frame generation; the game thread's work rises from about 5.8 to 7.8 ms a frame (keeping and comparing each draw's constants), so 2,900 frames take 18.8 s against 14.1 s headless, and in a window a frame takes 7.5 to 8.2 ms against 5.6 to 6.1. The shaders are AMD's HLSL compiled once with DXC by `tools/fsr3_sdk.py` (pinned files and SHA-256s; the `.inc` files are committed). See `docs/graphics.md`, "FSR 3".
- **Skip the story**: on a storybook page, press A three times within a second and a prompt shows (the A button with its bat, bottom right); press A once more while it shows and the rest of the story is skipped, through the game's own end of each story script, to the loading screen and play (`recomp/runtime/host/story_skip.cpp`). The presses are timed by the runtime's clock, so under `--virtual-time` a scripted skip lands the same way every run: a `--press` script that skips from the first page reaches the Grand Hallway at frame 2,770, where one that presses A every four seconds through the story reaches it at 7,800, and two such runs give the same frames and sound, byte for byte. Not while the settings menu is open.
- Crash reports, from ApbArcade--QilinRecomp (Toy Commander's and Metropolis Street Racer's) and Ridge Racer 7: a crash in native code (not a fault in guest memory, which already stops the run naming the guest address) leaves a line on stderr, the launcher's `run.log`, before the system ends the program as it would have. On Windows it gives the exception's code, the module and the offset in it (`qilin_run.exe+0x…`, which the build's PDB turns into a function), the address an access violation read or wrote, and the thread; elsewhere the signal and the address. An exception nobody caught prints its message (a `std::terminate` handler). Every guest thread keeps 64 KB of its stack for that line, so a stack overflow is reported too: before, it ended the program with nothing said (`recomp/runtime/host/crash.cpp`).

### Changed

- Less copying per draw (#2): a draw's vertex constants are copied from the device's registers only where the game wrote them since the draw before (and c0-c9, c-38 and c-37, which a draw changes for itself), not all 192 (3 KB) at every draw. In the Grand Hallway with the imps out (about 2,900 draws a frame), under `--virtual-time` with the story skipped, the game thread's work fell from 6.14 to 6.03 ms a frame (the means of four runs each, less one run of the build before that other work on the machine slowed); the frames and the sound are the same, byte for byte. The self test uncapped: 727 fps, the 1% low 169 fps, the worst frame 69 ms (686, 147 and 72 for the build before, in a run with other work on the machine).
- `QILIN_DRAW_STATS=1` also prints the game thread's CPU time per frame (its work, not its waits) every 300 frames.

### Fixed

- A run in a window that ends itself (`--frames`, a test run's `quit`) no longer hangs, not responding, with vsync on: it was torn down from the game's thread, and destroying the swapchain and the window waited on the host's first thread, which owns the window and was parked for the guest's processor. It now ends there (`d3d.cpp`, `stop_run`).
- A lost Vulkan device now ends the run at once, instead of hanging in exit's destructors, which waited on the render thread and the GPU.

## [0.52.0] - 2026-12-10

### Added

- The tool checks its input as The Simpsons: Road Rage's does: the game's build is recognised by its SHA-256 (`recomp/src/build.hpp`), and with another build `qilin` stops (exit 4) unless `--any-build` is given, which then lifts all of `.text` with no game knowledge. `qilin info` prints the file's size, SHA-256 and whether it is the supported build. `qilin disc`, `qilin extract` and `qilin info` read the game's disc image (an XISO) directly; an XBE's headers are checked before anything is read from them (sizes, sections inside the image and not overlapping, the certificate), and an input over 64 MB is refused. `qilin --help`; a command given an option it doesn't take is refused.
- Lifted: `bswap`, 8-bit `mul`/`imul`, `xlat`, `bt`/`bts`/`btr`/`btc`, `jcxz`, `sfence`, `fstp` to an 80-bit operand, `fprem`, and 18 MMX instructions (`pcmpeq*`, `pcmpgt*`, `pavg*`, `pminub`/`pmaxub`, `pminsw`/`pmaxsw`, saturating adds and subtracts, `pmulhuw`: scalar, SSE2 and NEON forms); jumps through a register to a recovered switch.
- `qilin lift` writes `conventions.json` (the code sections, library ranges and the C runtime's conventions, from `game.hpp`), `secondary.txt` and `tail_only.txt`; the difftest derives its settings from them and the code (`tools/difftest/settings.py`) instead of keeping its own copy. `qilin lift` stops if a start-up root or lifted library function isn't a function's entry.
- Tests: the tool's commands on a synthetic XBE (`qilin_tool_*`), malformed XBEs and disc images, the new instructions, SHA-256.
- `qilin_run --virtual-time` (from Barbie Horse Adventures: Wild Horse Rescue): the runtime's one clock (`host/clock.*`) moves only as the guest does, so two runs with the same presses give the same frames, pixel for pixel: a regression check for renderer and runtime changes. The scheduler's idle processor moves the time on (no clock thread), lifted code's preemption points and `rdtsc` cost a little; the frame rate is the console's and the frame pacing's precise waits are plain waits; no sound device. `--dump-every N`, `--press-port N SCRIPT` and `ms:` press scripts (four ports, timed in milliseconds), `--any-build`; the game may be given as its folder; a disc image, another build (exit 4), an unknown option or a missing value are refused with the reason.
- Kernel (from the sister projects): user-mode APCs and I/O completion (`NtQueueApcThread`, alertable waits, events and APC routines on file I/O, `NtUserIoApcDispatcher`), named events and mutants, semaphores, `NtClearEvent`, `KeWaitForMultipleObjects`, `KeQueryInterruptTime`, `KeQueryPerformanceCounter`/`Frequency`, `MmGetPhysicalAddress`, `MmAllocateSystemMemory`/`MmFreeSystemMemory`, `MmQueryAllocationSize`, `MmCreateKernelStack`/`MmDeleteKernelStack`, `MmSetAddressProtect`, `RtlTimeToTimeFields`/`RtlTimeFieldsToTime`, `RtlAnsiStringToUnicodeString`, the `Av*SavedDataAddress` and TV-encoder calls, the settings' user section (XC_MAX_OS). Files: IndexNumber, access, mode and alignment information, the volume's information, exact timestamps and setting them (FileBasicInformation), names the host would misread (device names, runs of dots) refused. Unknown before: each stopped the runtime.
- The argument bytes each XDK function pops in this build (`tools/gen/xdk_ret_bytes.py`, `host/xdk_ret_bytes.inc`), for checking the replacements registered by name.
- Tests: virtual time, the scheduler's dispatcher objects, semaphores and APCs, the new file information, times and their fields, `qilin_file_io_tests`.

### Changed

- The game's configuration (the regions lifted, the libraries, the start-up roots, the replaced and native functions, the C runtime's conventions) moved out of `main.cpp`, `cfg.hpp` and `regions.hpp` into `recomp/src/game.hpp` and `build.hpp`, as in The Simpsons: Road Rage. The same lift, byte for byte.
- `fsincos` computes the sine and cosine in one reduction (`rt::fsincos`), each the same as `fsin`'s and `fcos`'s (`qilin_x87_consistency`: 0 differences in 400,000); six sites in the game change.
- Function discovery from The Simpsons: Road Rage's (`cfg.cpp`, `decoder.cpp`): pointer tables into the C runtime find `_purecall` (0x1660AB, in XGraphics' vtables), now lifted: 7714 functions, all lifted (7713 before). Nothing else lifted changes.
- The difftest from The Simpsons: Road Rage's: its settings derived (above), `fnstsw` compared with only the stored result's exception bits cleared, `fprem` and the transcendentals corrected to the exact answer, x87 values outside double's range skipped for the function under test too, secondary entries that return through a caller's frame counted apart, a worker's exception raised in the driver, `--build-jobs`. `verify_decoder.py` reports an F2/F3 prefix on a packed-single SSE instruction as benign and finds libLLVM's DLLs on Windows.
- A `repne scasb` whose flags go unused is lifted without an unused variable, which Clang's `-Werror` (the difftest's build) refused.
- A draw's state is translated again only when something it is made from has changed: the vertex program chosen, the register combiners and their uniforms, blending, depth, stencil, culling and the scissor are the draw before's when the texture-stage and render-state tables, the device's shader and viewport words, the vertex program's flags, the stages' texture formats, the primitive, the vertex inputs and program memory are all as they were (`translate_state`, `StateInputs` in `host/d3d.cpp`). In the self test 79% of draws are translated so. The textures are still bound at every draw, and the vertex uniforms made (the game sets an object's matrices between most draws). `QILIN_CHECK_STATE_CACHE=1` translates every such draw afresh too and reports any difference: none in 55 million draws of the self test. `QILIN_DRAW_STATS=1` prints the share. The game thread's busy time per frame in the self test, uncapped: 1.30 ms before, 1.13 ms after.
- Three submissions in flight to the GPU by default, not two (`QILIN_GPU_SLOTS=2` for two). With two, the render thread waited for the GPU's last frame, and the GPU then idled until the next submit, its clocks falling and rising: uncapped frame rates swung constantly. In the self test, uncapped, a frame's time differed from the one before by 0.12 ms on average instead of 0.38; 645 fps instead of 597, the 1% low 139 instead of 125. A capped frame rate never fills the third, so adds no latency.
- The draw path's hot spots, from a line-level profile of the runtime:
  - The vertex runs kept in the vertex arena are looked up through a flat index (open addressing, `Device::RunIndex`), not the map alone, whose look-up was a cache miss or two a draw and an eighth of the runtime's time: the look-up and comparison of runs cost a quarter less.
  - A vertex program load is compared with and copied into the GPU's program memory whole, as are vertex constants into their registers and D3D's shadow of them, not word by word: these loads cost 45% less.
  - The lowest and highest index of an indexed draw are found eight at a time (SSE2, NEON).
  - The render thread's batch takes a draw's pixel uniforms once for a run of draws with the same, and the vertex uniforms each program reads are kept for the last 32 programs, not the last one.
- The settings menu stops the game's clocks: the time it is open is taken off the time-stamp counter, `QueryPerformanceCounter` and `KeTickCount` too (`game_clock_pause`), not only the vblanks and the sound, so the game sees no jump when it closes. `KeTickCount` never moves back.
- The runtime core from the sister projects, merged with this one's (`host/sched.cpp`, `kernel.cpp`, `kernel_io.cpp`): a wait's objects in a fixed array (no allocation per wait); the file layer's structure (`host/file_io.hpp`: positional and append-only writes, Win32 access masks) with this project's background closes, renamed save history, partition folders made once and sizes from the open handle; tiny reads of the disc's files served from a 32 KB read-ahead window; the time-stamp counter in `host/tsc.cpp`.
- `MmFreeContiguousMemory` takes an address in either kernel window onto RAM: Direct3D frees a resource's data as `Data | 0x80000000`, which found no allocation, so every such free leaked contiguous memory. A free of something that isn't an allocation's base is logged once (a checked build stops).
- Every way a run ends goes through one orderly shutdown (`shutdown_player`): the controllers' motors, the mixer and a `--dump-audio` file, the device, then the files the game wrote closed.
- Graphics (from the sister projects): with fog off a pixel shader's FOG.a is 1, as on the NV2A; a texture stage without a texture passes the current colour through instead of stopping, and RESULTARG 0 is accepted; no depth or stencil clear without a depth surface, and clears of some colour channels only work; CopyRects flushes CPU-written frames before reading a frame buffer and copies linear surfaces row by row; linear depth surfaces are tracked at their pitch; palettes are bounds-checked and hashed again only when they change; Swap's flags follow the XDK (0 is COPY|FINISH; without FINISH only the count). Each D3D replacement's argument bytes are checked against the game's code at start-up. The renderer: texture uploads no longer reopen the render pass, `pack_depth` keeps its views, vertex-constant runs are made once, a queue family with compute is preferred; two regression tests.
- DirectSound (from the sister projects): XMEDIAPACKET is read as the XDK's six words, its completion event and context one union (a logged run: the game's streams have neither, and the word that was read as the context was the caller's stack); sample memory reused by page size, the cache released when memory runs short, running out returns DSERR_OUTOFMEMORY, and `SetBufferData(NULL)` allocates; the mix follows the virtual clock (no mixer thread under `--virtual-time`); a deferred I3DL2 listener applied at the commit; synchronised playback for buffers and streams; AddRef, `DirectSoundCreateStream`, `GetCaps`, `GetSpeakerConfig`, notification positions; `FlushEx(0)` flushes whatever the stream's state, as this build does. Each replacement's argument bytes are checked against the build at start-up.
- Controllers: each open gets its own handle and each port's connection an identity: unplugging, replugging or swapping pads mid-game no longer stops the runtime, and a stale handle reads as not connected.
- iPad: a stop on a game thread or in the fault handler is kept and shown at the next start; parking for the background is driven from the system's callback on the main thread, which waits up to a second for the drawing to park; the Metal view is made with the window; the menu keeps to the safe area; the iOS kit refuses a shared SDL3.
- Clang on x86-64 builds with LLVM's X86FixupBWInsts pass off (`-mllvm -fixup-byte-word-insts=false`), here and in the player kits (Intel Macs too), a second line of defence for byte loads into an address register. The launcher's crash report is on. F9 is a reserved key; copying a file onto itself does nothing.
- Tests: `qilin_settings_tests`, `qilin_menu_preview` (CI runs Linux's tests under xvfb), more platform tests.
- `RtlNtStatusToDosError` knows STATUS_SEMAPHORE_LIMIT_EXCEEDED (298). A stop in the guest-memory fault handler is kept for the next start where nobody sees the log (`fatal.hpp`'s `keep_stop`; iPadOS).

## [0.51.0] - 2026-12-09

### Added

- `QILIN_PROFILE=1` (Windows): a sampling profiler of the game thread for stutter. About a thousand samples a second of its call stack, each with the frame it fell in; at exit `profile.txt` has the run's average, 1% and 0.1% lows as the overlay counts them, the frame-time percentiles, the frame times' spread, how late frame waits ended (and the scheduler's part of it), what the slowest 1% of frames spent their time on against the rest, the 25 slowest frames one by one, and every stack folded for flame-graph tools (the five slowest frames' own in `.worst.folded`). `QILIN_PROFILE_LINES=<name>` adds the own time of the functions so named by source line. F9 captures' frames are left out. Names come from the build's PDB (`docs/frame-timing.md`).
- Sound and controls options, as BillyHatcher--QilinRecomp has them: mute while another window has the focus (`mute_unfocused` in `[sound]`; the Game page), the rumble's strength (0–100%, `rumble_strength`) and a round dead zone for the sticks (0–50%, `stick_deadzone`; the rest of the travel stretched to the full range, 0 the default: the game's own only) on the Controls page. `qilin_platform_tests` checks the dead zone and the strength on a virtual pad, the settings tests the file.
- F1 → Display → HUD placement: Original or Custom, with horizontal and vertical insets of 0–25%, saved in `ghoulies.ini` (`hud_placement`, `hud_inset_x`, `hud_inset_y`), as The Simpsons: Road Rage has it. Custom moves the HUD's corners (the heart and the count), each corner's pieces together, to the insets asked for from the screen's edges (0: against them), at their own shape; messages in the middle third keep their places, and the menus and pages (in a 4:3 viewport of their own) are not touched. It works at every aspect ratio and with the HUD at the edges, in the middle 4:3 or stretched (`hud::corner_placement`, `host/hud_placement.hpp`). Checked headless at 64:27 with 10% insets in the mansion: the heart and the count sit 10% in from the right and top edges at their size.

### Changed

- **A render thread** (Windows and Linux; `QILIN_RENDER_THREAD=0` turns it off): the renderer's Vulkan work (recording, submitting, waiting for the GPU, presenting) runs on a thread of its own, the game's thread translating its Direct3D calls and going on with the next frame, at most one ahead (`gfx::make_threaded`, docs/graphics.md). Uncapped in the self test against the same build without it, on a quiet machine: 403 → 588 fps average, 1% low 102 → 127 fps, 99.9th percentile 10.3 → 8.5 ms. The menu's overlay draws a copy of each frame's ImGui draw lists, so the game's thread doesn't wait for the present to start its next. The renderer tests run again through it.
- The process runs at above-normal priority on Windows (`QILIN_PRIORITY=normal` keeps it normal), and the render thread above that: with a build running beside the game, the game's thread waited in the window's message pump for up to 1.6 s for its turn.
- Less work on the game's thread for each draw: the render thread's queue copies only the vertex constants a program reads (a few dozen of 194 vec4s, where it copied all 3.1 KB), and finds its kept shader code by the last draw's key before its maps; a vertex program loaded again unchanged no longer has the next draw gather and hash its words again; colours become floats by a table (the same values). Calls into the runtime's replacements of the game's libraries find theirs in a small cache before the tree of them (3.5% of the game's thread).
- Packed SSE arithmetic (`addps`, `mulps` and the rest: the game's matrix code) is lifted to one host vector instruction on x86-64, where it was four scalar operations each tested for a NaN; a NaN in a lane still takes the scalar path, so every result's bits are as before (a test checks the two against each other over 200,000 operand sets, NaNs, infinities and denormals among them).
- `QILIN_GPU_STATS=1` measures the GPU's own time by timestamps: busy milliseconds a frame, and the present pass's (SMAA, FSR, scaling, the menu) within it. `QILIN_PROFILE_THREAD=render` profiles the render thread instead of the game's. `QILIN_GPU_SLOTS=3` and `QILIN_FRAMES_AHEAD=2` deepen the queues (submissions in flight, presents the game's thread runs ahead) for measuring.
- The GCC builds: an unused staging-buffer helper left by the render-target blit removed (`-Werror=unused-function`).

- **Smoother play in the mansion, even frame pacing, and no stalls on saves and cached files**, measured with `QILIN_PROFILE` in the scripted self test (GTX 1080 Ti, 60 fps cap, 4× resolution, 64:27): 1% low 26 → 56 fps, 0.1% low 21 → 47 fps, the 99th percentile frame 32.6 → 17.2 ms, the 90th 17.6 → 16.9 ms, average 56.1 → 59.9 fps; the 99th and 99.9th percentile frames are now 16.7 ms, the time of a frame at 60 fps (the save's frame, the game's own 70 ms of work, is what is left). Uncapped: 1% low 67 → 76 fps, 99th percentile 14.1 → 12.6 ms.
  - The vertex arena takes a run only when it is drawn again in a later frame than its first. The imps' meshes come from new addresses every frame; kept on first sight they filled the arena, and about 1,500 draws a frame, the scenery's too, were converted for their draw alone. On a GPU with 8 GB of device memory or more the arena is 2,097,152 vertices, with 4 GB or more 1,048,576 (it was 524,288, which smaller GPUs keep): the mansion's scenery and characters then fit, and of the self test's 23 million draws 512 found no room, where 2.4 million did at 1,048,576. The vertex planes take 640 MB at the largest, 384 MB at 1,048,576 (235 before); with 4 GB or more they are made with the device, not at the first draws that want them (a 34 ms frame at the start).
  - A file the game wrote is closed on a thread of its own, after its bytes are flushed to the system on the game thread: on Windows a close can wait while the antivirus scans the file (0.5 s and 1.7 s for the 800 KB caches the mansion writes on partition 5). Opening it to write, deleting it or formatting its partition waits for the close.
  - The save history (five copies of a save before it is written over) renames the older copies down and writes the newest on the same thread, instead of copying all five with a flush to the disk each, 100 to 200 ms on the game thread at every save. A copy that can't be written is logged; the game's save goes ahead.
  - Float vertex attributes are copied a fixed size at a time (a call into the C runtime for every vertex was a tenth of the heaviest frames) and colours read through a table of the same quotients; the bytes are the same, which `qilin_d3d_vertex_cache_tests` checks.
  - A vertex program's key is hashed again only after a load into the GPU's program memory, not copied and hashed at every draw, and a draw's two shaders are found through a small cache of the keys looked up last.
  - Frame pacing ends a frame's wait at its time: asleep until 2.5 ms before it, the guest's other threads running, then on a high-resolution timer and a spin of up to 2 ms (`sched::precise_wait_until`; the timer's short waits ended up to 1.7 ms late), and the game thread takes the processor from a guest thread of its own priority as soon as its sleep ends (`sched::pace_until`). The scheduler's sleep ended on the clock thread's next look, or at the other thread's next wait, so frames at 60 fps were 16.7 and 17.7 ms by turns. A frame already late gives way to the other threads for up to 2 ms only while one of them is ready to run (`sched::yield_until`), not 2 ms with an idle processor every time; unlimited and Original keep their waits.
  - A read of a file the game can write, and a query of its size, take the size through the file's own handle, not by its path: a path query opens the file again, and on Windows waited 160 ms once in the self test while the antivirus looked at a cache file just written.
  - Opening or asking about a file no longer makes its partition's folder each time (once a run), nor on Windows reads the whole folder for a name that isn't there (NTFS already ignores case): the scene loads that create the mansion's caches lost a 29 ms frame.
  - Render-target uploads at an enlarged resolution go up at the game's size and the GPU enlarges them (a nearest blit by a whole number, exact), where B8G8R8A8 blits are supported; elsewhere each enlarged row is built once and copied for the rows it covers. Building and writing 20 MB at 4x on the CPU was up to 25 ms at a scene's first frames. `qilin_gfx_tests` checks every pixel at uneven scales and the pixels around them.
  - Render and depth targets the game lets go are kept, once the GPU is done with them, for its next target of the same size (up to eight): a new image at the render resolution was a driver allocation of up to 15 ms, at the scene changes that make them. A kept one starts cleared as a new one did (`qilin_gfx_tests`).
  - With the frame rate unlimited, the 2 ms each frame gives the guest's other threads ends as soon as none of them is ready to run: the sleep, ending on the scheduler's next look, was three quarters of the self test's median frame.
  - Vertices converted for one draw are written into memory that isn't zeroed first (a frame's worth of `memset` for the large mesh drawn at the save), a known vertex run is found with one hash lookup, and a draw's vertex constants are copied without clearing the block first. A draw's textures find their shape and their cache entry through small caches of the last ones looked up, and a texture without a palette no longer clears a palette buffer. A draw's vertex program, combiner setup and position matrix are found through the same kind of cache (found with `QILIN_PROFILE_LINES`: those lookups were a fifth of the draw's own time).
  - A draw's vertex attributes move between the draw's steps (and back to the spare kept for the next draw) as one pointer, not sixteen vectors each, and immediate-mode and inline-vertex draws take the spare too (moving and freeing them were 3% of the game thread uncapped).
  - A texture the GPU draws into has its memory hashed again only after a write event over it (the write tracking textures already use; `QILIN_CHECK_TRACKING` checks it), not once a frame for every one bound or sampled: 3% of the game thread uncapped.
  - The frame-rate counter (F3) puts only the slowest 1% of its 1,200 frame times in order for its lows, not all of them at every frame.
  - The last 2 ms of a frame's wait spin on the processor at a raised priority instead of yielding it at each look at the clock: on a machine busy with other programs (a build), a yielding thread waited up to 2.8 s for its turn back, the self test's worst frames at a 60 fps cap.

- Launcher 16 (`tools/player-kit/launcher/`): the same launcher folder as every sister project, the union of their copies (Toy Commander's several games per download, Wii Play's Dolphin disc images, Road Rage's image extraction, shader preparation, disc library scan and crash report, Metropolis Street Racer's bounded file reads and safer program swaps, and the shared JSON, version and command parser tests). Each game-specific feature is a `game.txt` key, off by default, so nothing changes for this game's players beyond the shared fixes; ADOPTING.md lists the keys.
- **Byte searches and comparisons in native batches** (BarbieWildHorseRescue-QilinRecomp's, from its `agent/native-performance`): forward `repne scasb` and `repe cmpsb` (2 and 20 sites in this game) call `rt::rep_scan8` and `rt::rep_compare8`, which scan guest RAM with `memchr` and `memcmp` a page at a time in place of a byte per turn of the loop, and leave the cursor, the count and the last operands (so the flags) where the byte loop would: at the first match, difference or end. Addresses outside RAM and the title's virtual memory (the kernel's RAM windows) still go a byte at a time. `qilin_tests` checks a scan and a compare across page boundaries. The game's code changes when it is next lifted.
- Texture uploads convert ARGB and XRGB texels two at a time, copy linear ABGR rows whole and expand a large P8 palette once before its lookups, and swizzled uploads step their Morton offsets incrementally with P8's palette applied while decoding (the same bytes, as `qilin_gfx_tests` checks). From BarbieWildHorseRescue-QilinRecomp.

## [0.50.3] - 2026-12-08

### Fixed

- Keep compiler cache entries separate when source paths, compiler arguments, or environment overrides differ.
- Preserve complete launcher records during concurrent writes. Keep both streams when child output and errors share a log.
- Validate update names and sizes, honor cancellation before unpacking, and preserve files when a new launcher name is already in use.

## [0.50.2] - 2026-12-08

### Fixed

- Bound vertex-cache eviction scans under allocation pressure to once per frame. Dynamic meshes in the mansion could otherwise scan the entire cache for every draw that needed space, causing progressive frame drops ([#2](https://github.com/Qilin1066/GBTGhoulies--QilinRecomp/issues/2)). Freed vertices still wait for the GPU before reuse; draws without cache space use their normal fallback.
- Cancel obsolete texture-pack loads on reload and finish pending texture dumps on exit.
- Improve validation of launcher metadata and keep installation cleanup within the download folder.

## [0.50.1] - 2026-12-07

- Ported matching Road Rage runtime fixes: guest stack/TLS reclamation, abandoned mutex handling, dispatcher failure handling, file-access and append semantics, pitched surface coherence and GPU copy ordering.
- Audio gain ramps persist across short blocks, rewritten ADPCM invalidates decoded samples, unchanged filter/rate conversions are reused, and long speaker catch-ups retain recent sound while captures keep every frame.

### Changed

- Updated the project code and documentation notices to all rights reserved.

## [0.50.0] - 2026-12-04

### Fixed

- **Zero normals in vertex programs**: RCP and RSQ of 0 are infinite, and the NV2A's vertex unit takes 0 × ∞ as 0 where a PC's GPU makes it NaN, so a zero normal normalised (dp3, rsq, mul) came out as NaN and whatever was lit by it could turn black or vanish. Their results are now kept finite (the largest float in place of infinity). From BarbieWildHorseRescue-QilinRecomp (its 0.9.1), with its renderer test.
- **fsin, fcos, fsincos and fptan of a NaN or an infinity**: the range test took them for an operand too large (C2 set, the operand left as it was), and fsincos and fptan then didn't push, leaving the x87 stack one short of the hardware's. Only a finite operand of 2^63 or more is out of range now. From SimpsonsRoadRage--QilinRecomp, whose difftest found it; the difftest's reference here gets the matching correction (Unicorn makes the same mistake for an infinity).
- **A damaged pipeline cache was never replaced**: when the graphics driver refused `vulkan_pipelines.cache`, the run went on with no cache and never wrote a new one, so every later start compiled every pipeline again. An empty cache is made and saved over the file now, and a header that claims more bytes than the file has isn't passed to the driver. From SimpsonsRoadRage--QilinRecomp.
- **Integer scaling one pixel narrow**: the picture's width came from the aspect as 1333/1000, so twice 640×480 was 1279 wide and one column in each run of texels was blended. The width is from the aspect itself, rounded. From SimpsonsRoadRage--QilinRecomp.
- **The same sound on ARM as on x86-64**: the audio library was compiled with fused multiply-adds allowed (the switch that forbids them was on the lifted code's target, which the audio library doesn't use), so on ARM64 the resampler's and the filters' sums could be fused and the samples differed from a PC's. The library is built without them now. From SimpsonsRoadRage--QilinRecomp.
- **The game leaving through the console's restart** (`HalReturnToFirmware`, which XAPI calls when the game's main returns or it launches the dashboard) stopped the runtime as an unimplemented kernel call. The run ends cleanly now: the mixer joined, the device destroyed, the pipeline cache saved. From SimpsonsRoadRage--QilinRecomp.
- **`RtlNtStatusToDosError` knows every failure the kernel returns**: six statuses the runtime gives a call made wrongly (too short a buffer, a buffer outside guest memory, a handle of another type, a mutant released by a thread that doesn't own it, a thread resumed past its limit, a write to the disc) weren't in its table, so XAPI turning one into its last error stopped the runtime. From SimpsonsRoadRage--QilinRecomp; qilin_host_tests asks for each.
- **A disc folder whose `default.xbe` is named in another case** (`Default.xbe`, `DEFAULT.XBE`, as some extractors write it) was refused on Linux and on a case-sensitive macOS volume: `qilin identify`, `qilin lift` and the game's start all asked for the lower-case name. They find it in any case now, as the game's own folders already were. The idea is BarbieWildHorseRescue-QilinRecomp's and Simpsons'.
- `qilin lift` tries a jump target inside a lifted function once: one that doesn't lift is reported instead of being tried for ever. (Every such entry lifts in this game today.) From BarbieWildHorseRescue-QilinRecomp.
- **The window survives what the display does to it**: a lost surface (the display driver restarting, the window moved to a screen another adapter drives) stopped the game with `VkResult -1000000000`; the surface and its swapchain are now made again from the window, giving up only after five losses in a row. Waiting for a window image is bounded at a quarter of a second (it waited for ever, so a compositor that handed none back hung the game with nothing in the log): the frame goes unshown and the game carries on. And a swapchain that stays "suboptimal" is made again three times, then used as it is, where it was made again before every frame, each time waiting for the GPU to idle. The idea and the limits are MarioKartDD-QilinRecomp's (its commit 3825915), re-made for this renderer.
- **Full screen switched with F11 or Alt+Enter is remembered** at the next start. It was kept only if the settings menu was opened and closed afterwards. From MarioKartDD-QilinRecomp (its 0.1.5).

### Changed

- **Textures and vertex runs are compared with the game's memory only after the game could have written them**, not every frame: a write event (a texture, surface or vertex-buffer lock, a destroy, a resource registered after its XPR bundle is read, the runtime's own copies) stamps the memory it covers, and a texture or vertex run is compared again only when its memory carries a newer stamp. Memory a destroyed resource had, memory locked by a thread that doesn't draw, and everything once a second thread draws are compared once a frame as before. This replaces the quick look of v0.43.1 (`QILIN_QUICK_COMPARE`, off since v0.43.2 after a player's fault). `QILIN_CHECK_TRACKING=1` compares everything as well and stops at the first change the tracking missed; the scripted self test ran its 372 s under it with no stop. `QILIN_TRACE_LOCKS=1` logs the write events. From SimpsonsRoadRage--QilinRecomp (its 5f60b09, which measured 13% fewer game-thread cycles in its race), with this game's write events read from its code (`docs/graphics.md`, "What the CPU writes").
- **The same sound on every platform, and cheaper mixing** (from SimpsonsRoadRage--QilinRecomp): the mixer and the reverb use the engine's own `exp`, `pow`, `log2` and `cos` (`audio/audio_math.cpp`, plain IEEE arithmetic) instead of the platform's maths library, so the sound is the same sample for sample on Windows, Linux and macOS, x86-64 and ARM64, and the reverb flushes its tail to zero below -289 dB, so processors that flush subnormals sound the same. Each voice decodes its samples once per block and allocates nothing while mixing, and saturation and the limiter do no look-ahead work when nothing is near full scale. `qilin_audio_tests` checks the mix against Simpsons' hashes.
- **Cheaper drawing and binding, the renderer from SimpsonsRoadRage--QilinRecomp** (`docs/graphics.md`, "Binding, vertex planes and pipelines"): texture descriptor sets are kept from frame to frame and the uniforms have a set of their own, so a draw allocates and writes no descriptor set and binds a set only when it changes; the primitive topology is set at the draw, so strips and lists share pipelines; each vertex attribute has a plane of its own at a shared vertex index, so draws keep their vertex-buffer bindings; indexed draws of points, lines, strips and triangle lists hand the renderer the game's own 16-bit indices where they are; only the vertex constants a program reads are compared and copied; pipelines no draw has needed before are built on a thread of their own while the game runs on (`QILIN_SYNC_PIPELINES=1` builds them on the draw), and the pipeline cache is saved on a thread of its own and at exit. Lighter GPU work: textures that are grey, grey with alpha, alpha alone, or red and green alone are kept in one or two channels (the same pixels), SMAA's edges are two channels, the present pass is made for the picture's settings, and texture decoding is 2 to 9 times faster (the same bytes). `QILIN_DRAW_STATS=1` and `QILIN_GPU_STATS=1` print the counts. In the scripted self test pipelines are bound in 10.6% of draws and descriptor sets in 35%. This game keeps its own cull and front-face rule, the iPad's park, and draw slots of 262,144 vertices (Simpsons' 65,536 took 8,000 extra submissions in the mansion).
- **The players' launcher is launcher 6** (copied from Toy Commander's): Play on iPad builds an app that asks for entitlements again without them when a free team can't sign them, and says what that may cost; this game's iPad app asks for none, so nothing changes for it.
- **The fixed-function vertex program is built once for each configuration**: it was built, with its list of instructions, for every fixed-function draw and thrown away when the shader was known already. From SimpsonsRoadRage--QilinRecomp, where that was 7% of the game thread.
- **The kernel's priority boost**: a thread whose wait is ended by `KeSetEvent` runs at its base priority plus the increment the caller passed (1 for `NtSetEvent`, `NtReleaseMutant` and a critical section's hand-over), up to 15, and drops one step back each quantum it then uses up, as the console's kernel does; and a thread whose quantum ends gives way to a ready thread of its own priority or higher. A thread woken by another of the same priority therefore runs at once instead of after the waker's 20 ms quantum (Simpsons' loader got one file read per quantum without it). DirectSound's completion events stay unboosted. From SimpsonsRoadRage--QilinRecomp. `KeTickCount` was already written only by the clock thread here, so Simpsons' other half of this (a tick count that only moves forward with two writers) isn't needed.
- **Indirect calls through a hash table and a cache at each call site**: lifted code's 1,554 indirect calls and jumps (most of them C++ virtual calls) found their target by a binary search of the 7,713 lifted functions, about 13 dependent, badly predicted steps. `qilin lift` now also writes an open-addressed hash of the table into `table.cpp` (16,384 slots, 1.4 probes a lookup on average), and each call site keeps the entry of its last target, so a call to the same target as last time is a load, a compare and the call. The runtime's own calls into guest code (`rt::call`) use the hash too. The game's code changes when it is next lifted. From SimpsonsRoadRage--QilinRecomp, which measured the lookup at 2.2% of its game thread before the site caches and 0.2% after.
- **Build and CI housekeeping, from the sibling projects**: every workflow job has a time limit (a hung download or test held a runner for six hours), a newer push replaces the run under way (never a release tag's), CI's token is read-only, and the LLVM-MinGW, MoltenVK and licence downloads are tried three times. Compiler errors and warnings show as annotations on the commit (`.github/matchers/compilers.json`). `.gitattributes` fixes line endings (LF in the repository, CRLF for `.bat`, vendored files left alone), so the shell scripts run from a Windows checkout. CMake refuses a 32-bit host with a sentence, `QILIN_MSVC_MP` (6) bounds the lifted files Visual Studio compiles at once in place of a bare `/MP` (about a gigabyte each), and `qilin_powershell_syntax_test` parses `tools/build-ghoulies.ps1` wherever PowerShell exists.
- **Controllers are the game's only while its window has the focus**: with another window in front the pads read as idle and their motors rest, so a controller used in another program no longer plays (and rumbles) this game too. The keyboard was already so. A run without a window is unaffected. As the GameCube, Wii and Dreamcast projects do (PunchOutWii-QilinRecomp's 8103309).
- **Release checks in the download workflows**: a release tag that disagrees with CMake's version stops the three workflows (the launcher's updater compares the two; ApbArcade--QilinRecomp's check), and the Windows zip's `game.txt` is checked for the release keys the updater reads (MarioKartDD-QilinRecomp's).
- CI fails if a file the repository ignores (game data, lifted code, build output) is tracked (BillyHatcher--QilinRecomp's check).
- **x87 operations' common cases inlined**: `fadd`, `fsub`, `fmul`, `fdiv` and `fsqrt` have their usual cases (24-bit precision with 24-bit operands and a finite result; 53 or 64 bits with no NaN) always inlined and the rest out of line, with the same results; a bit test replaces `std::isfinite` (a call into the C runtime under MSVC); `fld32`, `fst32` and the other small helpers are always inlined; `sin`, `cos` and `tan` remember their slow path's last 64 results per thread. From SimpsonsRoadRage--QilinRecomp, as BarbieWildHorseRescue--QilinRecomp has it.
- **x87 constants read at lift time**: an x87 operand at a fixed address in a read-only section of the executable (948 of them, the maths' constants in `.rdata`) is read by `qilin lift` and folded into the code, with its load and checks. From SimpsonsRoadRage--QilinRecomp, by way of BarbieWildHorseRescue--QilinRecomp.
- **Read-only data is mapped read-only**: the executable's preloaded sections that are neither writable nor code (`.rdata`, `DOLBY`, `dirtydisk_bitmap`), from which `qilin lift` folds constants, can't be written once loaded; a write there stops the run with `the game wrote to read-only data at <address>` instead of going on out of step (`docs/runtime.md`, Read-only data). From SimpsonsRoadRage--QilinRecomp, by way of BarbieWildHorseRescue--QilinRecomp.
- **The lifted code keeps the guest's registers in locals across calls, and is a third smaller** (SimpsonsRoadRage--QilinRecomp's rounds 3 to 10, as BarbieWildHorseRescue--QilinRecomp took them, `docs/recompiler-core.md`): the x87 stack in locals wherever its depth is known at lift time; registers stored at a call or exit only if written since the last one and loaded after it only if read next; a direct callee that provably can't touch a register leaves it in the caller's locals (`qilin lift` summarises what each function reaches); `jbe`, `jl`, `jg` and the like compute their condition where the flags are made; small leaf functions (285, at 1,141 call sites) run inline in their callers (`qilin lift --inline n`); x87 tags kept relative to TOP; esp computed after calls whose stack effect is proven (3,001 functions); x87 fast paths that skip tests on operands proven narrow; a register plus a small displacement added in 64 bits, with guest RAM's first 64 KB mapped again at 4 GB so that a sum the x86 wraps lands on the same bytes. The MMX registers stay locals (this project's own), stored at every call and exit and loaded after a call. The lifted code is 30% smaller (MSVC x64: 12.6 to 8.8 MB; `qilin_run.exe` 15.5 to 13.5 MB) and the game thread took 11% and 16% fewer cycles in the scripted self test (two rounds side by side).

### Added

- **Texture packs**, from The Simpsons: Road Rage (Ridge Racer 7's `texture_packs.*` class with Billy Hatcher's name hash), named as there: PNG files named `<width>x<height>_<hash>.png` in `textures/load` in the data folder (or folders in it) are drawn in their textures' place, at any size, mipmapped where the original is; `dump_textures` saves every texture drawn, so named, to `textures/dump`, once. The hash is of the texels, the texture's Format and Size words and its palette, a file format that stays the same everywhere. PNG files are read and written on a thread of their own, so a frame never waits for them (the original shows until its replacement is ready); Reload in the menu reads the folder again, and turning packs off puts the game's own textures back. 2D textures only, not cube, volume or linear ones, nor the game's render targets; a texture that keeps changing (a movie) isn't dumped frame by frame; a bad file is said in the log, never fatal. `ghoulies.ini`'s `texture_packs` (on) and `dump_textures` (off), on the menu's Display page (`docs/graphics.md`); on the iPad the `textures` folder is in the app's Documents data folder.
- **The iPad (and iPhone), from the Mac** (`docs/platforms.md`), as Toy Commander--QilinRecomp's: the macOS download's app now carries an iOS kit (`Contents/Resources/ios-kit`), so its launcher shows **Play on iPad**: it compiles the game lifted from your disc for iPadOS with Xcode, signs it with your Apple ID, installs it on your iPad and copies your disc folder into the app's folder there, where the game finds it. The runtime builds for iPadOS and iOS 16 or newer with `QILIN_IOS` (the desktops are unchanged): SDL3 for UIKit, MoltenVK linked in statically with volk given its loader, a Metal layer's Vulkan surface, the game on a 16 MB stack of its own (and 16 MB guest threads), guest RAM as one Mach memory entry mapped at its three addresses (an app has no POSIX shared memory), the data folder and log in the app's Documents, a message for a stop, the game parked in the background, the settings menu inside the safe area, a controller to play. `tools/player-kit/package-ios-kit.sh`, `ios.cmake` and the Xcode project in `tools/player-kit/ios/` (Toy Commander's) make the kit; CI builds it for a device and the Simulator, links the app from each, and runs it in an iPad Simulator in its self test (`QILIN_IOS_SELFTEST=1`: the no-game-data message, guest RAM's three views, MoltenVK's device, frames drawn by the real renderer).
- **`qilin_run --press SCRIPT`**: controller presses on port 1 at the frames named (`FRAME:BUTTONS[/FRAMES]`, comma-separated, such as `2100:start/8,2400:lu/60`; buttons a b x y black white lt rt up down left right start back ls rs, and a stick pushed fully, lu ld ll lr ru rd rl rr), for headless and test runs with no one at the controls. By frame, so a script lands where it did whatever the host's speed, which `selftest.txt`'s seconds don't. From BarbieWildHorseRescue-QilinRecomp (`recomp/runtime/host/input_script.cpp`); its `--virtual-time`, which makes whole runs repeat frame for frame, is not here yet.

## [0.49.3] - 2026-11-29

### Added

- The launcher supports controller navigation. Use the D-pad or left stick to move and A/Cross to select Play, build options, or updates.

### Fixed

- Fixed the level-load crash when the game reads the combined projection and viewport matrix.

## [0.49.2] - 2026-11-29

### Fixed
- **Character shadows while the camera moves**: a larger depth offset for the character-shadow projection pass prevents large sections of the shadow from dropping out in the sampled GTX 1080 Ti greenhouse test. Faint striping can still occur.
- **Folders with any characters in their names on Windows, everywhere**: qilin and the game already read their arguments as UTF-8, but a few places still turned paths into the ANSI code page, which fails (or throws) on names outside it: the game's disc folder listings (kernel_io), the settings menu's settings-file line and its save errors, capture archives and render-target dumps, and qilin lift's check for stale chunks. All go through UTF-8 now. qilin_tests runs the real `qilin identify` on a folder with a Japanese and an accented name.

## [0.49.1] - 2026-11-28

### Fixed
- **The launcher's build cache works when your data folder's path is very long**: past Windows' 260-character limit it used to fail without a word, so every build compiled everything again; a file it can't cache is now noted in build.log (launcher 4).

## [0.49.0] - 2026-11-28

### Added
- **Downloads for Windows, Linux (x86-64 and ARM64, the Raspberry Pi 4 and 5) and macOS (universal)**, with one launcher, `Play Grabbed by the Ghoulies`: unzip (or open the disk image), double-click it, choose the folder the disc was extracted into (or drag it onto the window), and the first start builds the game from it; then Play. The launcher is Toy Commander's (ToyCommander--QilinRecomp's `tools/player-kit/launcher`, launcher 2), copied unchanged: it says straight away whether the folder is the supported release, builds with its own job pool and an object cache, keeps the working game when a build fails, updates from GitHub Releases, and adds a desktop shortcut or menu entry. Everything about this game is in the download's `kit/game.txt` (`tools/player-kit/games.sh`). Windows bundles LLVM-MinGW, Linux zig 0.17.1 (glibc 2.35 or later), and macOS uses Apple's clang from the Command Line Tools, with MoltenVK v1.4.2 in the app. Built by `.github/workflows/player-kit.yml`, `player-kit-linux.yml` and `player-kit-macos.yml` on every push and attached to the `vX.Y.Z` release: `GBTGhoulies--QilinRecomp-<version>-windows-x64.zip`, `-linux-x86_64.tar.gz`, `-linux-arm64.tar.gz` and `-macos.dmg`. CI checks each one unpacked (`tools/player-kit/smoke-linux.sh`, `check-macos.sh` on Apple silicon and Intel): the layout and `kit/files.txt`, the bundled compiler building and linking a program against the kit as the launcher does, and the recompiler's `identify`.
- **`qilin identify <folder> --json [--build <title>]`**, the launchers' contract (`recomp/src/identify.cpp`): one JSON object and exit 0 for the USA release (MS-083: the certificate's title ID and the XBE's timestamp, 24 September 2003), 3 for another game (named from its certificate) or another release of this one (its region and build date), 2 for what can't be used (no folder, no `default.xbe`, a disc image not yet extracted, an unreadable XBE, or a missing `bundles`, `demand` or `xwavebank` folder), each with a plain sentence for the player. Nothing is written. `qilin_tests` covers each case on a synthetic XBE and folder.
- Dear ImGui's SDL_Renderer backend (`imgui_impl_sdlrenderer3`, the launcher's) from the vendored v1.93.0 commit, and XbSymbolDatabase's licence in `third_party/`.

### Changed
- **The Windows download's `Play Ghoulies.bat` and `kit\play.ps1` are gone**: `Play Grabbed by the Ghoulies.exe` replaces them. Unzipped over an old download, it removes what that left (`Play Ghoulies.bat`, the top-level `Ghoulies.exe` and logs, `kit\play.ps1`, Ninja and its files: `game.txt`'s `old_files`) and keeps the disc folder it remembered (`work\disc-folder.txt`, `old_input_file`).
- The kit's `kit.ninja` is now `build-flags.txt`, as the launcher reads it, and `libghoulies_kit.a` takes the start-up and dispatch as a library of their own (`ghoulies_kit_main`).
- SDL3 is fetched with its renderer and dialogs (the launcher's window and folder chooser), and C++ module scanning is off, so zig's Clang (the Linux download's compiler) builds the project.
- The Windows launcher check (`tools/check/launcher_check.ps1`, `launcher_stub.cpp`) is replaced by the launcher's own tests, `qilin_launcher_*_test` and `qilin_launcher_build_test`, in `ctest` everywhere.
- README rewritten to the layout shared by the QilinRecomp projects: what works and how to build and play it, without the development history.
- **Frames are saved as compressed PNGs**, so a capture is a file a player can send: the writer has its own deflate (per-row PNG filters, LZ77 over a 32 KiB window, dynamic or fixed Huffman codes, a stored block where neither saves anything) in place of stored blocks only. On captured frames, a 3200×1440 one went from 18.4 MB to 2.0 MB and a 640×480 one from 1.23 MB to 0.24 MB, so a capture from 76 MB to about 13 MB. Writing takes longer (0.4 s instead of 0.1 s for the large frame, 40 ms instead of 8 ms for the small one); a test run's clock and the game's step are held through a capture regardless. `--dump` writes its frames the same way. Python's zlib decodes them to the same pixels, as it does noise (kept stored), a flat frame and a 1×1 one.
- **Captured and dumped frames are written on a thread of their own** (`gfx::write_png_later`), so compressing them no longer holds up the game's frames. The writer keeps them in order and holds at most 256 MB of frames not yet written; a run that makes frames faster than they compress waits for it. A capture is packed once its frames are written, and the runtime finishes writing before it exits: a 200-frame `--dump-frames` run on the real disc left all 200 frames, the last one a picture that decodes. `qilin_gfx_tests` checks the thread writes the same bytes as the direct call.

### Fixed
The first seven from a review of the graphics code against the NV2A and the game's own D3D, without a game run.
- **Fog and the specular colour on pixel shaders without a final combiner.** The original's fog flush (`0x178AC0`) sets its fog/specular final combiner both when no pixel shader is bound and when the bound one has none of its own (`+0x784` = 0); the runtime only did the first, so such shaders' pixels came out as r0, unfogged and without D3DRS_SPECULARENABLE's colour. Every detailed draw in 16 F9 captures from 2026-11-25 (20,673 of them) uses a pixel shader with no final combiner, so any of them drawn with fog on was missing it.
- **The bump-environment matrix's second row.** The XDK numbers the texture-stage states MAT00, MAT01, MAT11, MAT10 (22-25), not D3D's PC order: the game's own setter (`0x15AE49`) stores its matrix's M10 to 25 and M11 to 24. The shader took 24 as M10, so BUMPENVMAP offsets used M11 where M10 belonged and the other way round (a scale-only matrix offset diagonally). No captured scene uses a bump mode.
- **D3DVSDT_FLOAT2H** (NV2A size "3W") reads three floats as (x, y, 0, w); it read four as (x, y, z, w), one past the attribute, and gave inline vertices the wrong stride.
- **Vertex-program LOG of 0 and of infinity** gives the mantissa 1, as the hardware, not 0/0; **LIT** gives no specular unless N·H is above 0, as xemu (`pow(0, p)` is undefined in SPIR-V and NaN on some GPUs).
- **States the renderer doesn't read are now said once in the log** if a draw meets one away from its default: point or wireframe fill (the game draws wireframe at `0x158331`, around `0x1582A0`), a logic op, a texture stage's colour key or signed channels, and two-sided lighting where it could show. They were stored and silently ignored. The game turns two-sided lighting on in its device setup (`0x5D3E6`), so it's said only for a draw with culling off whose combiners read v0, v1 or their sum: none of the 744 detailed cull-off draws in the captures does.
- **D3DTSS_ALPHAKILL is drawn**: a pixel whose texel has alpha 0 in a stage with alpha kill on is discarded, as the NV2A does (decided once every stage has sampled). The game turns it on for stage 0 (`0x61F2C`, with the alpha test off), and those pixels were drawn. `qilin_gfx_tests` checks the shader gains its discard only for a stage that samples.
- **A texture locked within a frame is compared again before its next draw.** Textures were compared with guest memory once a frame, so a texture the CPU rewrote (Lock waits for the GPU) after its first draw in a frame kept its old texels for the rest of that frame. A texture is now also compared after a lock of its memory; the upload goes in between the draws, in order.
- **Captures (F9) 15-30 times as fast at high render resolutions**: the frame read-back buffer is cached memory where the GPU offers it (it was write-combined, so the CPU read each byte of it over the bus), and its pixels are copied out in one pass before they're averaged or reordered. On a GTX 1080 Ti at 3200×1440, a captured frame took 2-8 s (median 3.0 s) and now takes 0.1 s, 0.23 s for the first frames, which are also saved at the render resolution. The same script ran its 8 captures to the same frame.
- `qilin_gfx_tests` allows the GPU's BC1-3 decoding to differ from the decoder's by 4 levels, not 2: NVIDIA's hardware rounds the interpolated colours further from the exact thirds than Mesa's lavapipe (by 4 on a GTX 1080 Ti), which BC decoding allows. The test failed on NVIDIA GPUs.
- **A test run's clock stands still through a capture**, as the game's step does. On the wall clock, a capture that took 30 s (twelve 3440×1440 frames at 2-5 s each) let the script's next 30 s of steps land while the game moved 12 frames: in a 372 s run on a GTX 1080 Ti the game moved 70 frames between the first capture, at 205 s, and the end, and the script's later inputs and captures tested nothing.
- The launcher's file hashes resolve a relative path against PowerShell's current folder, as `Get-FileHash` did; .NET alone resolves against the process's folder.
- Guest file names can no longer reach host files outside the disc or the data folder. `..` was refused, but a component such as `bundles/../../x` passed whole to the host, which split it at `/` (and, on Windows, `C:x` named another drive). A component holding `/`, `:` or a NUL now fails with `STATUS_OBJECT_NAME_INVALID`; neither FATX nor the disc's file system allows those characters, so the game's own names are unaffected.
- `NtQueryDirectoryFile` answers `STATUS_NO_SUCH_FILE`, not `STATUS_NO_MORE_FILES`, when a mask matches nothing in a directory that isn't empty, as XAPI's `FindFirstFile` expects (`ERROR_FILE_NOT_FOUND`).

### Tests
- The I/O manager refuses separator, drive and NUL names on the disc and the hard disk (nothing is created outside the partition), and a mask that matches nothing is "no such file" on a fresh or restarted scan, while a restart with a matching mask finds its entry again.
- **The differential test and the x87 checks run on Windows**, with Zig's C++ compiler (`pip install ziglang`): `libdifftest.dll`, no `-fPIC`, a compiler given as a command and its options (`"zig.exe c++"`), worker stacks of 255 MiB (Python's most there), `.exe` drivers. First run against the real disc on Windows (2026-11-25): every lifted function built at `-O2` with warnings as errors under Zig's Clang; all 7,713 lifted functions run (183,937 trials, 2 workers: 14 ran short of memory): 5,914 with matching trials, 1,799 where every trial faulted in both or hit the budget, 0 mismatches; `rounding.py` 40,000 cases and `transcendental.py` every range, 0 mismatches.
- **The differential test's reference follows Intel's SSE NaN rule**: with a NaN in both operands of add, sub, mul or div (scalar or packed), Unicorn returns the source's NaN, the hardware the destination's, quietened, as the lifted code does. The one mismatch of that run (`0x54170`, `addss` of `FFC00000` and `FFFFC000` at `0x542C6`, the wrong NaN then carried on through memory) was the reference's; with the correction it and its callees match over 2,000 trials.
- `x802d`, the difftest's 80-bit to double conversion, gives an infinity for a value beyond a double's range instead of stopping the worker with Python's OverflowError (the x87 reaches 2^16384).
- **The difftest's data memory isn't executable.** A CRT fragment entered mid-function (SEH handlers `0x16B72C`, `0x16C340` and others) returns through a frame it doesn't have; Unicorn then ran stack data as code where the hardware and the lifted code fault. Both now count as faulting.
- **The difftest harness's `rdtsc` gives the reference's clock** (from 0 each trial, 1000 a read) instead of trapping, so code that reads it (`0x1AFA60`) compares.
- **The x87 sticky exception flags are cleared before each `fnstsw`/`fstsw` in the reference,** as the lifted model keeps only C0-C3 and TOP (`docs/recompiler-core.md`). The one difference it hid was `0x1C8E8B`'s ZE bit left in `eax`.

## [0.48.2] - 2026-11-27

### Fixed
- Back-buffer rendering now uses the depth/stencil attachment the game actually selected: the device buffer, a different depth surface, or none. Previously it always used the device buffer, so an unbound depth/stencil test could still hide pixels and a temporary buffer's mask was ignored. Destroying a custom depth buffer attached to the back buffer detaches it safely.
- Viewport clipping handles origins outside a smaller target and overflowing extents without unsigned wraparound or enormous widths/heights. Valid viewports retain their existing dimensions and depth range.
- Restarted dynamic-rendering passes explicitly order writes to colour/depth attachments even when their layouts stay the same. The previous early return only considered layout changes; Vulkan does not guarantee ordering across separate rendering instances. This removes that dependency on driver behaviour; the software driver did not reproduce a visible failure from this omission.

### Diagnostics and tests
- F9 captures include model-view/composite matrix changes, projection updates, viewport, film format, aspect ratio, time step and selected targets, including ordinary back-buffer draws omitted by the detailed draw filter. These are for investigating the reported basement pickup camera; no scene-specific camera fix is claimed without a reproducer.
- Added pixel readback for unbound/replaced/destroyed back-buffer depth attachments, stencil masks, interrupted passes, and transparent effect rectangles, plus native viewport boundary/overflow tests over two device lifetimes. Restoring the previous attachment behaviour fails six pixel checks; restoring the previous viewport arithmetic fails the native test.
- See [the validation record](docs/validation-0.48.2.md) for completed checks and remaining in-game verification.

## [0.48.1] - 2026-11-27

### Fixed
- Final-combiner inputs retain values above one until the final arithmetic unless `CLAMP_SUM` requests saturation. Signed `V1R0_SUM` terms are added before mapping, and complements use signed values. RGB-only `V1R0_SUM` and `EF_PROD` expose zero alpha instead of unrelated values affecting transparency.
- Two-sided lighting selects back diffuse/specular vertex outputs on back faces. Clockwise front-face winding stays stable when culling changes.
- Descriptor-pool rollover occurs before uploading vertex, index and uniform data, so every part of a draw uses the resulting submission slot's ring. Draws roll over before exhausting the pool, leaving space for presentation. A configurable smaller pool allows inexpensive regression tests.
- `D3DTSS_MAXMIPLEVEL` limits the most detailed sampled mip and clamps to the available levels. Disabling mip filtering still uses level zero.

### Tests
- Pixel readback covers final-combiner arithmetic/alpha, both face colours and culling modes, descriptor rollover with changing constants and indexed geometry, and mip selection including oversized limits. Restoring the previous combiner translator failed 21 pixel checks before the additional transparency regression was added.
- The previously unpublished patch was restored against upstream commit `45495d4` after the workspace resumed from an older snapshot; these fixes and the 0.48.2 changes are revalidated together.

## [0.48.0] - 2026-11-22

### Changed
- Lifted code no longer bounds-checks each guest memory access. Every guest address lies inside the 4 GB reservation, so an access to memory that isn't mapped faults; a fault handler (signals on Linux and macOS, a vectored exception handler on Windows) turns it into the same stop a checked access gave, naming the guest address. Faults outside guest memory go to whatever handled them before. `-DQILIN_CHECKED_MEMORY=ON` restores the per-access checks for bring-up; it also governs `qilin_run`, the player kit and the link check.

### Fixed
- The main thread's x87 control word (0x027F) is set before the scheduler copies the main thread's registers, so threads and DPCs created later start with it too, as on the console.
- The player kit's launcher hashes files with .NET rather than `Get-FileHash`, which is missing when Windows PowerShell inherits a PowerShell 7 module path (started from pwsh, for example). The launcher stopped there; the hashes are the same, so existing builds aren't redone.
- DirectSound buffers created with `dwBufferBytes` get their own zeroed memory, reused when such a buffer is released, rather than stopping as unmodelled. Ported from the Wild Horse Rescue recompilation.
- DirectSound-owned buffer reuse clears every byte, including trailing 1-3 bytes when the requested size is not divisible by four. Dirty data at the tail could survive release and be handed to the next buffer.
- Guest RAM mapping installs the process fault handler once. Repeated mapping previously captured its own Linux/macOS handler as the previous handler; a subsequent non-guest fault recursively called itself instead of reaching the original handler. Windows no longer accumulates duplicate vectored handlers.
- The Windows launcher regression resolves Chocolatey's Ninja shim to the underlying executable before copying it into the fixture.

### Tests
- Native DirectSound calls create, lock, dirty, release and reuse buffers of 1, 2, 3, 5, 6, 7 and 4,099 bytes. Tests check complete zeroing, allocation reuse and wraparound lock regions.
- Isolated Linux/macOS child processes map guest RAM twice and verify that non-guest SIGSEGV and SIGBUS reach pre-existing handlers. An alarm bounds failure time.
- [Validation record](docs/validation-0.48.md).

## [0.47.0] - 2026-11-22

### Fixed
- Player-kit updates always relink a changed runtime archive, even if an extracted update preserves older file timestamps. The previous content check could request a rebuild while Ninja still considered the old executable up to date.
- Runtime headers, the bundled compiler executable, build flags and the disc executable participate in compilation identity. Changes invalidate guest objects independently of modification times; runtime-only archive changes reuse those objects. `-Rebuild` now cleans generated build outputs before compiling, while retaining the installed executable until its replacement succeeds.
- Player shutdown destroys the Direct3D device before its window and controllers. This runs menu/renderer teardown, joins the pipeline-library worker, waits for GPU work and finalises caches. An unfinished F9 trace is closed and its remaining folder reported. Normal guest return, window/menu quit, scripted quit and frame-limited exits use the cleanup path; repeated shutdown is safe.

### Tests
- The Windows launcher regression now uses real Ninja with a synthetic compiler and disc. It checks old-timestamp archive/header/compiler changes, changed disc contents with unchanged certificate metadata, unchanged-build reuse, explicit clean rebuild, locked installation recovery and literal Unicode child arguments. Windows CI requires its test tools rather than silently omitting the test.
- Added a Vulkan-backed host Direct3D lifetime test using synthetic guest RAM and three no-op startup helpers. It creates and destroys two devices, closes the pipeline-library file and checks repeated shutdown. Linux CI requires it to run.
- [Validation record](docs/validation-0.47.md).

## [0.46.0] - 2026-11-22

### Fixed
- Fixed-address reservations cover the full original address/size range after rounding the base down. For example, `0x51001 + 0x1000` reserves `0x50000..0x53000`, rather than ending before the requested bytes. Zero sizes, overflowing ranges and impossible limits are rejected without altering reservation state; smaller explicit alignments no longer inherit artificial 64 KiB gaps.
- Zero-length commits are rejected. Zero-length decommit requires the reservation's actual base; successful native decommits return the rounded address/extent to the guest. Native allocation checks commit success and rolls back a failed reservation rather than returning success with unusable memory.
- A controller ignored while all four ports are full is picked up automatically when another controller disconnects. Controllers already assigned keep their ports; no unplug/replug of the waiting controller is needed.

### Changed
- Save-history rotation uses a checked streaming copy with a fixed 64 KiB scratch buffer instead of loading each snapshot completely into RAM. Copies use the same flushed temporary-file and atomic-replacement path as settings; failed copies preserve the destination. History I/O now contributes to long-frame file-I/O timings.

### Tests
- Added allocation/decommit boundary and native-kernel tests, failure rollback under simulated memory pressure, snapshot copy tests across multiple chunks (including Unicode, binary data, empty files and copy-to-self), and a five-controller hotplug test.
- [Validation record](docs/validation-0.46.md). No complete-game compatibility claim is made.

## [0.45.1] - 2026-11-22

### Fixed
- **The scheduler's first clock read** initialises its state before sampling `now`. The subtraction's operands could previously be evaluated in the other order, making the first sample earlier than the clock's start and wrapping the unsigned elapsed time. The new timer integration regression caught it on Clang/Linux ARM64/macOS; the exact bounds check is retained.
- **MSVC warnings-as-errors**: MMX scalar lane masks use a right shift from `UINT64_MAX`, which works for 64-bit lanes without a syntactically out-of-range left shift in a conditional's unused branch. MSVC rejected that branch while instantiating the existing MMX regression checks. Lane-mask values are unchanged.

## [0.45.0] - 2026-11-22

### Fixed
- **Windows builds after 0.44.0**: filesystem conversion helpers now live in a platform-header-free `path.hpp`. Including the command-line decoder from the audio code had brought in Windows' `far` macro, breaking the HRTF filter's local variable in both MSVC CI and the LLVM-MinGW download. That variable is also named `far_ear` now. The UTF-16 command-line decoder remains in the player and recompiler.
- **Absolute kernel timers** now interpret positive due times as system timestamps since 1601 and convert them onto the scheduler clock, as kernel waits already intended. They were incorrectly treated as elapsed runtime ticks. Relative waits/timers handle `INT64_MIN` and saturate overlong deadlines without signed overflow or nanosecond wraparound. Periodic timers retain their phase and coalesce missed expirations after a stall instead of firing a catch-up burst every millisecond.
- **WAV captures** check header writes, seeks, data writes, flush and close, retaining the first failure. They use 64-bit seek offsets on Windows and stop at the RIFF size limit rather than wrapping the header. Encoding uses bounded scratch space; NaN becomes silence and infinities saturate. Capture errors stop/report the dump while playback continues.
- **Audio shutdown** explicitly joins the mixer before the platform stream is destroyed when guest main returns. Window/menu quit, scripted quit and `--frames` exits also stop controller motors and finalise audio captures before exiting; `std::exit` bypasses the automatic input/output destructors.

### Tests
- Timer arithmetic and real guest timer structures cover absolute/relative due times, cancellation, extreme deadlines and periodic catch-up.
- WAV tests check live and final headers, Unicode paths, sample conversion, invalid destinations, RIFF-limit refusal and real `/dev/full` failures.
- A host regression starts the actual DirectSound mixer through its native replacement, mixes into a capture, then joins/finalises it and checks idempotent shutdown before guest RAM is released. Host tests link the empty dispatch fixture, without game files.
- [Validation record](docs/validation-0.45.md).

## [0.44.0] - 2026-11-22

### Added
- Five pre-write generations of title-save files, outside the guest disk at `save-history/partition1/<relative file>/{1..5}.bin` (newest first). Existing files are protected before truncation, first write or resize per handle, and file deletion on close. Cache partitions are excluded. Backup failure refuses the mutation. Recovery instructions are in the Windows download's README; these are per-file copies, not whole-save transactions.
- ROM-free platform tests for repeated settings replacement, UTF-8 BOMs, Unicode file paths, initial audio outage/recovery, virtual-controller rumble disable/pause/shutdown and balanced audio subsystem ownership.
- Windows launcher regression using native child-process fixtures: same-version kit rebuilds, a locked executable, recovery after a failed installation, and disc paths with spaces, Unicode and shell metacharacters.
- Ordinary CI compiles and links the complete player entry point and dispatch with an empty function table. No game data is needed. Linux CI requires the Vulkan test to run rather than silently accepting a skipped renderer.

### Fixed
- Settings and Vulkan pipeline cache replacement now use a shared, flushed, unique temporary file and atomic replacement, including replacing an existing file on Windows. Failed writes remove temporary files and preserve the existing destination. Unreadable settings are no longer replaced with defaults during loading; UTF-8 BOMs are accepted.
- Kernel file I/O checks read, write, flush, close and resize errors; failed writes remain failures for that handle. Negative/overflowing offsets and undersized information structures are rejected; append uses the NT end-of-file sentinel. Read-only handles on writable partitions no longer cache stale sizes. Raw configuration writes and format-header writes also check failures.
- Zero-length voice mixes and submix feeds no longer form references into empty sample buffers (found with UndefinedBehaviorSanitizer). Zero-frame gain priming is preserved.
- Audio output checks SDL submission/rate/start errors and retries after initial or subsequent outages. A stalled queue triggers reopening; outage samples are counted as dropped instead of counted as submitted. Recovery retains the established channel count, using stereo if no device opened initially.
- Disabling rumble, opening the settings menu or destroying input stops the motors immediately. SDL rumble uses a short renewable lease to limit vibration after a stall; fallback Windows XInput motors are stopped too.
- Windows command lines are decoded from UTF-16; the XBE loader, lift output, runtime disc/data paths and cache/audio/PNG file boundaries use native paths. Source and kit launchers start the executable directly rather than passing disc paths through `cmd.exe`, keeping `%...%` and `&` literal. Error output is in `run-errors.log`, beside `run.log`.
- Player-kit identity checks the archive, lifter, build flags and launcher contents, not only VERSION. Executables are staged and the previous one retained; a failed replacement leaves the working executable and build stamp intact. Source and kit launchers remember a new disc only after a successful build.

### Documentation
- [Validation record and remaining completion checks](docs/validation-0.44.md).

## [0.43.4] - 2026-11-21

### Added
- **An F9 capture holds its first frames at the render resolution too** (`full_NNNNN.png`), not only reduced to the game's 640×480: thin stripes and edges the reduction averages away show there. The shadows' stripes on a GTX 1080 Ti didn't show in the reduced frames, and the larger depth offset in 0.43.3 didn't remove them.

## [0.43.3] - 2026-11-21

### Fixed
- **Striped, flickering shadows on NVIDIA**: a biased draw that doesn't write depth (the projected shadows, drawn as the floor again by another vertex program) gets eight times the console's constant depth offset (32 steps of 24-bit depth). On a GTX 1080 Ti the two programs' depths still differed by more than the console's 4 steps in bands across the floor, at every resolution, frame rate and with SMAA and FSR off.

## [0.43.2] - 2026-11-21

### Fixed
- **v0.43.1's quicker comparisons are off again**: a player saw a fault when picking items up that started with that version. Vertex runs and textures are compared whole once a frame, and runs again after any lock, as before it (`QILIN_QUICK_COMPARE=1` turns the quick looks and the per-buffer lock counts back on, to find what they miss). The fight's saving goes with them, but for the pixel shader key's.

## [0.43.1] - 2026-11-21

### Changed
- **A fight costs the game thread a seventh less**: measured on a GTX 1080 Ti PC, the first fight ran at 70-80 frames a second where the story's pages hold 144, the time going to the processor, not the graphics card. An eighth of it was comparing memory: every vertex run and texture a frame draws was compared whole with its copy once a frame (12 MB of vertices a frame in the fight), and again after any vertex buffer lock anywhere. Now:
  - a vertex buffer lock has only the runs in that buffer compared again (locks are counted per buffer), and a texture or surface lock only that texture;
  - memory that hasn't changed for 60 frames is compared whole after a lock of its resource and one frame in sixteen, and otherwise by eight words spread over it, which a scene loaded over the same memory fails at once. A change the game makes without a lock, to memory still for that long, that misses all eight words, would show up to fifteen frames late; `QILIN_CHECK_SETTLED=1` compares whole as well and reports any such, and finds none through the story and the first fight;
  - the pixel shader's key is the one before's when the combiner setup is the same as the draw before's (it was hashed a byte at a time for every draw).

  On that PC the same scripted fight then averaged 7 to 7.5 ms a frame where it had averaged 12 to 15, with stretches at 10 to 14 ms still (the busiest moments: the game's own code is 44% of the thread there).
- **The disc's read into memory stands aside for the game**: on the hard disk it was measured on (2.7 GB of disc files in 60 s), the game's own reads in that first minute waited behind it, 57 and 156 ms in two frames. It now reads a quarter megabyte at a time and none while the game is reading or has read in the last 50 ms.
- The long-frame log's file time includes writes (a save being made, the sound bank copied to the hard disk's cache).

## [0.43.0] - 2026-11-21

### Added
- **A sound device setting** (the F1 menu's Game page, `device` under `[sound]`): the playback device by name, from the next start. Left at the system's default, the game follows whatever Windows makes the default while it runs, which a streaming app, a headset or a monitor can take over (on the PC this was looked at on, the default at the game's start was the monitor's speakers, with a USB interface, a VR headset and a streaming app's device beside it). The log says which device was opened and whether it was the default or the one in the settings.
- **The disc read into memory as the game starts**, in the background: the game reads its data on the thread that draws, 128 KB at a time, and on a hard disk a read that has to seek took 15-22 ms, three dropped frames at 144 Hz each time a scene's data came in. After the first seconds the reads come from the system's file cache. A read over 3 ms is logged with its file, offset and time (the first 300).

### Changed
- **The game's video decoder (Bink) runs three times as fast**: its colour conversion is MMX code, which lifted code ran one 16-bit lane at a time with each register loaded from and stored to memory around every operation. MMX registers are now locals of the lifted function, as the others are, and each MMX operation is the host's own vector instruction for it (SSE2 on x86-64, NEON's 64-bit vectors on ARM64; the lane-by-lane versions stay as the definition, and where neither exists). During a video the decoder took half of the game thread's time and now takes a quarter (measured on the software renderer's machine: the conversion itself is 6.5 times as fast). It runs for the logos and through the story's pages, where a slow video frame was a dropped display frame at a high refresh rate. The 25 functions that use MMX pass the differential test against the original code, and the vector operations are checked against their definitions on x86-64 and on ARM64 (emulated). The lifted code is recompiled the first time this version is started.
- **Memory the game hands back is kept for it**: the game's heap decommits and commits megabytes as scenes change, and each page handed back to the system came back as a fresh one, with a fault and a zeroing as the game first touched it, in the frame that loads the scene (50 ms of one, measured). Up to 64 MB of decommitted pages now stay with the process, inaccessible until committed again (a stray access still faults) and cleared then as before.
- **Textures' memory comes out of shared blocks** (16 MB each, first fit) rather than one allocation from the driver per texture, which took most of the 0.3-0.4 ms a new texture cost on Windows: a scene brings in dozens in one frame (35 in 14 ms as the first fight began).
- **A capture holds the game's time step**: its frames take far longer than the game's (each is read back and written out), so the game moved a twelfth of a second between them and the capture didn't show what it draws at the player's frame rate. The step the game had before the capture is now kept through it.
- **A test run uses a hard disk of its own** (`selftest-disk` in the settings folder, emptied each time), so it starts a new game the same way every time and the player's saves aren't touched.
- A disc file's size is asked of the system once, not at every read.
- The long-frame log leaves out frames over 50 ms on a machine where that's the usual.

## [0.42.2] - 2026-11-21

### Fixed
- **A swapchain semaphore used again too soon** (with vsync and low latency): the window's next image is taken early with a semaphore, and when something flushed the frame in between (a capture, a frame-buffer lock), the image was presented from the other of the two submissions in flight, so the semaphore could be used for the next acquire while its wait was still queued, which Vulkan forbids (the validation layer's `VUID-vkAcquireNextImageKHR-semaphore-01779`; what a driver does then is its own business). Acquire semaphores are now their own pool, each used again only when the submission that waited on it is done. A scripted fight under the validation layer reports nothing, at the default settings and at 21:9, 2×, SMAA with vsync off.

### Changed
- **The repository is now Qilin1066/GBTGhoulies--QilinRecomp** (renamed by the owner, as were the sister projects: ApbArcade--QilinRecomp, PunchOutWii--QilinRecomp, and Beat the Beat's, now RhythmHeavenFever--QilinRecomp; GitHub redirects the old names). Links, docs and the download's name (`GBTGhoulies--QilinRecomp-<version>-windows-x64.zip`, as Punch-Out's follows its repository) follow; the settings folder is unchanged.

## [0.42.1] - 2026-11-21

### Added
- **A scripted test run**: a `selftest.txt` in the settings folder is played when the game starts (keys held at given times, captures, quit), once: the file is renamed `selftest.ran`. With it a build can be tried on a player's own graphics card without them playing; the log and the captures say what happened.

### Changed
- **Captures are a tenth the size**: every draw of the first frame, and of the rest only those that draw into a texture, sample one, or have a depth bias (the shadows and effects), each with its details and the vertex program's first constants.

## [0.42.0] - 2026-11-21

### Added
- **F9 captures the picture for a report**: the next 12 frames as images, every draw in them with its state, combiners and first vertices, and what each render target a draw samples holds, packed into one file in the settings folder's `captures` folder (the game shows where). A picture fault that only shows on one graphics card can then be looked at from here. The download's README says so.
- **Dropped frames logged**: the long-frame log now also has frames over 10 ms that took two and a half times the usual (a dropped frame at a high refresh rate; at most 40 a second), and each line says how long the game spent reading files.
- **The sound log** runs five minutes and says how many frames the sound device took and how many were dropped because it wasn't taking them, and how many streams are held.
- `QILIN_NO_DRAW=1` (nothing drawn, so a slow machine reaches a fast one's frame rates) and `QILIN_CHECK_SETTLED=1` (reports a vertex buffer the game changed without a lock) for testing.

### Fixed
- **`FlushEx` on a stream that isn't playing does nothing**, as the original (`0x1CA751`). Since v0.40.2 it held such a stream (flag 4), which then played nothing until XACT flushed it; one it didn't flush stayed silent.
- **A refused sound or language setting was kept**: `channels = 4` (or `language = 2`) in the settings file was reported as unreadable, but the value had already been stored, so the game ran with it. A refused value now leaves the setting as it was. (Found in the BarbieWildHorseRescue port, which shares the settings code.)
- **The coverage test checked nothing**: it counted unknown bytes only in lifted regions, and the synthetic test image's code section lies outside the game's regions, so it was never counted. It now counts every byte there and expects exactly the one known gap (two hand-described functions nothing calls).
- **Every controller works the F1 menu**, not only the first one SDL lists (which can be a virtual pad or a wheel's base): Dear ImGui's SDL3 backend is set to read them all, as APB's menu now does.

## [0.41.3] - 2026-11-21

### Added
- **A sound log** in `run.log`: for the first two minutes, every 10 seconds, how many voices are playing, how loud the mix was, and how much is queued for the sound device (and its rate trim); and sound devices added, removed or changing format at any time. A report of sound stopping then says whether the game stopped making it or the device stopped taking it.

### Changed
- **Licence: GPL-3.0** (`LICENSE`), as in all the QilinRecomp projects, in place of MIT: anyone may use, share, change and sell it, but whatever they distribute that is built from it must come with its full source under the same licence. Earlier versions stay under MIT.

## [0.41.2] - 2026-11-21

### Added
- **Long frames logged**: each frame that takes over 50 ms is written to the log (`run.log` in the player kit), with where its time went: the game's own work, and within it the pipelines the GPU's compiler had to make for draws and the textures made or written, and presenting. A stutter report then says what the stutter was. (It replaces `QILIN_FPS`'s list of long frames.)

## [0.41.1] - 2026-11-21

### Changed
- **Less work on the game's thread each frame**: a vertex buffer that hasn't changed for 60 frames is compared with its copy once a frame (and again after the game locks a buffer), not at every draw: the game draws the floor once more for each character's shadow, and the comparisons were 30 MB a frame in a fight (memcmp from 15% of the thread's time to 9%, on lavapipe). Three per-draw allocations are gone too (the converted index list's buffer was dropped by every draw that didn't need converting, the vertex program's words and the push buffer's vertices were new each time).

## [0.41.0] - 2026-11-21

### Fixed
- **Shadows flickering in and out**, and dying imps' shadows flickering: the game draws each shadow as the floor drawn again, by another vertex program, where its depth meets the floor's within a small bias. Three things let the two depths drift apart by more than that bias, in patches that came and went as the camera moved: the GPU's own order for dot products, its own precision for the perspective divide's reciprocal (Vulkan allows 2.5 ULP), and the bias's slope part, which is per pixel and so shrank at higher render resolutions (a third of the console's at 3×). Dot products now add up in a fixed order, the reciprocal is refined to within about one ULP, and the slope factor scales with the render resolution.
- **Stutter when a fight starts or a new scene comes in** (page turns), from shaders compiled the first time they're needed: see the pipeline library below. Guest RAM and the vertex buffer memory are also touched once at start, not page by page as a new scene's data first goes in.
- **The macOS (Apple Silicon) build failed** in `fsr_constants.cpp`: FSR 1's `ffx_a.h` calls `labs` unqualified, which macOS's libc++ doesn't declare through `<cmath>`. Include the C headers that declare it. `ffx_a.h` stays unmodified.

### Added
- **Pipeline library**: `pipeline_library.bin` in the data folder records what each GPU pipeline was made from (its state, the game's vertex program and combiner setup), and at start a background thread makes them all again, so pipelines the game has used before are ready before it needs them, even after an update (which changes the shaders' translation, and so empties the driver's own cache). `QILIN_TRACE_PIPELINES=1` logs each pipeline a draw still had to make.
- `QILIN_FPS=1` also logs each frame that took over 50 ms.
- **Project licence: MIT** (`LICENSE`), as in the other QilinRecomp projects. The README's new Licence section lists what keeps its own licence (the vendored code and SDL3) and that the game is Microsoft's and Rare's.

### Changed
- **The settings menu is laid out as in the other QilinRecomp projects** (Punch-Out!!, Beat the Beat, APB): Close and Quit at the top right of every page (Quit was at the bottom of the Game page), the pages in the order Controls, Display, Game, the connected controllers listed on the Controls page, *Back to the defaults*, a line of the shortcut keys, sections headed Window, Picture and Graphics device, "Frame times (F3)", and an About section with the version and the settings file. The hint reads "F1 or Esc (controller: Back + Start): settings". No setting changed.

## [0.40.2] - 2026-11-20

### Fixed
- **Music that wouldn't stop**: tracks the game stopped (the pause music when you unpause, the menu's when you go back to the game) played on under the next, and each pause added another copy. XACT stops a track by releasing its fade and waiting for DirectSound to report the fade done; that report wasn't given, and the track was restarted with the next data XACT sent. Streams stopped this way now hold, report the fade done, and stop when XACT flushes them, as on the console. It happened at every frame rate.

### Added
- `QILIN_FIXED_STEP=seconds[,after]`: the game's time step fixed (from `after` seconds in), to try a high refresh rate's step on a slower machine; `QILIN_AUDIO_STATS=1`: the streams and buffers playing, once a second.

## [0.40.1] - 2026-11-20

### Added
- **Frame rate counter**: F3, or the Display page's "Frame rate counter" (`performance_overlay` in [display]), shows top left the frames a second, the 1% and 0.1% lows over the last 20 s, the worst frame, a graph of the last four seconds, the target rate and your display's refresh, vsync and latency, and the game's time step (as PunchOutWii-QilinRecomp's counter, whose frame-time tracker it shares). The settings hint mentions F3.

### Fixed
- **Pause menu text split apart** on wide pictures: the game draws a line of text in pieces, and the HUD re-anchoring (v0.39.0) moved each piece towards its own nearest edge ("Chapt  …  er 1, Scene 9: Bas  …  ement"). Pieces on one line, next to each other, now move as one.
- **The window opened small**: it was a whole multiple of the game's 480 lines at the picture's shape, which for 16:9 on a 1080p screen is 854×480. It now opens as large as fits nine tenths of the screen, at the picture's shape.

## [0.40.0] - 2026-11-20

### Added
- **The frame rate unlocked**: a Frame rate option on the Display page (`frame_rate` in [display]): 30 as the console, 60, your display's refresh rate (the default: 144 frames a second on a 144 Hz screen, if the computer keeps up), or unlimited. The game's time step comes from the clock, so it plays at the right speed at any rate.
- **Low latency** (on by default, `low_latency` in [display]): with vsync, at most one frame waits for the screen, and the game reads your controls just after each refresh, so what you press shows at the next one.
- `QILIN_FPS=1` logs the frame rate and the time step once a second.

### Fixed
- With the frame rate unlocked, the game stalled on the loading screen before the first fight: a screen transition's timer that lands on exactly zero (a step the console never takes) never finished. The transitions' updates are replaced natively with that case counted as finished; at 30 frames a second nothing changes.

## [0.39.1] - 2026-11-20

### Fixed
- **Green boxes when imps die**: the slime the game draws over a dying imp now has the imp's shape, not a box (lime, or dark early in the effect) around it, or, at its worst, a green film over the whole screen except the characters. The game shapes it with the stencil, from the depth of the imp it renders into a texture, which it reads back from that texture's depth surface as if it were a colour texture. The renderer kept that depth only on the GPU, and the memory still had a copied comic-page image attached from earlier in the game, so the effect read an old picture as depth: what it showed depended on that picture, which is why it came and went. Depth surfaces read as textures now give their depth and stencil as the console's memory holds them, memory that changes from a colour texture to a depth surface (or back) drops what it was, and a texture stage with no texture reads alpha 1, which this effect needs to write its stencil.

### Added
- `QILIN_TRACE_DETAIL=1` for the draw trace: each logged draw's stencil, alpha test, combiners and first vertices.

## [0.39.0] - 2026-11-20

### Added
- **SMAA anti-aliasing**: SMAA 1x (MIT, `third_party/smaa`) on the Display page and as `antialiasing = smaa` in [display]: jagged edges found and blended in three passes over the frame at the render resolution, before FSR and the CRT look. With a higher render resolution it's smoother still. Its licence is in the download's LICENSES.
- **The HUD at its own shape on wide pictures**: the game draws its HUD for a 640×480 frame and lets a widescreen TV stretch it; on any shape wider than 4:3 (16:10, 16:9, 21:9, 32:9) the heart and the count are now squeezed back to their proportions. The Display page's HUD option (`hud` in [display]) puts each part at the screen's edge it's nearest (the default), keeps the whole HUD in the middle 4:3 as on a 4:3 TV, or leaves it stretched as the game draws it. At 4:3 nothing changes. Menus, comic pages and captions already keep their shape (the game draws them in a 4:3 area of their own), and full-screen pictures (videos, fades) and the hearts floating over characters stay as they are.

## [0.38.0] - 2026-11-20

### Added
- **Render resolution**: the settings menu's Display page (and `resolution` in [display]) draws the game at Auto (the size the picture is shown at in the window, the default), or 1× (640×480, the original) to 4× (1920 lines). Its width follows the picture's shape, so wide pictures get the columns they're stretched across: 16:9 at 2× is 1920×960, 21:9 at 2× 2560×960. Every frame buffer and render target is drawn at the larger size while the game sees its own; shadows and the comic pages' textures get the detail too. It changes as soon as the menu closes, the pictures already drawn carried over.
- **AMD FSR 1**: FidelityFX Super Resolution 1 (MIT, `third_party/fsr1`) where the picture is shown larger than it's drawn (not at whole multiples), with a sharpness slider (0-100%, `fsr` and `sharpness` in [display]). Edge-aware upscaling, then sharpening, in two compute passes before the present pass, so the CRT look still applies over it. The shaders are AMD's, compiled once to SPIR-V and committed (`tools/gen/fsr_spirv.sh`); FSR's licence is in the download's LICENSES.

### Changed
- `QILIN_TRACE_DUMP` writes only the frames with a logged line, so a narrow `QILIN_TRACE_MATCH` over a long range keeps just the frames that matter.

## [0.37.0] - 2026-11-20

### Added
- **Any aspect ratio, 4:3 to 4:1**: the settings menu's Display page (and `aspect` in [display]) has Auto (your screen's shape, the default), 4:3 (the original), 16:10, 16:9, 21:9 (64:27) and 32:9, and any `W:H` can be written in `ghoulies.ini`. Wider than 4:3, the game's cameras see more at the sides with the same vertical view (Hor+): the game's own 16:9 camera format (the table at `0x42A460`) widened to the shape, so its cut scenes keep their 2.35:1 framing and its 4:3 comic pages are pillarboxed by the game, as at 16:9. It changes as soon as the menu closes, with the next frame the game draws; Auto follows the screen the window is on, and the window opens at the shape. The HUD is still stretched across the frame (re-anchoring it comes with higher render resolutions).
- **A draw trace** for finding rendering bugs: `QILIN_TRACE_DRAWS=N[,M]` logs every clear, draw and copy of those frames with their state, `QILIN_TRACE_MATCH` filters the lines, and `QILIN_TRACE_DUMP` writes the frames and the render targets the logged draws sample (`docs/graphics.md`).

### Fixed
- **Shadows on real GPUs**: the floor shadows are drawn by redrawing the floor with another vertex program at a ZBias of 4, so they only show where the two programs agree on the floor's depth, as the Xbox's always do. GPU shader compilers could fuse and reorder each program's arithmetic differently, putting the shadow pass behind the floor in patches: shadows flickering while characters move and missing when they stand still. Every vertex program now computes exactly as written (`NoContraction`) with an invariant position, so the two passes agree. (Mesa's software renderer, used for testing here, computed both the same way and showed the shadows correctly.)
- **Swapchain synchronisation**: the frame's first use of the image the display hands over now waits for it at the stage it's used (colour output), and the hand-back to the display waits for the image's last layout change; Vulkan's synchronisation validation now reports nothing over the intro and the first fight.

### Changed
- **The project is renamed GBTGhoulies-QilinRecomp** (it was GBTG-Qilincomp), to match the GitHub repository, now [Qilin1066/GBTGhoulies-QilinRecomp](https://github.com/Qilin1066/GBTGhoulies-QilinRecomp), and its sister projects ApbArcade-QilinRecomp, BeatTheBeat-QilinRecomp and PunchOutWii-QilinRecomp. The CMake project, the README and docs, the menu and settings-file text ("Grabbed by the Ghoulies QilinRecomp"), the build scripts and the workflow use the new name, and the Windows download is now `GBTGhoulies-QilinRecomp-<version>-windows-x64.zip`, unpacking to a `GBTGhoulies-QilinRecomp` folder. The tools (`qilin`, `qilin_run`), the `QILIN_*` options and where the settings and saves are kept (`qilin/ghoulies` in the user's data folder) are unchanged, so nothing saved is lost. A new download folder asks for the disc folder once more the first time.

## [0.36.0] - 2026-11-19

### Added
- **A settings menu** (Dear ImGui, as the APB and Punch-Out recomps have): F1 or Esc, or Back and Start together on a controller, open it, and the game pauses under it (its clock and the sound's stop, so nothing jumps when it closes). A hint names the keys for the first ten seconds. Display: full screen; whole multiples, fit or fill the window; smooth or sharp pixels; a CRT television look (scanlines and phosphor stripes, adjustable); vsync; anisotropic texture filtering (an enhancement: up to 16x where the GPU has it). Controls: rumble, and every keyboard key, set by pressing it. Game: volume, stereo or 5.1, the game's language (English, German, French, Spanish, Italian), widescreen, quit.
- **Widescreen**: the console's 16:9 setting, which the game honours (it draws its 3D for a 16:9 TV, squeezed into its frame, and pillarboxes its 4:3 comic pages itself), on by default; the window shows the frame at 16:9. Off: 4:3, as before.
- **`ghoulies.ini`** in the data folder holds the settings, written with comments the first time the game runs ([display], [controls], [sound], [console]); a line that doesn't read is named in the log and left at its default.

### Fixed
- **Shadows**: the game draws every character's shadow into a tile of one 256×256 texture and clears each tile through its viewport. `Clear` now clears within the viewport, as the original (`0x176970`) does (each rectangle clipped to it, or the viewport itself with none); it cleared the whole texture, so each shadow wiped out the others, shadows flickered as characters moved, and the last thing drawn into a tile (a dead imp, an effect) stayed on the floor.

## [0.35.0] - 2026-11-19

### Added
- **A Windows download that needs nothing installed**, as the APB and Punch-Out recomps have: `Ghoulies-QilinComp-<version>-windows-x64.zip`, built by `.github/workflows/player-kit.yml` on every push. Unpack it and double-click `Play Ghoulies.bat`: the first time it asks for the extracted disc folder (the one holding `default.xbe`), checks it's the supported build (the USA release, MS-083), lifts `default.xbe` and compiles it with the bundled LLVM-MinGW against the prebuilt runtime (`libghoulies_kit.a`), then starts the game; after that it starts at once. The game's messages go to `run.log` beside it. No game data, and nothing made from it, is in the download (`tools/player-kit/`).
- **From the source, double-click**: `Play Ghoulies.bat` and `Update Ghoulies.bat` in the project's folder build (and update) the game through `tools/build-ghoulies.ps1` with Visual Studio's CMake and Git, asking for the disc folder once; the game's messages go to `build-game\run.log`.
- The runtime builds with Clang for Windows (MinGW) with warnings as errors.

### Changed
- `qilin lift` leaves files whose text is unchanged alone, so a build after an update recompiles only what changed, and removes chunks an earlier, bigger lift left in the folder.

### Removed
- Two unused things Clang flagged: a voice's HRTF energy (computed, never read) and the semaphore limit constant (the game imports no semaphore calls).

## [0.34.0] - 2026-11-19

### Added
- **Windows: controllers SDL doesn't list are read through Windows' own XInput.** A tester's Xbox controller was never seen by SDL (the log said no controllers were connected) while the keyboard worked. When SDL has no gamepad open, the runtime reads XInput's four slots directly, with rumble; the log names a controller found that way, and says whether XInput sees one when SDL doesn't.
- **The vertex arena**: vertex streams that don't change between frames are converted once and kept in GPU-visible memory, compared with the guest's bytes at each draw instead of converted and copied again. Attributes that are the same for every vertex are sent once a draw. In play, 100 MB a frame through the vertex ring became 4 MB, and the game's thread went from 43% of a core to 25% (lavapipe). `QILIN_NO_VERTEX_CACHE=1` turns it off.
- `-DQILIN_SANITIZE=address,undefined` (or `thread`) builds the runtime's own code with sanitizers. Six minutes of intro, menus and play under AddressSanitizer and UndefinedBehaviorSanitizer report nothing in the runtime; ThreadSanitizer reports only races inside Mesa's software Vulkan driver.

### Fixed
- **Primitive conversion and empty draws allocate nothing**: quads, fans, loops and polygons are converted into a buffer kept from the draw before, and a draw with no vertices hands its buffers back.
- The DXT test read past the end of its DXT1 blocks (found by AddressSanitizer).

## [0.33.5] - 2026-11-19

### Fixed
- **Sound stopped after the intro**: music and effects went silent about a minute in and stayed silent through the menus and play; only the videos' sound was heard. XACT's sound sources are DirectSound submix buffers, and `GetStatus` reported a submix buffer as always playing. The game reuses a pool of 48 sources as they come free, and none ever did, so the 49th sound and every one after it was never played. A submix buffer's status is now its own Play and Stop, as the original's `GetStatus` has it.
- **Everything XACT plays was 6 dB too loud**: a voice's headroom (`SetHeadroom`, and DirectSound's default of 6 dB for a voice that isn't 3D) was stored and never applied. It comes off the volume now, as the original programs it. The clipping v0.33.1 limited was this: the same stretch of play now peaks at 0.65 of full scale.
- **Guest memory no longer leaks a page for every sound**: DirectSound object headers come from 64-byte slots that are reused when the object is released. Before, each buffer and stream took a 4 KB page of the console's 64 MB that was never returned.

## [0.33.4] - 2026-11-19

### Fixed
- **Shadows no longer flicker into the floor**: `D3DRS_ZBIAS` reaches the GPU as the original's `SetRenderState_ZBias` gives it (a polygon offset of factor −ZBias/4 and units −ZBias), as Vulkan's depth bias. The game draws its projected character shadows with a bias of 4 and an equal depth test against the floor they lie on; without the offset they z-fought it.
- **Wide lines**: `D3DRS_LINEWIDTH` (the game sets 14) is the lines' width, as `SetRenderState_LineWidth` gives the GPU, where the device has Vulkan's `wideLines`; elsewhere lines stay a pixel wide and the runtime says so once.

### Changed
- Audited every render state and texture-stage state the draw path doesn't read, through the intro, the menus and play: apart from these two, the game leaves them at D3D's defaults (the multisample modes, which only set the console's supersampling, aside).

## [0.33.3] - 2026-11-19

### Fixed
- **Page turns and the pause screen no longer stall**: `CopyRects` from a frame buffer into a one-level texture (the screen a page turns from, copied every frame of the turn) is an image copy on the GPU into the texture's renderer image, sampled from there. Before, each copy waited for the GPU to finish, read the 640×480 frame back and wrote it into guest memory pixel by pixel, every frame. A run through the title screen's page turn now reads nothing back. A CPU lock of such a texture hands its texels back to guest memory first.

## [0.33.2] - 2026-11-19

### Fixed
- **Controllers connected at start-up** are opened at once, from SDL's list, instead of only when SDL's connection event arrives; a controller SDL reports first as a joystick is taken when it's a gamepad. The runtime names every controller it sees, and says when one has no gamepad mapping (so it can't be used) or none is connected.
- **One voice can no longer silence the whole mix**: the voice filter is unstable at the top of its range with heavy damping (it grows without bound in about 30 ms), so its state is held to ±16, and a non-finite sample in a mix bin becomes silence instead of spreading through the mix and the reverb.

### Changed
- The MSVC build of `qilin_run` gets `/bigobj`, the project's conformance switches, and `/MP` under Visual Studio's generator; the test programs' MSVC warnings are gone.

## [0.33.1] - 2026-11-19

### Fixed
- **Clipping in stereo**: the mix bins saturate at 24 bits where the console's do, and the stereo fold (the centre and back bins into the front pair, which is ours) goes through a look-ahead peak limiter that changes nothing below full scale. Samples at full scale in a 280-second recording: 569 clipped before, 47 held at full scale after. The game's own mix passes full scale at loud moments, as it does on the console.
- **The interaural delay goes to the ear its sign names** (positive the left), as DirectSound's lookup makes it, instead of to the ear with the quieter filter; in five minutes of play the two agreed in all 7.96 million blocks.

### Changed
- Settled, from the XBE: an Xbox ADPCM block is 64 samples (`XAudioCreateAdpcmFormat` writes `wSamplesPerBlock` 64), as the runtime has it. The voice filter's step order (low, high, band) is the one the hardware measurements were checked against.

## [0.33.0] - 2026-11-19
The voice processor as measured on a retail console (raddad772's measurements, xemu pull request 3105) wherever the engine has the same stage.

### Added
- **The parametric EQ** (filter modes 2 and 3), as the hardware runs it: the state-variable filter as a peaking EQ, y = x + G·q·band, from FCB (FCA on 3D voices; channel 0 FCA, 1 FCB on stereo ones).
- **A 3D voice's I3DL2 filters**: two one-pole low-passes, the direct path (routes 0-4 and 6) and the room path (routes 5 and 7, the reverb send), with the 3D data's filter coefficients (DS3DVOICEDATA bit 7), until now ignored.
- **Gain ramps**: a route's gain moves over 32 samples when it changes, and a voice fades in over its first 32, as the hardware does; no more steps in the signal when a volume changes.

### Changed
- **HRTF taps are the hardware's minifloats** (sign, 3-bit exponent, 4-bit mantissa; 0x40 is 1/16, 0x7F 31/32), applied as written, instead of two's complement × 1/512 (a scale chosen by ear). 3D sounds are about 8 dB quieter in play. The ears go to routes 0-1 (left) and 2-3 (right), as the hardware routes them.
- **The DLS2 low-pass is the hardware's state-variable filter**: frequency 2^(FC/4096) to a 1024th of an octave, damping FC1/32768, each step rounded to 1/16 of a 24-bit sample. Where DirectSound puts each coefficient was read from its `SetFilter` (FCA = coefficients 1:0, FCB = 3:2, Q in MISC 20:18).
- **Resampling is 8-point Lagrange** with weights rounded to 1/65536 and a 16.16 cursor, instead of linear interpolation: less dulling up to 12 kHz, less aliasing near 24 kHz.
- **Volumes through the hardware's attenuation curve** (straight lines between whole decibels; 48-63 dB a straight line to silence).

## [0.32.0] - 2026-11-19
DXT textures go to the GPU as they are; textures that change are rewritten in place.

### Added
- **DXT1, DXT3 and DXT5 sampled as BC1-3** where the GPU has them (`textureCompressionBC` with filtering): the guest's blocks are uploaded as they are, a quarter or an eighth of the memory, with no decoding on the game's thread. Other GPUs (the Raspberry Pi's) and volume textures decode as before; `QILIN_NO_BC=1` forces that. The renderer test draws each format both ways: within 2 levels of the decoder.
- `Renderer::update_texture`: new texels for a texture into its existing image.

### Changed
- **A texture whose texels change is rewritten in its image** instead of a new image being made and the old destroyed (the attract sequence re-uploads about 720 MB of video frames in 90 seconds). Texel uploads go through the vertex ring instead of a buffer and memory allocation each.

## [0.31.0] - 2026-11-19
A draw costs the game's thread a quarter of what it did: 113 µs to 25 µs, measured on the attract sequence.

### Changed
- **A render target's memory is hashed once a frame, and after a lock, a destroy or a `CopyRects`**, instead of at every draw into it and every draw that samples it. D3D lets the CPU at a resource through `Lock2DSurface` and `D3D_DestroyResource`, both of which reach `D3D_BlockOnResource`, which now marks memory as possibly changed; the once-a-frame check catches writes without a lock, as it does for textures. Hashing a 640×480 target (1.2 MB) at every draw was 46 µs of a draw's 113.
- **Textures are compared byte for byte with a copy of their texels** once a frame, instead of hashed: exact (no hash collision can hide a change) and faster (11 µs a draw to 6 µs). The hash that remains is four lanes wide.
- **The renderer sets only state that changed** since the last draw in the command buffer, and binds the vertex attributes in one call (16 µs a draw to 10 µs).
- **Vertices are converted a run at a time**, read in place after one bounds check, into buffers reused from the draw before.

### Added
- **A pipeline cache on disk**: `vulkan_pipelines.cache` in the data directory, outside the hard disk's partitions; loaded when its header names this GPU and driver, saved after new pipelines settle and at the end.

## [0.30.2] - 2026-11-19
Speed and picture quality; a 25-minute play run with nothing stopping.

### Changed
- **Descriptor sets are reused within a submission**: a draw with the same textures and samplers as an earlier one takes its set (the uniforms are dynamic offsets) instead of allocating and writing a new one. Profiling showed per-draw allocation as a cost on the game's thread (on lavapipe it maps memory).
- **Sharp bilinear scaling** in the present pass: each window pixel samples the frame at its own position pulled towards the nearest texel centre, so texels stay solid blocks and only the pixels across a texel edge blend. At whole-number scales it is nearest-neighbour; at others no texel is a pixel wider than its neighbours, and nothing is blurred. Before, the frame was stretched with plain bilinear filtering.

### Fixed
- The differential test called it a stack imbalance when random arguments made the original and the lifted code overwrite their return address alike (a count past a local buffer's end, in WMADEC's `0x1EE165`): the original faults fetching there and the lifted code's caller would trap at its return check, so both fault. It now reports the full message with both sides' `esp` and `ebp` otherwise. WMADEC: 132 functions, 104 exercised, 0 mismatches.

## [0.30.1] - 2026-11-19
Fixes for what lifted code could reach and stop at; a fifteen-minute run explores the mansion's upper floor with nothing stopping.

### Fixed
- **`CopyRects` with a texture the GPU drew into**, which stopped the runtime ten minutes into play: the texture comes back to guest memory first (read back, written into its swizzled or linear texels), so the copy reads and writes what the console's memory would hold.
- **A render target's image starts from the texture's memory**, and takes what the CPU wrote since the GPU last drew; before, a new one started black, as the console's never does.
- **Jumps into the middle of a function** (nine shared exits in the C runtime's file functions, `call __SEH_epilog; ret` after a split-off `__finally` block) are lifted as functions of their own from there; they were stubs that would have stopped the runtime.
- `D3DDevice_Release` (the device's count, as the original; the last reference, only at shutdown, stops the runtime) and `D3DResource_IsBusy` (busy while the device holds the resource, as the original), both called by lifted code and stubs until now. D3D's recorded-push-buffer texture helper (`0x176E00`) is lifted.
- Reading back a render target of another size than the frame (the read-back buffer grows to the largest image); a render target keeps the layout it's sampled in after a read or write.
- The differential test's harness links again (it lacked the scheduler's preemption hook). WMADEC under it: 132 functions, 106 exercised with matching trials; three mismatches in the batch run didn't recur when the functions were run on their own (200 trials each, 0 mismatches).

## [0.30.0] - 2026-11-19
The missing pieces of the console's sound and picture: threads, fog, every texture mode, 3D sound, reverb and 5.1.

### Added
- **Guest threads on host threads** (`host/sched.*`), with the Xbox's single processor: the kernel's priorities, 20 ms quanta and preemption at lifted code's backward branches (one atomic flag), events and mutants, waits on them and on semaphores, threads and timers (single, multiple, with timeouts), sleeps, suspend and resume, timers and DPCs on a clock thread, the kernel's pool. Each switch carries the KPCR's per-thread fields. Critical sections wait on their events.
- **The mixer on its own thread**, a few milliseconds behind the clock; DirectSound calls still catch it up first. Guest code never runs under its lock.
- **The GPU runs one submission behind the CPU**: two slots, each with its own command buffer, fence, descriptor pool, ring and acquire semaphore; read-backs wait for both.
- **Fog**: the NV2A's fog unit as the original's state flush sets it (linear, exp, exp2 from the render states and the image's constants), the factor per pixel; the fixed-function vertex fog coordinate (specular alpha, planar or radial); the final combiner with fog and the specular colour.
- **Every NV2A texture mode the hardware pairs**: bump mapping (BUMPENVMAP, BUMPENVMAP_LUM, with the bump matrix and luminance from D3D's table), the dependent reads, DOT_ST, DOT_STR_3D, DOT_STR_CUBE, the diffuse and specular reflections, DOT_ZW at stage 2, the HILO hemisphere mappings; the bump-map formats V8U8, L6V5U5 and R8B8.
- **Palettized (P8) textures**, through the stage's palette.
- **Points and point sprites**: the point size from `oPts`, `D3DRS_POINTSIZE`, or the fixed-function attenuation as `LazySetPointParams` sets the GPU; sprite coordinates for stages 0-2.
- **The gamma ramp on screen**: presenting is a pass through a shader that looks each channel up in the ramp.
- **CPU writes to frame buffers are shown**: a locked frame buffer is copied to guest memory and what the CPU changes goes back to the GPU's image; the disc-error screen appears.
- **The mix bins**: all 32, with the APU's 1/64 dB attenuation; **envelopes** (`SetEG`'s amplitude envelope; `StopEx` and `FlushEx` with the release); **the DLS2 filter**; **3D voices** as the original applies DirectSound's 3D voice data (bin volumes, Doppler pitch, the head-related filter from the XBE's own HRTF table, through its lifted lookup); **the I3DL2 reverb**, native, from `SetI3DL2Listener`'s parameters.
- **5.1 output** where the sound device has six channels (`--audio-channels 2|6`), with the console's audio setting reporting surround so the game pans to the back speakers.
- **WMA decoding lifted**: the XBE's WMADEC section, 132 functions; the lifter gained `xadd`, `psraw`/`psrad`, `paddd`, `psubw`/`psubd`/`psubsw`, the saturating packs, `pmaddwd`, `pshufw`, `cvtps2pi`/`cvttps2pi`/`cvtpi2ps`.
- DirectSound's `SetFrequency`, `GetCurrentPosition`, `Lock` and `Unlock`.
- Tests: every texture mode with every dot mapping as valid SPIR-V, point sprites with fog, the envelope, the DLS2 filter, 3D voices, the reverb, the new MMX helpers.

### Fixed
- **Submix voices play from their creation**: XACT never calls `Play` on its submixes, so the game's 3D sounds (most of its effects in play) were silent.
- A voice feeding a submix still feeds its own mix bins, its effect sends.
- A stream packet that has completed frees its place in the stream at once, before its completion is reported.

## [0.29.0] - 2026-11-19
Chapter 1's first fight can be won: Baines congratulates Cooper on battling unarmed.

### Added
- **Texture targets with their own depth surface**: a D24S8 surface other than the device's gets a renderer depth buffer of its own; a depth buffer larger than the target is accepted, as D3D allows.
- **Depth written from a texture** (`texm3x2depth`): texture modes DOTPRODUCT and DOT_ZW, with the ZERO_TO_ONE, signed and HILO_1 dot mappings; the fragment shader writes the depth.
- Unsupported combiner settings are reported with the texture mode, dot mapping, input textures and the bound textures' formats.

## [0.28.0] - 2026-11-19
The game plays: Chapter 1's first fight in the mansion hall, Cooper against the imps, his health going down, the page turn when he's beaten and the level again.

### Added
- **`D3DDevice_SetModelView`**: the title's own model-view, inverse and composite, as the original keeps and pushes them; the fixed-function pipeline draws with that composite (to the screen already, as D3D's own) while D3D's flag for it is on.
- **`D3DDevice_DrawVerticesUP`**: vertices from the caller's memory, each attribute at its slot's offset, after the dirty-flag changes the original's flush for it makes.
- **Vertices without colours** in the fixed-function pipeline: `SetVertexShader` sets the GPU's attribute registers for the colours an FVF lacks as the original pushes them (diffuse white, specular zero), and draws read them.

## [0.27.0] - 2026-11-19
Chapter 1's story plays through to the mansion's door.

### Added
- **Pre-transformed (XYZRHW) vertices** through the original's own passthrough program: one of three NV2A programs in its image, by the fog table mode, with the scale and offset constants its state flush loads (`docs/graphics.md`).
- **Running out of memory is said on the console** (what was asked for and what's in use): the kernel's allocators fail as on the Xbox, and titles that never run out there may not check.

### Fixed
- **Virtual memory has its own address space**, above RAM to `0x7FFF0000`, as on the Xbox: a reservation costs no RAM and only committed pages count against it. Since v0.12.0 reservations took RAM's addresses, so the heap's uncommitted reservations fragmented RAM, an allocation the console makes failed, and the story's image loader inflated a picture through a null buffer over the game's code (`docs/runtime.md`). Host pages under uncommitted virtual memory are inaccessible, so a stray access faults as it would on the console.
- The fixed-function pixel pipeline stops the runtime when fog is on, which it doesn't apply yet, rather than drawing without it.

## [0.26.0] - 2026-11-18
The whole attract sequence draws: the desk, the Rare and Microsoft books, the title page and the comic-strip pages with their 3D scenes.

### Added
- **Rendering into textures:** draws and clears into a texture's surface go to a renderer image for it, with the device's depth buffer when the game pairs them; textures whose texels the GPU drew are sampled from that image, with nothing read back. A CPU write to the texture's memory hands it back to the guest's texels. Clean under the validation layer.

### Fixed
- **Culling:** `D3DCULL_CW` culls triangles clockwise on screen, and `D3DCULL_CCW` counter-clockwise ones. Since v0.22.0 it was the other way round: the attract sequence's pages read mirrored and the desk behind the books was culled away.

## [0.25.0] - 2026-11-18
The game makes sound: its music, effects and menu sounds play through the speakers.

### Added
- **Sound output through SDL3** (`platform/audio_out.*`): the mixer's 48 kHz output to the default playback device. A 60 ms cushion keeps the device fed between catch-ups, held there by trimming the playback rate (at most 0.5%) against clock drift. `--mute` plays nothing.
- **DirectSound streams**, which XACT plays its wave banks through: `CreateSoundStream` and the stream's methods, reached through the original's vtable (`Process`, `GetStatus`, `Discontinuity`, `Flush`, `FlushEx`, `Pause`, `SetFormat`, the setters). Voices gain a packet queue: packets play as one signal, starve and resume, stop after a discontinuity. Finished packets are reported as the console's DPC reports them (status, size, event, callback), only below DISPATCH_LEVEL. `GetStatus`, `Pause` and `FlushEx` follow the original's code.
- **`GetVoiceProperties`** for streams and buffers, with each mix bin's volume as the original reads it back from the APU (bin volume plus voice volume less headroom, in the hardware's 1/64 dB steps).
- **The window and sound keep going while the game waits** without swapping (its busy loops call `QueryPerformanceCounter`), so the disc-error screen's loop no longer freezes the window.
- Tests: streams (packets back to back, starvation, discontinuity, flush).

## [0.24.0] - 2026-11-18
The game takes input: past "Press START" to its save-slot menu, its on-screen keyboard and a signed save.

### Added
- **Controllers through SDL3** (`platform/input.*`, `host/xinput.cpp`, `docs/input.md`): XInput's ports over SDL's gamepads (any controller SDL knows, USB or Bluetooth), mapped onto the Xbox controller's layout (Black and White on the shoulder buttons); `XGetDevices`, `XGetDeviceChanges`, `XInputOpen`, `XInputClose`, `XInputGetState`, `XInputSetState` (rumble). Controllers take the lowest free port and keep it. The keyboard is controller 1, merged with the controller there or on its own.
- **`D3DDevice_CopyRects`:** the game copies its frame into textures (a turning page shows the screen it turns from). A frame buffer is read back from the GPU; the destination is written in guest memory in its own layout.
- **Immediate mode:** `Begin`, `End` and `SetVertexData2f`, `4f` and `Color`, as the GPU's attribute registers: a vertex at each position write, drawn at `End`. A register written outside `Begin`/`End` is the constant value of that attribute for later draws without it, as on the NV2A.
- **The fixed-function vertex pipeline as a generated NV2A program** (World × View × Projection, colours and texture coordinates passed through), translated like the game's own programs; **the fixed-function pixel pipeline as register-combiner settings** (select, modulate, add). What isn't modelled of either stops the runtime with what it is.
- **The kernel's SHA-1 and HMAC** (`XcSHAInit`, `XcSHAUpdate`, `XcSHAFinal`, `XcHMAC`), which XAPI signs saves with. Tested against the FIPS 180 and RFC 2202 vectors.

## [0.23.0] - 2026-11-18
The game is shown in a window.

### Added
- **A window, through SDL3** (`recomp/runtime/platform/`): sized to the largest whole multiple of 640×480 that fits the main display, resizable, the picture scaled to fit with its shape kept (black bars where the window's shape differs). F11 or Alt+Enter switch fullscreen; closing the window stops the runtime. Events are handled at each `Swap`, on the game's own thread.
- **Presenting in the renderer:** a swapchain made again when the window changes size or the driver says it's out of date, MAILBOX where the GPU has it and FIFO otherwise (the game paces itself, as on the console), nothing presented while minimised. The renderer still knows nothing of SDL: the window gives it the surface, the instance extensions and Vulkan's loader, so both use the same Vulkan library. Clean under the validation layer, resizes included.
- **`--headless`** runs without a window (frames are still drawn, for `--dump-frames`); **`--fullscreen`** starts fullscreen. Where there's no display, `qilin_run` says so and runs headless.
- **SDL3 in the build:** an installed SDL3 (3.2 or later) is used if CMake finds one; otherwise SDL 3.4.20 is downloaded (checked against its SHA-256) and built static, without the parts the runtime doesn't use. CI installs the Linux headers SDL's back ends need; the README lists them.

## [0.22.0] - 2026-11-18
The game draws. The attract sequence renders on Vulkan: the candle, the book opening, the "Press START" text and its effects.

### Added
- **A SPIR-V builder** (`gfx/spirv.*`): the renderer makes its shaders itself, with no shader compiler to build or ship.
- **NV2A vertex programs as SPIR-V** (`gfx/nv2a_vs.cpp`): every MAC and ILU operation, swizzles, negation, write masks, `a0.x`-relative constants, outputs clamped as the hardware does; screen space (what the program computes, D3D's viewport transform included) to clip space.
- **The register combiners as SPIR-V** (`gfx/nv2a_ps.cpp`): texture stages (PROJECT2D, PROJECT3D, CUBEMAP, PASSTHRU, CLIPPLANE), up to eight general combiner stages with every input and output mapping, dot products, muxes and blue-to-alpha, the final combiner, the alpha test. Other texture modes stop the runtime.
- **Textures** (`gfx/texture.*`): swizzled, linear and DXT1/3/5 formats, with mip levels, cube faces and volumes, decoded to RGBA8; cached by header and address and re-uploaded when their texels change.
- **The renderer draws:** pipelines (cached), dynamic depth, stencil, cull and scissor state, a ring buffer for each submission's vertices, indices and uniforms, samplers. Draws issue as the game makes them, in order with clears. Quads, fans, loops and polygons become indexed lists. Clean under the Vulkan validation layer.
- **Derived GPU state at draw time:** the viewport's screen-space scale and offset (as D3D computes them, read by the programs as c-38 and c-37), blend, depth, stencil, cull and colour-write state from D3D's render states, constants packed by the combiners.
- **Tests:** generated shaders checked with `spirv-val`'s rules (both validate), a draw through a generated vertex program and combiner read back, texture creation, swizzling.

### Fixed
- **`SetVertexShaderConstantNotInline(Fast)` take a count of dwords,** not registers: four times too much was read, filling later constants with whatever followed.
- **The device's initialisation sets its render target** with `SetRenderTarget`, as the original, so the multisample scale (from the multisample type's factors) and the viewport derived from it are set; `Swap` moves a back-buffer render target to the new back buffer.
- **Frame dumps are opaque,** as a TV shows them.

## [0.21.0] - 2026-11-18
Bink is lifted, and the game runs its attract sequence: about 1,100 frames in two minutes, loading movies and bundles from the disc as it goes. Its draws are still recorded, not drawn.

### Added
- **Bink lifted:** RAD's video codec and its pixel-format blitters (`0x1A59E0`–`0x1BABA0`). Its MMX probe is answered as the Xbox's Pentium III (it has MMX).
- **MMX arithmetic for Bink** (`movd`, adds, saturating subtracts, multiplies, logic, shifts, unpacks) and **`rdtsc`** (the runtime's 733 MHz counter) in the lifter.
- **Function discovery:** Bink's blitter tables in `BINKDATA`; immediate code pointers after a function's final `jmp`; the immediate-pointer round repeated until it finds nothing (DirectSound's full-HRTF table). The game's own code is unchanged.
- **DirectSound submixes** (`DSBCAPS_MIXIN`, `SetOutputBuffer`) in the audio engine, with a test.
- **DirectSound's 3D calculator lifted** (the maths XACT uses to position sounds), with the full-HRTF table and DirectSound's start-up initializers, which now run.
- **`D3DResource_Release` as the original:** a surface releases its texture, and a resource with no references left is destroyed by D3D's own `D3D_DestroyResource` (lifted), which frees it to the game's allocator; so is one the device drops last.
- **Missing disc files are named** once (`… isn't in the game folder`): a game folder copied without one shows up as the game's disc-error screen.

## [0.20.0] - 2026-11-18
The game gets through its first frames: shaders, streams, textures, constants, render targets and draws are in, and each frame's draws are recorded for the renderer (not drawn yet). The first frames are the attract sequence's loading; it stops next at a DirectSound submix buffer.

### Added
- **Shader and stream state, as the original:** `SetTexture`, `SetStreamSource` (lifted), `SetVertexShaderInput`, `SetPixelShader` (the definition's registers into `D3D__RenderState`), `SetPixelShaderConstant` (packed to colours and routed to the combiner constants the shader maps), `SetVertexShader`, `LoadVertexShader` and `SelectVertexShader` (the GPU's 136-slot program memory kept by the runtime), the four `SetVertexShaderConstant*`, `SetRenderStateNotInline`, `SetTextureStageStateNotInline` and the four `SetTextureState_*`, `SetScreenSpaceOffset`.
- **The device's default state:** `CreateDevice` now does what the original's initialisation does to guest-visible state: the fixed-function shader for `XYZRHW` then `XYZ`, identity transforms, the render- and texture-stage-state defaults (D3D's own routine at `0x179FE0`, lifted).
- **Vertex shader objects as the original builds them** (attribute slots from the declaration, the program and constant loads in push-buffer form), with D3D's own helpers, lifted, from the game's allocator. `SetVertexShader` and the draws read them.
- **`SetRenderTarget`:** internal references, the depth buffer's range and format bits, the anti-aliasing mode and the multisample scale and viewport, with D3D's helpers.
- **Draws:** `DrawVertices`, `DrawIndexedVertices`, and `BeginPush`/`EndPush` (the game's own GPU methods: `SET_BEGIN_END` and `INLINE_ARRAY`, decoded; any other method stops the runtime). Each draw consumes the dirty state as the original's state flush does and is recorded with a copy of the vertices it reads.
- **Fences:** `InsertFence` (the device's counter, as the original) and `BlockOnFence`.
- **A push-buffer sink:** D3D's internals that run lifted write their GPU methods into it; `MakeSpace` and `BeginStateBig` rewind it. Nothing reads it: the renderer works from D3D's state.
- Lifted helpers difftested: 0 mismatches (`0x17B080`'s jump table is unbounded on purpose; random formats outside the depth formats fault).

### Fixed
- **`CreateVertexShader` made a 16-byte placeholder object;** `SetVertexShader` and the draws read the attribute slots and flags of a real one.

## [0.19.0] - 2026-11-18
D3D state stays at API level (decided): the setters are rewritten natively. The game sets its viewport and render states and stops at its first `SetTexture`.

### Added
- **`D3DDevice_SetViewport`:** as the original, the viewport clipped to the render target into the device (`+0xED0`) and its dirty bit.
- **The 30 `D3DDevice_SetRenderState_X` functions:** each value into its slot of D3D's render-state table, with the dirty bits the original sets, from a table read off the originals.
- **`D3DDevice_GetProjectionViewportMatrix`** stops the runtime, named, until the derived matrix is reproduced (it was lifted, and would have read a matrix nothing computes).

## [0.18.0] - 2026-11-18
D3DX is lifted, and the first state setters are in. The game sets its transforms and stops at its first viewport.

### Added
- **D3DX lifted** (the `D3DX` section, 24 functions of matrix and vector maths): 2,376 difftest trials, 0 mismatches.
- **`D3DDevice_SetTransform`** (the matrix into the device and its dirty bits, as the original) and **`D3DDevice_SetRenderState_Simple`** (the GPU method and value kept; the D3D value is already in `D3D__RenderState`). **`D3DDevice_GetTransform`** lifted.
- **`graphics.md`: the open design question** for D3D state: native setters at API level, or lifting D3D's setters and reading the GPU commands they write.

## [0.17.0] - 2026-11-18
Vertex programs are decoded, and the game creates all its shaders. It stops at its first transform.

### Added
- **NV2A vertex programs** (`recomp/runtime/gfx/vsh.*`): decoding the microcode `CreateVertexShader` receives (MAC and ILU operations, operands with swizzles and negation, temporaries, inputs, constants with a0.x, output, temporary and constant writes) and disassembling it. The game's 24 shaders, assembled at start-up by the lifted `XGAssembleShader`, each match their source text once the assembler's own rewrites are allowed for; `qilin_gfx_tests` checks one, as the assembler produced it. `QILIN_DUMP_VSH=1` (or `2`, with raw words).
- **`D3DDevice_CreateVertexShader`:** keeps the program and its declaration; the handle is the object's address with bit 0 set, as the original's.
- **Lifted:** `D3DDevice_CreatePixelShader`, `D3DDevice_DeletePixelShader` and `D3D_AllocContiguousMemory` (allocation and copies over the game's allocator).

### Fixed
- **`qilin_gfx_tests`** reports failures of its GPU-free checks even where there's no Vulkan device to run the rest.

## [0.16.0] - 2026-11-18
Guest RAM is mapped at the Xbox kernel's windows, D3D's resource code is lifted, and the game creates its textures. It stops at its first vertex shader.

### Added
- **Guest RAM at three addresses** (`recomp/runtime/host/guest_ram.cpp`): one shared-memory object mapped at 0, `0x80000000` and `0xF0000000` in a 4 GB host reservation, as the kernel maps physical memory. D3D's locks hand out addresses in those windows and the game writes vertices and pixels through them. Linux `memfd`, macOS `shm_open`, Windows placeholder views (`MapViewOfFile3`, Windows 10 1803+). The checked build accepts the two windows and still stops on anything else outside RAM. A host test checks the views share pages on every CI platform.
- **D3D's resource code lifted** (18 functions, `kLiftedD3d`): creating textures, surfaces and vertex buffers, surface levels, descriptions, locks. Native: `D3D_BlockOnResource` (no GPU holds guest memory) and `D3DVertexBuffer_Lock2`. The device fields the lifted code reads are kept current in the original layout.
- **Function discovery:** an immediate pointer right after a `ret n` of a function already found is an entry. Six callbacks found, including XAPI's thread start routine and XACT's DPC routine; game code unchanged; 594 difftest trials, 0 mismatches.
- **`audio.md`: the surround plan** (5.1 and 7.1 output from the engine's six speaker bins, with the game told the console is set to surround).

### Fixed
- **Multisampling:** `0x11` is `D3DMULTISAMPLE_NONE` on the Xbox; the game asks for none, and the runtime no longer says it's unmodelled. Other types now stop the runtime.
- **Frame buffers have guest memory** behind them, as the original's do, so a CPU lock (the disc-error screen) writes RAM and not address 0.

## [0.15.0] - 2026-11-18
Audio starts. XACT, the audio engine, is lifted; DirectSound beneath it is replaced over a software mixer. XGraphics is lifted too. The game gets through its audio start-up and first asset loads, and stops at its first texture.

### Added
- **XACT lifted** (the `XACTENG` section, the 332 functions lifted code reaches) and **XGraphics lifted** (the `XGRPH` section, 647 functions): 7,221 functions lift, 1,478 of them library functions. Three pure DirectSound helpers are lifted with them (`XAudioCalculatePitch` and the PCM and ADPCM format builders). Differential tests: XACT 7,950 trials, XGraphics 15,516, the helpers 1,584, **0 mismatches**.
- **Lifter:** 16-bit `imul`; `rol`/`ror` by an immediate or `cl`; `movntps`; MMX (`movq`, `punpcklwd`, `punpckhwd`, `emms`) with its own registers (`Context::mm`) and the x87 state set as the hardware does; device registers: constant-address loads and stores in `0xFD000000`–`0xFEFFFFFF` lift to `rt::mmio_read32`/`rt::mmio_write32`. Unit tests for each.
- **The audio engine** (`recomp/runtime/audio/`): voices playing 8/16-bit PCM and Xbox ADPCM from guest memory, pitch, volume, mix bins folded to stereo, play and loop regions; a 48 kHz stereo mix on the host's clock; a WAV writer. `qilin_audio_tests` in CI.
- **DirectSound** (`recomp/runtime/host/dsound.cpp`): `DirectSoundCreate`, buffers (create, data, format, volume, pitch, headroom, mix bins and their volumes, regions, position, play, stop, `StopEx`, status), `CommitDeferredSettings`, `DoWork`, `SetMixBinHeadroom`, `DownloadEffectsImage`, `SetI3DL2Listener`, `UseFullHRTF`. Envelopes, LFOs, filters, 3D and the DSP effects are recorded and named once as not yet applied.
- **The APU's sample counter** (`0xFE80200C`), which XACT reads as its clock, from the mixer's clock.
- **Kernel:** `KfRaiseIrql`, `KfLowerIrql`, `KeRaiseIrqlToDpcLevel`, on the KPCR's IRQL byte.
- **`qilin_run --dump-audio FILE.wav`.**
- **`docs/audio.md`.**

### Fixed
- **Preloaded XBE sections** start with a reference count of 1, as the kernel's loader counts them; a title's `XeLoadSection` on one stopped the runtime.
- **Difftest:** the guest context gained the MMX registers.

## [0.14.0] - 2026-11-18
The renderer, on Vulkan 1.3, and the first Direct3D replacements over it. The game creates its graphics device on Vulkan and runs as far as its audio engine.

### Added
- **The renderer** (`recomp/runtime/gfx/`): Vulkan 1.3 core with dynamic rendering and synchronization2, loaded at run time through volk, so building needs no Vulkan SDK. Picks the best GPU (`--gpu N` to choose), uses `VK_KHR_portability_subset` on MoltenVK, D24S8 depth (D32S8 where there's none). Frame buffers are its own images: clears (whole-buffer clears become the render pass's load operation, for tile-based GPUs), flips, read-back, PNG output. `QILIN_VK_VALIDATION=1` turns on the validation layer.
- **Direct3D** (`recomp/runtime/host/d3d.cpp`): `Direct3D_SetPushBufferSize`, `Direct3D_CreateDevice`, `GetBackBuffer2`, `GetDepthStencilSurface2`, `GetRenderTarget2`, `D3DResource_AddRef`/`Release`/`Register`, `SetVerticalBlankCallback`, `SetGammaRamp`, `BlockUntilIdle`, `Clear`, `Swap`. Resources are D3D headers in guest memory, as the original's; D3D's state tables stay in guest memory, where the game's inline state setters write them. `Swap` waits for the vblank the presentation interval asks for, at the NTSC rate, and runs the game's vblank callback for each vblank, which is what the game's time step comes from. Each replacement's argument size matches the original's.
- **XDK library names:** `tools/gen/xdk_symbols.py` runs XbSymbolDatabase (MIT) on the XBE and writes `recomp/runtime/host/xdk_symbols.inc`: 390 functions and variables of D3D8, DSOUND, XACT, XAPI and XGraphics, plus five identified by reading them. Reports name them.
- **XInput** with nothing plugged in (`XInitDevices`, `XGetDevices`, `XGetDeviceChanges`), and the kernel's `FscSetCacheSize`.
- **`qilin_run --dump-frames DIR`, `--frames N`, `--gpu N`.**
- **`host::call_guest`:** the runtime calls a lifted guest function, such as a callback the game registered.
- **Third-party:** the Vulkan C headers (Apache-2.0 or MIT) and volk (MIT), vendored at `vulkan-sdk-1.3.296.0`.
- **Tests:** `qilin_gfx_tests`: clears, rectangles, flips and read-back on any Vulkan device, with validation; skipped without one. Linux CI installs Mesa's software Vulkan driver, so it runs on x64 and ARM64.
- **`docs/graphics.md`.**

### Changed
- **Contiguous memory stays below 256 MB** whatever the RAM size, as the Xbox's 28-bit physical addresses do: D3D masks resource addresses to them.

## [0.13.0] - 2026-11-18
The file system. XAPI's and the C runtime's start-up now complete, and the game's `main` runs until its first Direct3D call.

### Added
- **The kernel's I/O manager** (`recomp/runtime/host/kernel_io.cpp`) over host directories: `\Device\CdRom0` is the extracted disc, read-only; the hard disk's partitions are folders in a data directory; partition 0's configuration area is a sparse file. Symbolic links, handles, case-insensitive names relative to a handle or `ObDosDevicesDirectory()`, and `NtCreateFile`, `NtOpenFile`, `NtClose`, `NtReadFile`, `NtWriteFile`, `NtFlushBuffersFile`, `NtQueryInformationFile`, `NtSetInformationFile`, `NtQueryFullAttributesFile`, `NtQueryVolumeInformationFile`, `NtQueryDirectoryFile`, `NtDeviceIoControlFile` (disk geometry and partition information from the retail table), `NtFsControlFile` (dismount), `IoCreateSymbolicLink`, `IoDeleteSymbolicLink`, `NtOpenSymbolicLinkObject`, `NtQuerySymbolicLinkObject`.
- **Cache partitions:** XAPI's format of the title's cache partition empties its folder and sets the volume's cluster size from the FATX header it writes, kept across runs. This title's Z: drive uses 64 KB clusters.
- **`qilin_run --game-dir DIR` and `--data-dir DIR`:** the disc defaults to `default.xbe`'s folder, the hard disk to the platform's per-user data folder (`qilin/ghoulies`).
- **`QILIN_TRACE_HLE=1`:** logs every replacement call with its caller, arguments and result, and every object name resolved.
- **Kernel:** `RtlInitAnsiString`, `RtlEqualString`, `RtlUnicodeStringToAnsiString`, `RtlCompareMemoryUlong`, `RtlRaiseException` (stops with the code), `KeQuerySystemTime`, `XeLoadSection`, `XeUnloadSection`; `XeImageFileName` and `HalDiskCachePartitionCount` filled in.
- **XBE sections without the preload flag** start as zero and are read in by `XeLoadSection`, with the kernel's reference counts.
- **Tests:** the file system on a scratch disc and hard disk, in `qilin_host_tests`.

### Fixed
- **The main thread's TLS block** is at the top of its stack, as the kernel places it, with its pointer word and template copied as XAPI's thread start routine does. Before, the stack started over it and `SetLastError` wrote through a stray pointer, so the first failed call returned to the wrong place.

## [0.12.0] - 2026-11-18
XAPI is lifted too, and the runtime implements the Xbox kernel beneath it. Start-up runs XAPI's own process initialisation and gets as far as its first file.

### Added
- **XAPI in the lifted set**, like the C runtime: the functions lifted code reaches, plus XAPI's process start-up (`0x151011`). 6,214 functions lift, 471 of them in the two libraries. `kNative` lists the four XAPI functions that can't be lifted, with why (`rdtsc`, `int 0x2D`, kernel patching, a GDT reload); `qilin lift` doesn't follow them.
- **Lifter:** packed SSE for XGraphics' maths (add/sub/mul/div/min/max ps, shufps, unpcklps/unpckhps, movlps/movhps, movhlps/movlhps), `bsf`/`bsr`, `fsincos`.
- **Kernel** (`recomp/runtime/host/kernel.cpp`): critical sections, `Nt*VirtualMemory`, contiguous memory, `MmQueryStatistics`, DPC and timer objects (timers recorded until the scheduler exists), `ExQueryNonVolatileSetting` (a North American retail console), `RtlNtStatusToDosError`, `HalRegisterShutdownNotification`. Each is checked against the export table's argument size.
- **Virtual memory** (`host::VirtualMemory`, replacing the page heap): 64 KB reservations, committed pages zeroed, top-down allocation, queries.
- **The main thread's KPCR and KTHREAD** at the top of RAM; `fs:[0x28]` is the current thread.
- **`qilin_run --ram-mb N`:** guest RAM from 64 MB (the default, the retail Xbox's) to 1 GB. RAM is `calloc`ed, so untouched pages cost nothing.
- **Start-up:** the XBE entry point's TLS sizing, then XAPI's process initialisation, then the C runtime's.
- **`tools/check/xg_math.py`:** XGraphics' maths with aligned operands: 7 functions, 4,200 trials, all matching.
- **macOS:** every 64-bit Mac with a Metal GPU running macOS 10.15 or later, Intel included, is a target. CI builds on Apple Silicon and Intel (`macos-15-intel`). The runtime (`qilin_host`, the XBE loader `qilin_xbe`, `qilin_run`) is built for macOS 10.15 and formats with `qilin::strf` instead of `std::format`, which Apple's libc++ only has from 13.3; the developer tools are built for 13.3. `qilin info`'s JSON writer moved to `xbe_json.cpp`, and the region table to `regions.hpp`.

### Changed
- The XAPI replacements for `QueryPerformanceFrequency`, `GlobalMemoryStatus`, `XGetLaunchInfo` and `XGetLanguage` are gone: the lifted originals run, over the kernel.

### Fixed
- **Difftest:** a trial's `setup` blocks were dropped from the restore list when a variable of the same name was reused. Unicorn's missing SSE alignment check is now emulated (a misaligned 16-byte operand faults in the original too).

### Verified
- XAPI: 192 functions, 9,205 trials, 0 mismatches; 14 newly reached CRT functions, 671 trials, 0 mismatches. The game's generated code is unchanged.

## [0.11.0] - 2026-11-18
The C runtime is lifted, not replaced, so `sprintf`, string conversions and the x87 maths give exactly the original's results. Its start-up runs as XAPI ran it.

### Added
- **The C runtime in the lifted set.** `qilin lift` adds the CRT functions lifted code can reach (calls, tail calls, function addresses in code, and CRT functions stored in data sections), transitively: 265 of 434. 6,008 functions lift, with no failures, and `qilin lift` fails if a reachable CRT function doesn't lift.
- **Lifter conventions for hand-written assembly** (`Conventions`, listed in `crt_conventions()`): flags passed into or out of a call through `c.eflags`, for the x87 maths' classify-then-branch helpers; and "stack glue" (`__SEH_prolog`/`__SEH_epilog`, `__EH_prolog`, shared epilogues that pop their caller's saved word), which skips the stack-balance check.
- **Instructions:** `scas` (with `rep`/`repne`), `shld`/`shrd` (by an immediate or `cl`), `rcl`/`rcr` by 1, `jecxz`, and for the x87 `frndint`, `fscale`, `fxam`, `fnclex`, `fistp` m64, `fld` m80 (to the nearest double), `f2xm1`, `fnsave` and `frstor`.
- **`f2xm1`, correctly rounded** (`x87_math.hpp`), with the same fast-path-then-check design and checks as the other transcendentals: 0 wrong against mpmath (GCC, Clang, ARM64 under qemu), 6 million fast-against-slow cases, 11 golden vectors.
- **SEH scope tables in the CFG.** `__except` filters and handlers are entry points inside their parent function (46 tables, 24 `__except` entries in the CRT and XAPI).
- **Negated jump-table indices** in the value-range analysis (`neg ecx; jmp [4*ecx + T]`, `memmove`).
- **C runtime start-up** in `qilin_run`: `_mtinit`, `_ioinit`, `_FPinit` and the other CRT initializers, in XAPI's order; library initializers (XGRPH, DSOUND) are skipped. `rt::is_lifted`.
- **`tools/check/crt_printf.py`:** the lifted `sprintf` against the original on generated format strings (all conversions, flags, widths, precisions, doubles across the range): 3,000 of 3,000 match.
- **Difftest:** trial set-ups for the CRT's irregular contracts (`GLUE_POPS`, `X87_ARGS`), `f2xm1` in the mpmath reference, and three more Unicorn deviations handled (`fst st(i)` tagging, `fnsave` pointers, CRT values outside double's range). Trials can take explicit arguments and memory blocks.

### Fixed
- **`_input` (`scanf`'s engine) was cut into about 60 fragments** joined by tail calls, because an `__except` handler that a scope table points to was taken for a function. Fixed by the scope-table reading above. The lifted fragments would have grown the host stack on every loop iteration.
- **`memmove`'s backward tail-copy table** was sized at one entry by scanning, so the lifted code trapped on 7 of its 8 indices. Found by the difftest; fixed by the negated-index analysis.

### Verified
- Difftest of the whole lifted set: 6,008 functions, 36,048 trials, 0 mismatches; also under UBSan. CRT alone: 265 functions, 12,631 trials, 0 mismatches. The game's generated code is byte-identical to v0.10.0's.

## [0.10.0] - 2026-11-18
The runtime's first slice: the game runs. `qilin_run` calls the lifted `main`, which runs until the first function the runtime doesn't provide yet.

### Added
- **`qilin_run`** (built with `-DQILIN_GEN_DIR=<qilin lift output>`). It loads `default.xbe` into 64 MB of guest RAM and sets up the main thread's stack and information block. Kernel imports keep `0x80000000 | ordinal`, and data exports point at objects. It then calls the game's `main` at `0x32390`, replacing XAPI's start-up. See `docs/runtime.md`.
- **The replacement registry** (`recomp/runtime/host/`): `rt::call_unlifted` runs the native replacement registered for a guest address. Anything else stops the game and names the target ("kernel NtCreateFile (ordinal 190)", "crt code at …") and its caller. It includes stdcall helpers and a page-granular guest heap.
- **Kernel export table** from nxdk's `xboxkrnl.exe.def` (CC0, vendored in `third_party/nxdk/`): names, ordinals, argument sizes, and data and fastcall flags.
- **First XAPI replacements:** `QueryPerformanceCounter` (host time at the Xbox's 733 MHz), `QueryPerformanceFrequency`, `GlobalMemoryStatus`, `XGetLaunchInfo` (cold boot) and `XGetLanguage` (English). The game now gets through them and stops at the C runtime's `sprintf`.
- **`qilin_host_tests`** (CI): the export table, the registry and stdcall conventions, and the guest heap.

## [0.9.0] - 2026-11-18
The x87 transcendentals give the same bits on every host. That was the last open item in the recompiler core.

### Added
- **`recomp/runtime/x87_math.hpp`:** `fsin`, `fcos`, `fptan`, `fpatan` and `fyl2x` now return the correctly rounded double of the true function at their operands, except where the true value lies within about 2^-100 of a rounding boundary.
  - **Portable:** only IEEE add, subtract, multiply, divide and square root. Exact products use hardware `fma` where the target has it and Dekker's method otherwise, with identical bits either way.
  - **Fast:** each function evaluates to below 2^-64, then checks the rounding. About 99.7% of calls finish there; the rest take a double-double slow path with exact Payne–Hanek reduction. That's about 50–100 ns per call on x86-64, against 4–23 ns for glibc, which isn't portable and, as measured, often isn't correctly rounded.
- **Checks:**
  - `tools/check/x87/transcendental.py` checks against mpmath: 480,000 cases per seed over 24 operand ranges, 0 wrong, with GCC and Clang, with and without FMA, and for ARM64 under qemu.
  - `tools/check/x87/consistency.cpp`, the new `qilin_x87_consistency` CTest, checks fast paths against slow paths on every CI platform.
  - 34 golden vectors in the unit tests.
- **Difftest:** Unicorn's transcendentals (the host libm; `fyl2x` rounds three times) are replaced in both emulators with the correctly rounded result from mpmath. The 626 x87 functions: 10,015 trials, 0 mismatches. The difftest now needs `pip install mpmath`.

### Changed
- **Special operands** of the five instructions are handled explicitly, following the x87 tables (C's for `atan2`, IEEE's for `y * log2(x)`). Before, they depended on the host libm.
- **`fyl2x` rounds once.** Before, it computed `y * log2(x)`, rounding twice.

## [0.8.0] - 2026-11-18
Every function in the lifted set lifts: all 5,743 in the game code and Rare libraries, with zero failures. That closes check 4 of "How we'll know everything is recompiled".

### Added
- **Replaced functions inside the lifted ranges.** `kReplaced` in `recomp/src/main.cpp` lists them, with the reason for each, and `qilin lift` skips them. It exits with code 3 if anything it lifts could reach one: a call or tail call, the address as an immediate or displacement, or the address stored in a data section.

### Changed
- **Three functions in the Rare-library range are replaced with Bink, not lifted:** Bink's MMX probe at `0x162840` (the last function that didn't lift, because of `pushfd`/`cpuid`), and two helpers at `0x162570` and `0x1626B0`. Each is called once, from the BINK section, which FFmpeg replaces, and nothing else refers to them. Lifting `pushfd`, `popfd` and `cpuid` for code that never runs would have added more risk than it removed.
- **The lifted set is 5,743 functions,** not 5,746. The generated code is otherwise byte-identical to 0.7.0's, so 0.7.0's difftest results (0 mismatches) still apply.

## [0.7.0] - 2026-11-18
C++ exception frames. 5,745 of the 5,746 functions in the game code and Rare libraries lift now. The one left is a CPU-ID probe in the Rare libraries, which the runtime replaces.

### Added
- **`fs:` memory operands in lifted code,** relative to `c.fs_base`, the guest address of the thread's information block. The 20 functions that link a C++ exception record into `fs:[0]` and unlink it lift now, and the chain lives in guest memory exactly as in the original.
- **Exception-handling policy, decided:** keep the frame chain explicit, and have the runtime's `_CxxThrowException` stop the game with the exception's type and message instead of unwinding. No exception the game can throw is ever handled:
  - its throws are STL `logic_error`s (`length_error`, `out_of_range`);
  - 16 of the 17 `catch (...)` blocks in lifted code clean up and rethrow;
  - the last one guards an `operator new` call that returns NULL rather than throwing.

  The analysis is in `docs/recompiler-core.md`, and `tools/check/eh_report.py` reproduces it.
- **Difftest segments:** both emulators get a GDT with flat segments and `fs` on a thread information block, which the lifted side gets as `c.fs_base`. Unicorn ignores a plain FS base in 32-bit mode.
- **Results:** 5,745 functions, 45,959 trials, 0 mismatches, also under UBSan. 7 of the 20 exception-frame functions complete a trial; the rest allocate memory, which needs the kernel the harness doesn't have. A planted bug in the epilogue's unlink was caught in every one that completed.
- **A unit test** for the exception-frame prologue and epilogue, and for an `fs:` operand with a base register.

### Fixed
- **The game code ended at `0x14A895`, inside XAPI's `IsBadReadPtr`** (`0x14A840`). That function was lifted as game code without the part past `0x14A895`, which holds its `__except` handler and its NULL-pointer return. A bad pointer would have crashed the recomp, and a NULL one would have jumped to a stub for `0x14A8A0` and trapped; the original returns TRUE for both. The game range now ends at `0x14A840`, and `IsBadReadPtr` is a stub for the runtime to replace, like the rest of XAPI. The lifted ranges hold 5,746 functions, not 5,747.

- **Difftest inputs:** in 0.6.0, the float-heavy heap option's new parameter took the place of `rand_word`'s kind weights, so the xmm registers and the `ST(0)` argument were drawn with the float-heavy mix by mistake. They use their own mix again. The 0.6.0 full-run results were produced before that change; the float-heavy x87 run was after it.

### Changed
- **Stubs:** 276, all library entry points (D3D 90, XAPI 79, CRT 41, XACT 28, D3DX 17, BINK 7, XPP 7, XGRPH 6, DSOUND 1). No game function is a stub any more.
- **`rt::Context` has a new field, `fs_base`.** The runtime must set it per guest thread.

## [0.6.0] - 2026-11-18
Lifter slice 3 (x87). 5,726 of the 5,747 functions in the game code and Rare libraries lift now (99.6%), up from 5,098. The 21 left are 20 functions with C++ exception frames and one CPU-ID probe.

### Added
- **x87 in lifted code:** 9,646 instructions in 628 functions.
  - **State:** the register stack is kept in the Context in physical order, as doubles, with TOP, the tag bits, the control word and the status word. Values cross calls as on the hardware, including float return values in `ST(0)`.
  - **Precision control is honoured at runtime.** The game sets 24-bit precision at startup (`_controlfp` at `0x33462`). `rt::fadd`, `fsub`, `fmul`, `fdiv` and `fsqrt` then round to a 24-bit significand with the register's full exponent range, correctly even when an operand is wider than 24 bits (round-to-odd from the exact error). At 53-bit precision they're plain double arithmetic.
  - **NaN results follow x87 rules on every host:** a QNaN beats an SNaN, the larger significand wins, and invalid operations give the indefinite `0xFFF8000000000000`.
  - **Also covered:** integer loads, `fist` by the control word's rounding mode, the constants, `fxch`, `fchs`, `fabs`, `fcom`/`fucom`/`ftst` with `fnstsw`, `fcomi`/`fucomi`, `fsin`, `fcos`, `fptan`, `fpatan`, `fyl2x`, `fldcw`/`fnstcw` and `ffree`.
  - **Not exact, by design:** values wider than 53 bits (64-bit integers above 2^53, the x87's 64-bit constants, transcendental results) are held as doubles. Transcendentals use the host's maths library, which may differ in the last bit between platforms. That affects 23 instructions, and a bundled implementation is next.
- **An exact cross-check of the x87 rounding** (`tools/check/x87/`): 40,000 random operations per seed, compared with exact rational arithmetic rounded to 24 bits. 0 mismatches with GCC 14 and Clang 19. Unit tests cover the tie cases, NaN rules, conversions and compare codes.
- **Differential test with x87 state.**
  - **Compared:** TOP, the valid registers and their values, and the control word. Half the trials start with a value in `ST(0)`. Each function runs under both 24-bit and 53-bit precision control.
  - **Results:** 5,726 functions, 45,808 trials, 0 mismatches, also under UBSan. 511 of the 628 x87 functions completed at least one matching trial.
  - **Float-heavy heaps** with `--variants 4`. On the 628 x87 functions: 10,047 trials, 0 mismatches, and 540 functions exercised.
  - **Mutation checks:** four planted x87 bugs. A dropped pop was caught in 270 of 449 functions, `fcomi` with swapped operands in 92 of 155, and ignored precision control in 56 of 310. An untagged `fst st(i)` destination was caught in 0 of 30: in the game's code the destination already holds a value, and a probe for an empty one never fired.
- **Emulator corrections in the difftest,** where Unicorn 2.1 (QEMU 5) differs from the hardware: `rdtsc` returns a per-trial counter instead of the host's, the `fcomi` family clears OF, SF and AF, and trials where `fyl2x` gets an operand ≤ 0 (which Unicorn doesn't pop) are skipped. The difftest build now also writes `qilin insns` output, which gives the addresses.

### Changed
- **24 more library entry points are called directly,** from the newly lifted functions: 275 in all (D3D 90, XAPI 79, CRT 40, XACT 28, D3DX 17, BINK 7, XPP 7, XGRPH 6, DSOUND 1). Generated stubs fall from 699 to 287.

## [0.5.0] - 2026-11-18
Lifter slice 2 (calls), and every jump table in lifted code proven. 5,098 of the 5,747 functions in the game code and Rare libraries lift now (88.7%), up from 1,276.

### Added
- **Value-range analysis for jump tables** (`recomp/src/vrange.*`). It tracks each register's possible values along every path through a function and narrows them at conditional branches. Every jump table in the game code and the Rare libraries now has a proven size: 35 by the new analysis, and the rest by a `cmp` or an `and` next to the jump. The 7 still sized by scanning are all in XDK libraries that get replaced. On the 311 tables already bounded by `cmp` or `and`, the analysis agrees.
- **Jump tables with a negative first index,** for MSVC's `sub ecx, 4; jb` … `jmp [4*ecx + T]` form, used in `memcpy`.
- Unit tests for a register-held bound a block away from the jump, adjacent tables, and a negative-index table, lifted to C++.
- **Calls in lifted code.**
  - **Direct calls** push the guest return address, store modified registers back to the Context, call `fn_T(c)` as a plain C++ call, reload the registers, and trap if the callee returned anywhere but the call site.
  - **Tail calls:** a `jmp` or `jcc` out of the function.
  - **Indirect calls and jumps** go through `rt::call` (`recomp/runtime/dispatch.cpp`). It binary-searches the generated function table and falls back to `rt::call_unlifted`, which the host provides: HLE in the runtime, original code in the difftest, otherwise a trap with the address.
  - **Generated files:** `qilin lift` now writes `functions.hpp` (declarations) and `stubs.cpp`. That's one stub per call target without a lifted body, 699 in all: 448 game and Rare functions waiting on x87 or exception handling, and 251 library entry points. Those 251 are the first concrete list of what the runtime must replace (XAPI 71, D3D 87, CRT 36, XACT 25, D3DX 11, BINK 7, XPP 7, XGRPH 6, DSOUND 1).
- **String instructions:** `movsw`, `stosw` and `cmps` with `repe`/`repne`. `cmps` leaves the flags untouched when ecx is 0, as the CPU does.
- **Direction flag** tracked statically (`std` … `cld`), with backward `rep movs` for the Rare `memcpy`'s overlapping copies. DF must be clear at every call and exit.
- **Scalar SSE arithmetic follows x86 NaN rules on every host** (`rt::addss` and friends): the first NaN operand propagates, quietened, and invalid operations give `0xFFC00000`. Before, the result depended on the host CPU and on the compiler's operand order. Unit tests cover the rules.
- **Differential test with calls.**
  - **Coverage:** whole call trees are compared. A callee without a lifted body runs from its original bytes in a second Unicorn instance that shares the lifted side's memory.
  - **Results:** 5,098 functions, 40,784 trials, 0 mismatches, also under UBSan. 1,222 matching trials ran through original callee code.
- **Test hooks** (`QILIN_TEST_HOOKS`, compiled out otherwise): a frame per lifted function and a tick per backward branch. The harness uses them to stop runaway recursion and loops, and to place tail-called callees' returns.
- Difftest options `--test` (test chosen functions from the full lift) and `--reuse` (skip the rebuild).

### Changed
- **The difftest restores a saved CPU context in both emulators before every trial,** and runs each chunk of 120 functions in a fresh process.
- **Trials whose only differences are NaN against NaN are counted as `pass-nan`:** Unicorn propagates SSE NaNs by x87 rules.
- **Trials that call into non-code** (null or random pointers) are skipped.
- **A flag read after a call is reported as a lift error,** since callee flags aren't modelled. No function in the game does this.

### Fixed
- **Jump tables that were sized by scanning took in the next table.** 15 tables at `0x108xxx` were read as 10 slots instead of 5, and `0x16322D` as 14 instead of 10. That gave those functions phantom switch cases.
- **Two jumps through tables of records in `.rdata`** (`0xD410B`, `0xD4179`) were treated as switches. They're indirect jumps now.
- **String instructions were taken to overwrite every register** when searching backwards for a switch bound. They write only esi, edi, ecx (with `rep`) and, for `lods`, eax.
- **A branch to the next instruction (`jnz $+2`)** left its label undefined in the generated code.
- **`if ((sf == of))` in generated code** tripped Clang's `-Wparentheses-equality`. All generated code now compiles warning-free under GCC 14 and Clang 19.
- **CFG:** tail-call entries for branch targets that are the function's own instructions are dropped.
- **CFG:** a weakly evidenced "entry" that the previous instruction falls into is a label, not a function: `0x83540`, matched by a constant in `.rdata`, and `0xC4000`, a call's return address.
- **Difftest:** CPU state leaked between trials after the original executed data (231 false mismatches).
- **Difftest:** the two emulators kept separate x87/MXCSR state.
- **Difftest:** Unicorn ignored a new stop address for blocks it had already translated.
- **Difftest:** tail calls into shared SEH epilogues stopped at the wrong place.
- **Difftest:** workers ran out of memory.
- **MSVC:** `rt::divss` tripped warning C4723 ("potential divide by 0") wherever a constant zero divisor was inlined. IEEE division by zero is intended there.


### Documentation
- **The renderer targets Vulkan 1.3.** It's widely supported: the Raspberry Pi 4 and 5 (Mesa v3dv, conformant from Mesa 24.3), macOS through MoltenVK 1.3, and current Windows and Linux drivers. 1.3 core is the floor; optional features and limits follow what v3dv on a Pi 4 provides. See `roadmap-and-design-targets.md`.

## [0.4.0] - 2026-11-17
Every byte of the lifted code is accounted for.

### Added
- **`qilin coverage <xbe> [--list]`** sorts every byte of each text region into code, tables, padding or unknown. It exits with code 3 while any byte of a lifted region is unknown. Today there are none: the game code, the Rare libraries and the C++ EH funclets are at 100%, down from 15,198 unknown bytes in the game code.
- **C++ exception handling tables are parsed** (`FuncInfo`, unwind maps, try blocks, catch handlers and `__ehhandler` stubs): 70 tables, 68 stubs, 147 unwind funclets and 20 catch continuations. The funclets have their own lifted region, `0x1707B0–0x171020`.
- **Function discovery rules grounded in MSVC's layout:**
  - 16-byte function alignment in the game and Rare library regions;
  - strong evidence (calls, entry point, EH tables, tail jumps that land after `int3` padding) versus weak evidence (data values, immediates);
  - merging of fragments back into their parent functions (2,834 merged);
  - dropping labels that were mistaken for tail-call targets, including loop heads behind `jmp short` over alignment filler;
  - data and immediate pointers that take over the weaker seeds inside them;
  - a fixpoint that repeats all of this until nothing changes.
- **Switch tables:** `and reg, 2^k - 1` bounds, index-register tracking through `movzx` and `mov`, byte index tables clipped against their dword table, and no table entry landing on another function's start. 558 tables in all.
- `qilin --version`.
- Unit tests for the alignment-filler label case, EH stub and funclet discovery, Zydis flag effects and zero-unknown coverage.

### Changed
- **The CFG pass takes about 4 s.** Fragment merging carries on in place after each merge rather than rescanning every function.
- **The lifter takes the flag effects of instructions it doesn't list from Zydis's tables.** Before, those instructions (`fcomi`, `bt`, `bsf`, rotates and so on) were treated as leaving flags alone. The hand table was checked against Zydis at every decodable address: it agrees, or is deliberately stricter.
- `pushfd` is reported as an unsupported instruction rather than as a read of undefined flags.

### Fixed
- **Every "function" that was really a fragment of another is gone:** 61 in v0.3.0, 0 now. The lift report lists only instruction classes still to be implemented.
- **Misaligned overlaps drop the weaker side.** Before, the inner seed always lost. A real function at `0xD3310` was thrown away because a jump table in front of it had been decoded as an orphan function.
- **Memory displacements (`[ecx + 0x1AAB0]`) are no longer taken as function addresses,** which had created a false function over a byte table.
- **Jump-table bound search** could pick up a `cmp` on a register that had been overwritten since.

### Documentation
- **Docs:** hardware scope decided. Supported hosts are 64-bit machines with Vulkan, with macOS on Apple Silicon covered through MoltenVK. Hardware without Vulkan, and 32-bit hosts, are out of scope, so there is one renderer and one flat memory model. The Raspberry Pi 4 is described as a reference point for typical low-end hardware, not a minimum spec.
- **Docs:** naming convention for `qilin` (see `docs/naming.md`).
- **Docs:** `recompiler-core.md` explains that function and jump-table counts are discoveries, not known totals, and defines the checks that mean everything is recompiled.

## [0.3.0] - 2026-11-17
C++23 migration and full code review.

### Changed
- **The whole project is C++23**: recompiler, runtime header and generated code.
  - CMake enforces GCC 14, Clang 19, Xcode 16 or Visual Studio 2022 17.10.
  - The code now uses `std::expected`, `std::print`/`std::format`, `std::ranges`, `std::unreachable` and `std::bit_cast`.
- **CI treats warnings as errors** on Linux x64 (GCC 14 and Clang 19), Linux ARM64, macOS ARM64 and Windows (MSVC).
- **Lifting covers the Rare engine libraries too**, not just the game code: 1,373 functions, up from 1,243.
- **Generated functions touch fewer registers.** They declare only the registers they use and store back only the ones they modify.
- **New `qilin_runtime` CMake target.** It carries the floating-point rules lifted code needs (`-ffp-contract=off`). `guest.hpp` refuses `-ffast-math`.

### Fixed
- **Function discovery:**
  - Jump-table extents used the unique-target count instead of the table length, and byte index tables weren't recorded. Gap seeding could start "functions" inside switch data; two such were removed.
  - `cmp al, imm8` switch bounds weren't masked to the register width.
- **Statistics:** gap statistics were merged across sections that share a name (`BINKYUY2` ×4).
- **Lifter:**
  - OF/AF read after a shift by `cl` is now an error rather than a stale value.
  - `sar` defines OF only for a count of 1.
  - `F2`-prefixed `stos`/`movs` are treated as `rep`.
- **XBE loader:**
  - Header tables are bounds-checked as a whole.
  - UTF-16 titles with surrogate pairs decode correctly.
- **Validation:** `cli`/`sti` count as implausible in game code.
- **Test harness:** a `memcpy` from a null pointer, found by UBSan.
- **MSVC build:** a non-conforming preprocessor and `fopen` deprecation errors.

### Performance
- **CFG pass:** 1.9 s / 288 MB → 1.1 s / 127 MB.
  - The decoder cache is a flat address-indexed table of 120-byte entries.
  - The linear sweep no longer uses the cache.
  - Reachable instructions are tracked in a bitmap.
- **String operations:** `rep stos`/`rep movs` use `memset`/`memmove` wherever that gives the same result.

### Verified
- **Differential test at `-O2`:** 10,984 trials, 0 mismatches.
- **UBSan run:** 5,492 trials, 0 mismatches, no undefined behaviour.
- **Decoder:** 100% agreement with LLVM on 529,718 reachable instructions.
- **ARM64:** CFG output and lifted C++ are byte-identical to x86-64.

## [0.2.0] - 2026-11-17
Validation pass, lifter slice 1, differential test.

### Added
- **CFG validation pass:** drops data decoded as code.
  - Functions whose entry is inside another function's instruction.
  - Decode failures and overlapping instructions.
  - Instructions retail MSVC code never contains.
  - Call targets are kept and listed by `qilin suspects`.
- **Lifter slice 1 (`qilin lift`):** x86 → C++ for leaf functions.
  - Registers become host locals, and flags are computed only where they're live.
  - Labels/gotos for control flow, `switch` for jump tables.
  - Integer operations and bit-exact scalar SSE.
  - A stack-balance check rejects function fragments.
- **Runtime header `recomp/runtime/guest.hpp`.**
- **Differential test (`tools/difftest`):** each lifted function is checked against the original x86 under Unicorn. 9,944 trials, 0 mismatches.

### Fixed
- **MSVC build:** a local struct with default member initialisers, and shadowed names.

## [0.1.0] - 2026-11-17
Recompiler core foundations.

### Added
- **C++20 CMake project** with Zydis v4.1.1 and Zycore vendored (MIT).
- **XBE loader:** headers, certificate, sections, libraries, kernel thunks and flat image. Its output is identical to the Python prototype.
- **Function discovery and recursive-descent CFG,** ported from `tools/analysis/cfg.py`.
- **`tools/check/verify_decoder.py`:** cross-checks Zydis against LLVM on every reachable instruction and on a linear sweep.
- **Unit tests** on a synthetic XBE.
- **CI** on Linux x64/ARM64, macOS ARM64 and Windows x64.
- **Design and analysis notes** in `docs/`.

### Fixed
- **CI:** use `macos-latest` (the `macos-14` image was retired).

[Unreleased]: https://github.com/Qilin1066/GBTGhoulies--QilinRecomp/compare/v0.56.0...HEAD
[0.56.0]: https://github.com/Qilin1066/GBTGhoulies--QilinRecomp/compare/v0.55.1...v0.56.0
[0.55.1]: https://github.com/Qilin1066/GBTGhoulies--QilinRecomp/compare/v0.55.0...v0.55.1
[0.55.0]: https://github.com/Qilin1066/GBTGhoulies--QilinRecomp/compare/v0.54.0...v0.55.0
[0.54.0]: https://github.com/Qilin1066/GBTGhoulies--QilinRecomp/compare/v0.53.2...v0.54.0
[0.53.2]: https://github.com/Qilin1066/GBTGhoulies--QilinRecomp/compare/v0.53.1...v0.53.2
[0.53.1]: https://github.com/Qilin1066/GBTGhoulies--QilinRecomp/compare/v0.53.0...v0.53.1
[0.53.0]: https://github.com/Qilin1066/GBTGhoulies--QilinRecomp/compare/v0.52.6...v0.53.0
[0.52.6]: https://github.com/Qilin1066/GBTGhoulies--QilinRecomp/compare/v0.52.5...v0.52.6
[0.52.3]: https://github.com/Qilin1066/GBTGhoulies--QilinRecomp/compare/v0.52.1...v0.52.3
[0.52.2]: https://github.com/Qilin1066/GBTGhoulies--QilinRecomp/compare/v0.52.1...v0.52.2
[0.52.1]: https://github.com/Qilin1066/GBTGhoulies--QilinRecomp/compare/v0.52.0...v0.52.1
[0.5.0]: https://github.com/Qilin1066/GBTGhoulies-QilinRecomp/compare/v0.4.0...v0.5.0
[0.4.0]: https://github.com/Qilin1066/GBTGhoulies-QilinRecomp/compare/v0.3.0...v0.4.0
[0.3.0]: https://github.com/Qilin1066/GBTGhoulies-QilinRecomp/compare/v0.2.0...v0.3.0
[0.2.0]: https://github.com/Qilin1066/GBTGhoulies-QilinRecomp/compare/v0.1.0...v0.2.0
[0.1.0]: https://github.com/Qilin1066/GBTGhoulies-QilinRecomp/releases/tag/v0.1.0
