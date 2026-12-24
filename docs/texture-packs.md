# Texture packs: a guide

A texture pack draws your own pictures in place of the game's textures. Nothing of the game is changed: take the files out, or switch packs off, and it is as it was. How it works inside is in `graphics.md`, "Texture packs".

## Using a pack

1. Open the game's data folder (where `ghoulies.ini` is) and, in it, `textures/load`. If it isn't there, press **Reload** under "Texture packs and graphics device" at the foot of the menu's Display page and close the menu: the game makes it.
2. Extract the pack there. Folders are fine, however deep; a `.zip`, `.7z` or `.rar` left as it is isn't read, and links to files or folders elsewhere aren't followed.
3. Press **Reload** and close the menu. A line at the bottom left says how many replacements were found.

To switch part of a pack off, add `.off` to its folder's name (`kitchen.off`) and Reload.

If the graphics card runs short of memory, "Largest replacement" on the same page (`texture_pack_size`) makes the larger pictures smaller as they are read. The files aren't touched. Replacements are the first to give way, before an effect is turned off or the render resolution lowered: those you haven't seen for the longest time, then the largest ones on the screen, which are drawn at half or a quarter of their size, or as the game has them. They come back once there is room, after an effect or the render resolution that had to give way too; the screen says so once.

## Making one

1. Tick **Save the textures drawn** and play through the part you want to change. Each texture is saved to `textures/dump` as the game draws it. Files already there are never written over; delete one and press Reload to have it saved again. One that has a replacement in `load` isn't saved, and if one can't be written the screen says so.
2. Copy the ones you want from `dump` to `load` and edit the copies.
3. Keep each name's beginning: `<width>x<height>_<16 digits>`. It is the game's texture's size and what the texture is known by, not your picture's size. A label may follow, after a space, `_`, `-` or `.`: `128x128_0123456789abcdef_front door.png`.
4. Press Reload to see the change without leaving the game.

A name is made from the texture's own data, so it is the same in every run, at every resolution and on every system. A disc of another country has the same name for a picture only where its data is the same.

Where a picture is see-through, keep its colour under the clear parts (GIMP: "Save color values from transparent pixels" as you export): the graphics card blends it in along the edges and in the smaller levels, and black there gives a dark rim.

Your picture may be any size up to 16384 pixels a side. Keep the original's proportions (twice as wide and twice as high, say), or it is drawn stretched. Its smaller levels, for the distance, are made for you. Reading a PNG takes about nine bytes a pixel for a moment (2.5 GB for 16384x16384), a DDS with its mipmaps twice its file; a picture that would take more than half of the computer's memory isn't read.

| File | When |
|---|---|
| PNG | The simplest. It takes four bytes a pixel in the graphics card's memory. |
| DDS, DXT1, DXT3 or DXT5 (BC1 to BC3) | Large packs: four to eight times less memory, and quicker to load. Save it with its mipmaps: one without them is unpacked to make them, and takes as much memory as a PNG. |
| DDS, BC7 | Better looking than DXT5 at the same size. On a phone or another GPU without BC7 it is unpacked, and takes as much memory as a PNG. |
| DDS, 32-bit RGBA or BGRA | Your own mipmaps without compression. |

Other DDS formats, cube maps and volumes aren't read.

## When it doesn't work

F3's counter has a line for packs: how many replacements there are, how many have been read and drawn so far, and how many can't be. The screen says once that a picture can't be used, and the game's log names the files at fault and says why.

| What you see | Why |
|---|---|
| "no replacements in …" | The files are somewhere else, still in an archive, or in a folder ending `.off`. |
| Many replacements, but F3 says "0 drawn" | The pack is for another game, or for a disc whose textures differ. |
| "… is a link to another place" | Put the file or folder itself there. |
| "A picture couldn't be saved" | The textures drawn can't be written to `textures/dump`: the disk is full or write-protected. Reload tries again. |
| "… isn't named as a texture" | The name's beginning was changed. |
| "using … ignoring …" | Two files are for one texture. The first by name is used. |
| "… can't be read" | The file is damaged, or another kind of picture under a `.png` or `.dds` name. |
| "… more than half of what this computer has" | The picture is too large to read on this computer or phone: make it smaller, or a DDS with its mipmaps. |
| "… another shape than the game's …" | The picture's proportions aren't the original's: it is drawn stretched. |
| One picture changes, its twin doesn't | The game has it at two sizes, or with two palettes: each is a texture of its own. |
| Videos, or a picture the game draws itself (a reflection, a page showing the screen), don't change | Those aren't replaced; nor are the kinds of texture listed in `graphics.md`. |
