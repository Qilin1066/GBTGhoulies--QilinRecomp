# Troubleshooting

What the launcher and the game say when something is wrong, and what helps. The words in quotes are the messages' own, in English; the launcher's window, the boxes shown before the game's window and the settings menu may show them in your language.

The game's messages are in two files beside each other, `run.log` and `run-errors.log`: in the `work` folder, which is in the download's folder on Windows and Linux and in the data folder on a Mac. On Android, the app's **Save troubleshooting log** collects them. A build's are in `work/build.log`. After a failure copies are kept as `run-failed.log`, `run-errors-failed.log` and `build-failed.log`, so starting again doesn't lose them.

## The game doesn't build

| Message | What to do |
|---|---|
| "The disk is full: …", "Building the game needs about … free" | Free that much room on the drive named, or move the whole download folder to another drive. What was compiled is kept. |
| "This computer ran out of memory" | Close other programs, then **Try again**: it goes on from the files already compiled. |
| "A file of this download is missing", "This download is incomplete" | An antivirus may have taken a file, or the zip was opened without unpacking all of it. **More**, **Repair this download**; or unpack it again, and tell the antivirus to leave the folder alone. |
| "The built game is gone from this folder", "its program is gone again" | An antivirus takes the game as it is made, as nobody has seen that program before: it is made on your computer. Tell the antivirus to leave the download's folder alone (Windows: Windows Security, Virus & threat protection, Manage settings, Exclusions), then **Try again**: it takes a moment, not a whole build. |
| "This folder's path is … characters long" | Move the download folder to a short path, such as `C:\Games`. |
| "This folder is in OneDrive" | Move the download folder somewhere that isn't synchronised, such as `C:\Games`. |
| "The build input changed during the build" | The disc image or folder was changed, or its drive went away. Choose it again. |
| Anything else | **Build again from scratch** compiles everything anew. If that fails too, send `work/build.log`. |

## The disc isn't accepted

- **"This is a file, not a folder"** or **"That's not your disc"**: choose the Xbox disc image (`.iso` or `.xiso`), the extracted folder that holds `default.xbe`, or `default.xbe` itself.
- **"… is a packed file (an archive)"**: unpack the zip, 7z or rar first.
- **"A computer's drive can't read an Xbox disc"**: the disc was put into the computer. An image of it has to be made with an Xbox or a drive that can read its discs.
- **"This Xbox disc image is …, not Grabbed by the Ghoulies"**: another game's disc. **"a release this port doesn't know"**: this game from another region.
- **"The unpacked disc isn't whole any more"**: files went from the data folder's `discs` (a cleaning program, an antivirus). Choose the disc image again, and it is unpacked anew.
- **"The folder has no … folder beside it"**: only part of the disc was extracted. Extract all of it.
- **"Your disc isn't at … any more"**: its drive isn't connected, or it was moved. Connect it and press **Look again**, or choose it again.

## The game doesn't start

| Message | What to do |
|---|---|
| "The game needs a graphics driver with Vulkan 1.3" | Update the graphics driver from its maker (NVIDIA, AMD or Intel). On Linux the message names the packages for your distribution. On a Raspberry Pi: Raspberry Pi OS Trixie or later. |
| "Windows refuses it (Smart App Control, …)", "Windows' Smart App Control is on" | Windows 11's Smart App Control refuses programs that nobody has signed or that it hasn't seen before, and the game is made on your computer. It has no exception for a single program: it can only be turned off as a whole (Windows Security, App & browser control, Smart App Control settings). It protects the whole computer, and some versions of Windows can't turn it on again without being reset, so that is for you to decide. On a computer somebody else manages, ask them. |
| "Windows found a virus or unwanted software in it" | The game is made on your computer, so no antivirus has seen it before. Tell the antivirus to leave the download's folder alone, then start it again. |
| "This account may not use the graphics card" (Linux) | Add the account to the groups `render` and `video` (`sudo usermod -aG render,video $USER`), then sign out and in again. |
| "macOS runs this app from a read-only copy" | Quit it, drag the app onto Applications in the Finder and open it there. |
| "can't open the game's window (…); check the graphics driver supports Vulkan 1.3", "The game can't show its picture" | The same. |
| "The game's disc can't be used" (the game's program started by itself, without the launcher) | Connect the drive the disc's image or folder is on, or put it back where it was. |
| "… draws on the processor, not a graphics card, which is slow", "The processor draws the game", "Vulkan finds no graphics card here" | The game runs without the graphics card. Install or update the card's driver. |
| "this is not the build the game was made from" | The disc chosen now is another release than the game was built from. Choose the first one, or build again. |
| "the disc folder … has no default.xbe" | The extracted disc was moved or partly deleted. Choose it again. |
| It starts, but a setting makes it unplayable | Close it and rename `ghoulies.ini` in the data folder: the game starts with the default settings. From a terminal, `qilin_run --reset-settings` does the same and keeps the earlier file. |

## It is slow, or it stutters

1. F3 shows the frame rate and the longest frame.
2. Settings menu, **Display**, **Quality**: choose a lower one. Alone, these cost the most: *Render resolution*, *Shadow resolution*, *Shadow softness*, *Shadow distance*, *Most shadows at once*, FSR 3's *native* mode and its frame generation.
3. "frame … took … ms" in the log says what a long frame waited for. Pipelines made for draws come mostly in the first minutes in a new place and are kept for the next time. Reading files points at a slow or sleeping drive.
4. "… ran out of its own memory": lower *Render resolution* or *Largest replacement* (texture packs).
5. "… hasn't finished a frame's work in … seconds": the graphics driver hangs or another program keeps the card busy. Update the driver, and close what else draws.

## The picture is wrong

Tick **Original** in the settings menu. If the fault goes, one of the display settings causes it: untick it and change them one by one. If it stays, press **F9** while it shows: the next 12 frames are saved to a file in the data folder's `captures` folder. Send that file with your report.

- **Full screen shows nothing, but the game runs** (its sound is heard, or its small picture is in the taskbar): press F11 for a window. On Windows, untick **The graphics driver may take over the whole screen** in the settings menu's Display page (`exclusive_fullscreen = off`), then try full screen again. In a report, send the log's lines that begin with "qilin_run: window:", "qilin: window:" and "qilin_run: full screen:": they say which screen the window was on, how its images were made, and whether the picture was on the screen.
- "The graphics card has no memory for this render resolution", "… is off: the graphics card can't do it or has no memory left for it": the game goes on with less in this run, and your settings stay as they are. It can come in the middle of a scene too, when the memory runs out there. Lower *Render resolution* or turn the setting off (Display page). What was turned off is tried again once a lower render resolution is set, or the setting is turned off and on.
- "The game had to stop: …" (a box, when the game was started without the launcher): what follows is the reason, and often what to do about it. The saves are kept: start the game again and go on from the last save. The box names the file that says more, `crash-report.txt` in the data folder: send it with a problem report.
- "The game crashed or froze the last time (…)": said once, over the picture, after a start without the launcher whose window went without a word, or that stood still and was ended by force. Your saves are as they were. `crash-report.txt` in the data folder (**Open the data folder** on the Game page) says what happened: send it with a problem report. The next such report takes its place.
- "The graphics card stopped and was started again", "… another one draws now": the card's driver was updated or reset, or the card was unplugged. The game stood still meanwhile and goes on; a picture it had drawn only once, like the one behind the pause screen, can stay black until it is opened again. The third time in ten minutes the game stops. If it happens often, update the driver, and take back any overclocking.
- "The best graphics card couldn't be started": the game is drawn by another one. Update the first one's driver and restart the computer; the log says what the driver answered.
- "The graphics card chosen on the menu's Display page isn't there or couldn't be started": the best one draws. Connect or switch on the one chosen, or choose *The best one* under *Texture packs and graphics device*.
- **The wrong graphics card draws** (a laptop with two): settings menu, **Display**, **Texture packs and graphics device**, **Graphics card**. It changes at the next start.
- "FSR 3 is off: this device has …": this graphics card can't run it. SMAA and FSR 1 don't need what it lacks.
- "Texture packs: no replacements in …": the files have to be in `textures/load`, unpacked, with their names unchanged: [the guide](texture-packs.md).

## With mods

- "A file of the mod … is damaged and was left out", "The mod … can't be used", "The game stopped at a file of the mod …": [the guide](mods.md) says what each means.
- Anything odd with a mod on: turn it off (**Game** page, **Mods**), start the game again and see whether it is still there. The log and a crash report name the mods in use.

## There is no sound, or it crackles

- "no sound …; still trying every second", "no sound device yet": the computer has no sound device just now. The game goes on by itself when one is there.
- "the selected sound device (…) is unavailable": it was unplugged; the system's default plays. Choose another under **Sound device**, on the Game page.
- "the device ran out of sound … times": raise **Sound kept ready** on the Game page. The sound comes a little later then.
- No message: look at **Volume** and **Mute when another window has the focus**.

## The controller doesn't work

- "no controllers connected": the keyboard is controller 1 until one is there. A controller plugged in later is picked up.
- "… isn't known to SDL as a gamepad": put a `gamecontrollerdb.txt` with its mapping into the data folder, then press **Read gamecontrollerdb.txt again** on the Controls page.
- "… is connected, but this account may not read it" (Linux): install the distribution's `steam-devices` package (the udev rules for controllers), then connect the controller again.
- **The keyboard walks but can't fight:** the right stick fights, which is on the number pad. Without one: **Keys without a number pad** on the Controls page puts it on the arrow keys.
- "a fifth controller isn't used": the Xbox has four ports. Disconnect one.
- It is there, but does nothing: press a button on it once the other has been let go for a second, or Start. With **The controller in your hands plays** off, or the console's frame rate: **Make it controller 1** on the Controls page.
- The camera or Cooper moves alone: raise the **Stick dead zone**, or press **Dead zone from the sticks at rest**.

## Saves

- "the saves are backed up in …": all is well. 30 copies are kept: the newest 20, then the last of each day before those. **Game** page, **At the next start**, goes back to one.
- "no backup of the saves: …", "the hard disk's folder … can't be made", "the save history's copy of … couldn't be written": the disk is full, or the folder can't be written to. Make room, and check that no antivirus guards the data folder.
- "opening for writing …progress.xsv failed" or "writing …progress.xsv failed": the disk is full, its drive is gone, or another program holds the file. The save is kept in memory and tried again while the game runs; "… is written now" says that it is on the disk. Don't end the game before that.
- "… was cut off (the game was stopped as it saved): its last whole state is back": repaired. Nothing to do. If a part of the new save had been written, it is `cut-off.bin` in the save's folder of `save-history`.

## Reporting a problem

1. **Copy details for a report** (Game page, under *About*) puts the version, the graphics card and the changed settings on the clipboard. It holds no folder or device names.
2. If the game stopped, **Save crash report** in the launcher packs the logs and the newest F9 capture into one file. Without the launcher, send `crash-report.txt` from the data folder.
3. Say where in the game it happened, and whether it happens again there.

The data folder is `%LOCALAPPDATA%\qilin\ghoulies` on Windows, `~/.local/share/qilin/ghoulies` on Linux and `~/Library/Application Support/qilin/ghoulies` on a Mac. **Open the data folder** on the Game page opens it.
