# Mods: a guide

A mod is a folder of files that stand in for the disc's. The disc, or its image, is never written to, and your saves keep their place and their form: turn the mod off and the game is as it was.

For pictures alone a [texture pack](texture-packs.md) is simpler: any PNG, seen without a restart. A mod is for the rest: texts, sounds, movies, models, a scene's whole bundle.

## Using mods

1. In the settings menu, on the Game page under **Mods**, press **Look for mods**. That makes the folder `mods` in the data folder (where `ghoulies.ini` is). **Open the data folder**, further down, opens it. On Android the data folder is in the Files app, on an iPhone or iPad under On My iPhone (iPad).
2. Unpack each mod into a folder of its own there. A mod has one or more of the disc's own folders directly in it:

   ```
   mods/
     Better Kitchen/
       readme.txt
       bundles/...
       loctext/english/...
   ```
3. Press **Look for mods** again and tick the ones you want. They are used from the game's next start.

Where two mods have the same file, the one higher up in the list is used; **Before the one above** moves one up. In `ghoulies.ini` it is one line, the first going first:

```
[mods]
use = Better Kitchen, Loud Zombies
```

No mod is on until you tick it. A mod turned on changes nothing about the frame rate or the original's settings; with `--virtual-time`, a developer's option, mods are left out.

Only take mods from people you trust to know what they are doing. Files are all a mod has: no program in one is ever run.

## When it doesn't work

The menu says under each mod how many files stand in for the disc's. The game's log (`run.log`, `run-errors.log`) says more, and a crash report names the mods in use. **Report a problem to the mod's maker first if it goes away with the mod off.**

| What you see | Why |
|---|---|
| "An archive isn't read" | A `.zip`, `.7z` or `.rar` lies in `mods` as it was downloaded: unpack it into a folder of its own there. |
| "It has no file named as one of the disc's" | The folders `bundles`, `demand` and so on aren't directly in the mod's folder (often there is one folder too many), or the names are wrong. Or it holds pictures alone: that is a [texture pack](texture-packs.md), whose place is `textures/load`. |
| "A file of the mod … is damaged and was left out" | The file isn't laid out as the game's are, and the game would have stopped at it. The next mod's file, or the disc's, is used. The log says what is wrong with it. |
| "A file of the mod … is gone and was left out" | It was there as the game started and isn't any more. The next mod's file, or the disc's, is used. |
| "The game stopped at a file of the mod …" | The game's own "problem with the disc" screen came after it opened that file. Turn the mod off. |
| The game doesn't start any more | After two starts that end early the game offers to start with its settings at their defaults, which turns mods off. Or empty the line `use =` in `ghoulies.ini`. |

What is looked at is a file's outside: its kind, its size, the places of its parts, a bundle's check sum, a wave bank's list. A file can pass and still have in it what the game can't play.

## Making one

**Names.** A mod's file has the path and name of the disc's file it stands in for, in any mix of upper and lower case, also on Linux and Android. A file with another name is never asked for; the log counts those. `default.xbe` and what else lies at the disc's top can't be replaced. Links to files or folders elsewhere aren't followed.

**Sizes.** A file may be larger or smaller than the disc's: the game reads sizes from the files themselves. It has the console's 64 MB of memory, though, for everything at once, unless more is given (`--ram-mb`). A bundle of more than 48 MB unpacked (the disc's largest has 25) or a file of `demand` or `font` of more than 16 MB (1.4) is left out. Stay far below: the scene before is still in memory while the next is read, and a page of the book has up to eight movies there at once. A movie the memory has no room for is left out by the game.

| Folder | What is in it |
|---|---|
| `bundles` | What a scene needs, packed into one file: models, animations, textures, scripts. `common.bnl` is always there. |
| `demand` | Single resources loaded when needed: large pictures, some models. |
| `font`, `loctext` | The letters, and the texts by language. |
| `xwavebank` | Sounds and voices, Xbox wave banks. |
| `movie` | Videos, Bink. |

**Which file is it?** Start the game with the environment variable `QILIN_TRACE_FILES=1`: the log then has a line for each file as the game opens it, and says when it is a mod's. On Windows, in a Command Prompt in the game's folder: `set QILIN_TRACE_FILES=1`, then `"Play Grabbed by the Ghoulies.exe"`; elsewhere `QILIN_TRACE_FILES=1` before the command that starts it. The lines are in `run-errors.log`:

```
qilin: opened loctext/english/1a2b3c4d, from the mod Better Kitchen
```

The game opens some files several times. What the runtime reads ahead of it isn't listed.

**Which one plays?** `--log-sounds FILE.tsv` names each sound as it is played, `--dump-frames FOLDER --dump-every 30` keeps pictures (`runtime.md`).

**The numbers.** The files of `demand`, `font`, `loctext`, `movie` and `xwavebank` have a number for a name, made from the resource's name. In Python, for a name such as `aid_texture_my_picture` (the bundles list such names):

```python
def file_name(resource):
    n = 0
    for c in resource[4:]:             # without "aid_"
        n = (n << 4) + (ord(c) & 0xDF) & 0xFFFFFFFF
        top = n & 0xF0000000
        if top: n ^= top >> 24 | top
    return "%08x" % n
```

**Trying it out.** The files are read when the game wants them, so a file changed while the game runs is used the next time the game loads it, as a rule with the next scene. New files, and mods turned on or off, need a new start.

### How the files are laid out

All numbers are little-endian, 32 bits unless said otherwise.

- **`demand`, `font`, `loctext`:** eight numbers, then the data: the kind (1 a texture, 4 a model, 16 texts, 21 a font), a time, `0x48E58836`, 2, and two parts, each where it starts in the file and how long it is. The kind has to be the disc's file's. The second part, which only textures, models and fonts have, comes first, at 32, and begins with a table as a bundle's has (below), with the pieces behind it; their places are counted from the table's start.
- **`bundles`:** 40 bytes, then one zlib stream. The 40 bytes: how many resources (16 bits), 1 (16 bits), 0, and four parts, each where it starts and how long it is in the unpacked file, whose first 40 bytes are these. The parts follow each other without a gap. The first is the list, 160 bytes a resource: its name (128 bytes), then the same eight numbers as above. Their first pair is where the resource's own bytes start in the fourth part, and how many. The second pair is 0, 0, or for a model or a texture where its table starts in the second part, and how long the table and what it lists are together. A table has its own length, the number of pieces, and for each where it starts in the third part and how long it is: a texture's picture and a model's shapes lie there.
- **`xwavebank`:** `WBND`, version 3. A bank needs at least as many sounds as the disc's, in the same order: the game asks for them by number.
  The disc's sounds are plain 16-bit samples: the twelfth number is how many there are, and the list lies where the fifth says, 24 bytes a sound, whose second number is the kind (its lowest two bits are 0 for plain samples, the next three the channels, the next 18 the rate), the third where it starts, counted from where the ninth of the file says, and the fourth how many bytes it has.
- **`movie`:** Bink (`BIK`). Tried: a movie as wide and high as the disc's own, with another number of frames, and one of 640x480 with sound in place of a small one of the book, which played to its end. Its sound plays too.
- **Pictures:** where a texture's own bytes, or the second part of its file in `demand`, begin with 14, the picture is DXT3, not swizzled; so are the large letters of `font` (from byte 48 of the file on), and the letters of the dialogs DXT1.
- **Texts:** after the eight numbers, `LSBL`, seven numbers, how many texts there are, a list (the text's 16-bit key and where it starts, in letters), and the texts, UTF-16 with a 0 after each. A file needs at least as many as the disc's.

### Taking a file apart

`tools/mod_files.py`, in the runtime's source, does this for bundles and texts, with Python 3.9 or newer and nothing else:

```
python tools/mod_files.py unpack DISC/bundles/common.bnl WORK/common
python tools/mod_files.py pack WORK/common "DATA/mods/My first mod/bundles/common.bnl"
```

A bundle becomes a folder: `list.json` has the resources in their order, and each has its own bytes in a file `.own` and its pieces in files `.0`, `.1` and so on. A texture's picture is its piece. Change any of them, in length too; a piece's length has to be a multiple of 16. A file of texts becomes one `.json`, whose texts any editor changes. Put together again without a change, a text file is the same to the byte, and a bundle has the same contents, packed by another zlib. The script writes nothing into the disc's folder.

## An example: another text

This script takes a text file of your own disc and writes a mod with one of its texts changed. Without a number it lists the texts of the file.

```python
# python text_mod.py DISC FILE [NUMBER "NEW TEXT" MOD-FOLDER]
import pathlib, struct, sys
disc, name = pathlib.Path(sys.argv[1]), sys.argv[2]        # e.g. loctext/english/1a2b3c4d
b = (disc / name).read_bytes()
at = b.index(b"LSBL")
word = lambda where: struct.unpack_from("<I", b, where)[0]
count, rows, end = word(at + 0x20), at + 0x24, at + word(at + 0x10)
start = rows + (count + 1) * 6
keys = [struct.unpack_from("<H", b, rows + 6 * k)[0] for k in range(count + 1)]
texts = b[start:end].decode("utf-16-le").split("\0")[:count]
if len(sys.argv) < 6:
    for k, text in enumerate(texts): print(k, text)
    sys.exit()
texts[int(sys.argv[3])] = sys.argv[4]
places, letters = b"", b""
for key, text in zip(keys, texts + [""]):           # (the last: an empty one, the end's)
    places += struct.pack("<HI", key, len(letters) // 2)
    letters += (text + "\0").encode("utf-16-le")
new = bytearray(b[:rows] + places + letters + b[end:])
longer = len(new) - len(b)
for where in (0x14, at + 0x10, at + 0x14, at + 0x18, at + 0x1C):   # the sizes and places after the texts
    if word(where): struct.pack_into("<I", new, where, word(where) + longer)
out = pathlib.Path(sys.argv[5]) / name
out.parent.mkdir(parents=True, exist_ok=True)
out.write_bytes(new)
```

1. Extract the disc's image to a folder, if you have only the image.
2. Start the game with `QILIN_TRACE_FILES=1`, go to where the text is, and look in the log for the `loctext` files opened just before.
3. `python text_mod.py DISC loctext/english/1a2b3c4d` lists that file's texts with their numbers.
4. `python text_mod.py DISC loctext/english/1a2b3c4d 3 "My own words" "DATA/mods/My first mod"`, with the data folder for `DATA`, writes the mod.
5. Turn it on in the menu, and start the game again.

Give others only what you made. A file of the disc with something changed in it is still mostly the game's, so a script like this one, which makes the mod from the player's own disc, is the better thing to pass on.

## How it works inside

`host/mods.*`. As the game starts, the mods that are on are listed into one table: the disc's name for a file, and whose files stand in for it. `resolve` in `host/kernel_io.cpp`, the one place where a name on the disc becomes a file, asks the table first; sizes, times and reads are then those of an ordinary file. `disc_name` gives a mod's file the name of the disc's, so movies, wave banks and bundles are still read by their own threads. The runtime's mended texts (`game_words.cpp`) and the files kept in memory leave mods' files alone.

A file is looked at (`mods::fault`) by a thread at the start, or when the game first asks for it, and again once its size or time has changed. The shaders made ready before play (`ready_pipelines.cpp`) are read from the disc's own bundles: a mod's new materials may hitch once, when first drawn. Reading the mod's instead would bring nothing: only what is in the runtime's list (`ready_pipelines.inc`) is made ready, all of it from the disc's materials, and with the mod's bundle in place of the disc's some of those could be missing, also from what is kept for later starts. With no mod on, none of this runs. The tests are `host/mods_tests.cpp`, with made-up files.
