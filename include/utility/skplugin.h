#pragma once
#include <Windows.h>
#include <filesystem>

// Special K plug-in files (.skplugin), opened from Explorer: a 7z package holding the plug-in's plugin.json, its
//   DLLs, a list of their SHA-256 hashes (files.sha256) and a signature of that list (files.sig); or a pointer,
//   which is the plugin.json alone, naming where the plug-in downloads from.
//
//   SKIF checks a package as Special K does, finds the games it is made for in its own library (by store and the ID
//     SKIF keys the game by, or by an executable's name, as plugin.json's "games" say), and, after asking once,
//     installs it where Special K loads each of them from, as SKIF sets the game up: its profile, or the game's
//     folder for a local install. A plug-in for every game goes into <Special K>\PlugIns\ThirdParty.
//   A pointer, or a plug-in for games that are not in the library, goes to <Special K>\PlugIns\Inbox instead, for
//     Special K to install the next time a game it is made for starts.
//
//   The instance that opens the file installs it, also while SKIF is running: as a small window of its own, next to
//     the mouse cursor, that shows how far it got (or, switched to, the details of each step), and quits once done.

// A .skplugin to install (main thread); its next step, run every frame (main thread); whether any is left
void SKIF_PlugIn_Queue          (const std::filesystem::path& file);
void SKIF_PlugIn_ProcessPending (void);
bool SKIF_PlugIn_IsPending      (void);

// On exit (main thread): what is asked is answered no, an install under way finishes, and what was unpacked is removed
void SKIF_PlugIn_Shutdown       (void);

// The window's contents: which plug-in, how far it got, and what it asks; or the details of each step (main thread)
void SKIF_PlugIn_DrawStatus     (void);

// Whether the window shows the details of each step, instead of how far it got (main thread)
bool SKIF_PlugIn_IsShowingDetails (void);
void SKIF_PlugIn_ShowDetails      (bool show);
