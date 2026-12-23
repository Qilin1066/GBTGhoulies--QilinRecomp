// iPadOS and iOS (QILIN_IOS builds only): what the system needs that the
// desktops don't, as Toy Commander's host/include/qilin/host/ios.hpp
// (ToyCommander--QilinRecomp) has it, for this runtime. docs/platforms.md
// has the design ("The game on iPadOS").
//
// Nothing here names the game: host/ios_main.cpp gives its names to start().
// Runtime code: no std::format.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "ios_texts.hpp"

namespace qilin::platform::ios {

// First thing in main: SDL's hints for a full-screen game (landscape, the
// home indicator hidden and the screen's edges kept for the game), SDL's
// video (for messages before the window opens), the data folder
// (Documents/qilin/<game>) made, the log (stdout and stderr) moved into it
// as log.txt (the last start's kept as log-previous.txt) unless QILIN_LOG=console, and stops shown in a message
// (fatal.hpp); then the message a stop left last time, if any. `game` is
// the data folder's name, `title` the game's.
void start(const char* game, const char* title);

// QILIN_IOS_SELFTEST=1 (CI, in the Simulator): the start-up runs as far as
// it can without game data, logging instead of showing messages.
bool self_test();

// One of ios_texts.hpp's messages, in the device's language (English in the
// self test), with the game's name and `about` in their places.
std::string text(IosText which, const std::string& about = {});
// "On My iPad" or "On My iPhone", as this device's Files app calls it.
std::string files_place();

// The app's Documents folder: what the Files app shows as On My iPad, <the
// game's name>. The game's data goes there, and the data folder.
std::filesystem::path documents();
// Documents/qilin/<game>: the hard disk, the settings, log.txt.
std::filesystem::path data_folder();

// Leaves the disc, a folder or an image, out of the iPad's backups (iCloud's free 5 GB would be
// half full of the disc, which the player has on the Mac anyway).
void leave_out_of_backups(const std::filesystem::path& disc);

// The system told to ask again whether the pointer (a trackpad's or a
// mouse's) is shown over the window: SDL answers it by SDL_CursorVisible,
// but iPadOS asks only as the pointer comes into the view. `window`: SDL's.
void pointer_changed(void* window);

// VoiceOver runs.
bool voice_over_runs();

// A message with one button, waited for. In the self test: logged only.
void tell(const char* title, const char* text);
// A message with two buttons: true for `yes`. In the self test: logged, false.
bool ask(const char* title, const char* text, const char* yes, const char* no);
// For a stop (fatal.hpp's g_fatal_hook): what stopped the game, shown
// before the app ends. On another thread than the main one, which is where
// most of the game runs, it can't be shown (the main thread is waiting for
// the stopped one): it is kept in the data folder (last-stop.txt) and
// shown at the next start.
void show_fatal(const char* message);
// The same keeping, for a fault handler (fatal.hpp's g_keep_stop_hook,
// called from guest_ram.cpp): nothing but open, write and close.
void keep_stop(const char* message, size_t length);

// The main thread's stack is 1 MB on iOS, too little for lifted code, which
// nests as deeply as the guest's calls (Windows' game gets 16 MB): runs
// body(arg) on a stack of `bytes` of its own, still on the main thread
// (UIKit's and SDL's), and returns what it returns. body must not throw.
int run_on_big_stack(int (*body)(void*), void* arg, size_t bytes);

// The window's Vulkan side (platform/window.cpp): MoltenVK, linked in
// (moltenvk.cpp), and a surface from the Metal layer of the window's Metal
// view (SDL_Metal_GetLayer; the view is made with the window, on the main
// thread, as UIKit wants).
std::vector<const char*> vulkan_instance_extensions();
void* moltenvk_loader();  // PFN_vkGetInstanceProcAddr
uint64_t create_metal_surface(void* metal_layer, void* instance, std::string* error);

// The self test's diagnosis (CI's Simulator keeps no crash report): what
// ends the program from here on is logged, with a backtrace.
void log_endings();

}  // namespace qilin::platform::ios
