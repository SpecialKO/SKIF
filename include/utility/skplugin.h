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
//   If SKIF is running, the file is handed over to it (WM_COPYDATA, SKIF_CopyData_OpenPlugIn), and it installs the
//     plug-in once its library is in. Otherwise the opening instance does that itself, as a short-lived mini mode
//     window that shows how far it got (as the launcher does), and quits once it is done.

// WM_COPYDATA: an instance opening a .skplugin hands its path (UTF-16) over to the running instance
constexpr ULONG_PTR SKIF_CopyData_OpenPlugIn = 0x534B5049; // 'SKPI'

// A .skplugin to install (main thread); its next step, run every frame (main thread); whether any is left
void SKIF_PlugIn_Queue          (const std::filesystem::path& file);
void SKIF_PlugIn_ProcessPending (void);
bool SKIF_PlugIn_IsPending      (void);

// Mini mode, while SKIF was started to install a plug-in: which one, how far it got, and what it asks (main thread)
void SKIF_PlugIn_DrawStatus     (void);

// Otherwise (a plug-in handed over to the running SKIF): what it asks or tells, as a popup (main thread)
void SKIF_PlugIn_DrawPopup      (void);
