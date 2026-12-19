//
// Copyright 2019-2026 Andon "Kaldaien" Coleman
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to
// deal in the Software without restriction, including without limitation the
// rights to use, copy, modify, merge, publish, distribute, sublicense, and/or
// sell copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
// THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
// FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
// DEALINGS IN THE SOFTWARE.
//

#pragma once

#include <combaseapi.h>
#include <comdef.h>
#include <atlbase.h>

#include <string>
#include <string_view>
#include <atomic>

#ifndef PLOG_ENABLE_WCHAR_INPUT
#define PLOG_ENABLE_WCHAR_INPUT 1
#endif

#include <plog/Log.h>

// Constants - Timers / Window Messages / HotKeys / Windows

const     UINT_PTR       cIDT_REFRESH_INJECTACK =             1337; // Refresh every  500 ms if we expect an injection acknowledgement anytime soon **MAY BE REMOVED AGAIN -- Feels like an obsolete approach with SK posting window messages on events**
const     UINT_PTR       cIDT_REFRESH_PENDING   =             1338; // Refresh every 1000 ms since a new service state is pending
//const   UINT_PTR        IDT_REFRESH_GAMES     =             1340; // Removed: the library worker wakes SKIF itself (WM_SKIF_ICON)
const     UINT_PTR        IDT_REFRESH_TOOLTIP   =             1341;
const     UINT_PTR        IDT_REFRESH_UPDATER   =             1342;
const     UINT_PTR        IDT_REFRESH_NOTIFY    =             1343;
const     UINT_PTR        IDT_REFRESH_DIR_ROOT  =             1344; // Used by the directory watch for the root folder
const     UINT_PTR       cIDT_TIMER_EFFICIENCY  =             1345; // Engages Efficiency Mode (Win11) and compacts the working set
const     UINT_PTR       cIDT_TIMER_STARTUP     =             1346; // Fallback for finishing startup (E-cores, notification icon) if nothing has been presented
const     UINT_PTR       cIDT_TIMER_THUMBNAILS  =             1347; // Wakes SKIF to unload the grid view's thumbnails that went out of view (SKIF_LibraryArtwork::UpdateThumbnails)
const     UINT_PTR       cIDT_TIMER_COVERANIM   =             1348; // Wakes SKIF for the next frame of a hovered animated cover (SKIF_LibraryArtwork::UpdateAnimatedCover)
//const   UINT_PTR        IDT_REFRESH_STEAM_LIB =        1983-1999; // Used by the directory watch for Steam libraries

// Desktop notification types
constexpr UINT           SKIF_NTOAST_UPDATE     =                0; // Appears always
constexpr UINT           SKIF_NTOAST_SERVICE    =                1; // Appears conditionally

// Cmd line argument triggers
constexpr UINT           WM_SKIF_MINIMIZE       = WM_USER +  0x512;
constexpr UINT           WM_SKIF_RESTORE        = WM_USER +  0x513;
constexpr UINT           WM_SKIF_START          = WM_USER + 0x1024;
constexpr UINT           WM_SKIF_TEMPSTART      = WM_USER + 0x1025;
constexpr UINT           WM_SKIF_TEMPSTARTEXIT  = WM_USER + 0x1026;
constexpr UINT           WM_SKIF_STOP           = WM_USER + 0x2048;
constexpr UINT           WM_SKIF_LAUNCHER       = WM_USER + 0x1027; // Another instance of SKIF is as a launcher -- signals the main instance to start the service
constexpr UINT           WM_SKIF_REFRESHGAMES   = WM_USER + 0x1028; // Refresh the library: AddGame="<path-to-game" cmd line argument (wParam = the new game's app ID), or a new lc.json downloaded by the updater
constexpr UINT           WM_SKIF_RUN_UPDATER    = WM_USER + 0x1029; // Triggers a check for updates

// Thread workers
constexpr UINT           WM_SKIF_GAMEPAD        = WM_USER + 0x2049; // Gamepad input worker detected new input
constexpr UINT           WM_SKIF_COVER          = WM_USER + 0x2050; // Cover worker completed
constexpr UINT           WM_SKIF_UPDATER        = WM_USER + 0x2051; // Updater worker completed
constexpr UINT           WM_SKIF_ICON           = WM_USER + 0x2052; // Patreon/Cover/Icon textures workers completed...
constexpr UINT           WM_SKIF_REFRESHCOVER   = WM_USER + 0x2053; // Refresh Cover -- Update Cover worker completed
constexpr LPARAM         SKIF_RefreshCover_Notify  = 0x10000;         //   lParam flags (besides the store): a notification once it is saved,
constexpr LPARAM         SKIF_RefreshCover_Success = 0x20000;         //     and whether it was (one is shown if it was not)
constexpr UINT           WM_SKIF_REFRESHFOCUS   = WM_USER + 0x2054; // Trigger a new focus check from the main thread (used by child threads, e.g. gamepad input thread)
constexpr UINT           WM_SKIF_FILEDETECTION  = WM_USER + 0x2056; // A file detection scan finished (utility/file_detection.h)
constexpr UINT           WM_SKIF_DRAGOVER       = WM_USER + 0x2055; // Something is dragged over SKIF, or no longer is: frames for the grid view's drop highlight (droptarget.hpp)

// Callbacks / Event Signals
constexpr UINT           WM_SKIF_POWERMODE      = WM_USER + 0x2101; // Used to signal that a new effective power mode has been applied
constexpr UINT           WM_SKIF_EVENT_SIGNAL   = WM_USER + 0x3000; // Window message Special K posts when it has signaled one of the various acknowledgement events

// Shell messages (registered window messages)
extern    UINT           SHELL_TASKBAR_RESTART;                     // TaskbarCreated
extern    UINT           SHELL_TASKBAR_BUTTON_CREATED;              // TaskbarButtonCreated

constexpr  int           SKIF_HotKey_HDR        = 1337; // Win + Ctrl + Shift + H
constexpr  int           SKIF_HotKey_SVC        = 1338; // Win + Shift + Insert

//constexpr const  char*   SKIF_LOG_SEPARATOR     = "----------------------------";
constexpr const wchar_t* SKIF_NotifyIcoClass    = L"SKIF_NotificationIcon";
constexpr const wchar_t* SKIF_NotifyIcoTitlePlugIn = L"Special K Plug-In Notification Icon"; // The title of an instance installing a plug-in
constexpr const wchar_t* SKIF_AppUserModelID    = L"SpecialK.Injection.Frontend";

// Enums

enum PopupState {
  PopupState_Closed,
  PopupState_Open,
  PopupState_Opened
};

enum UIStyle {
  UIStyle_Dynamic,
  UIStyle_SKIF_Dark,
  UIStyle_SKIF_Light,
  UIStyle_ImGui_Classic,
  UIStyle_ImGui_Dark,
  UIStyle_COUNT     // Total number of elements in enum (technically against Microsoft's enum design guidelines, but whatever)
};

enum UIMode {
  UIMode_Normal,
  UIMode_VRR_Compatibility,
  UIMode_Safe_Mode,
  UIMode_COUNT     // Total number of elements in enum (technically against Microsoft's enum design guidelines, but whatever)
};

// Design thoughts
enum AppMode {
  AppMode_Service,      // Details only (service)   // No columns
  AppMode_Horizontal,   // List | Details | Cover   // One row    (three columns)
  AppMode_Vertical,     // Cover / Details / List   // One column (three rows)
  AppMode_Regular       // Cover | List / Details   // Two columns
};

// Structs

struct SKIF_Signals { // Used for command line arguments
  BOOL Start                = FALSE;
  BOOL Temporary            = FALSE;
  BOOL Stop                 = FALSE;
  BOOL Quit                 = FALSE;
  BOOL Minimize             = FALSE;
//BOOL Restore              =  TRUE; // Only executed once
  BOOL AddSKIFGame          = FALSE;
  BOOL Launcher             = FALSE;
  BOOL LauncherBAT          = FALSE;
  BOOL LauncherURI          = FALSE;
  BOOL CheckForUpdates      = FALSE;
  BOOL ServiceMode          = FALSE;
  BOOL PlugInPackage        = FALSE; // A .skplugin file opened from Explorer

  // Optional functionality
  BOOL _RemoveSteamAppIDtxt = FALSE; // Removes the steam_appid.txt file if it is present in the target folder

  // Helper variables
  HWND _RunningInstance     = NULL;
  BOOL _DoNotUseService     = FALSE;
  BOOL _ElevatedService     = FALSE;
  int  _AutoStopBehavior    = 0;     // 0 = use global default, 1 = stop on injection, 2 = stop on game exit, 3 = never stop
  std::wstring _GamePath    = L"";
  std::wstring _GameArgs    = L"";
  std::wstring _GameWorkDir = L"";
  std::wstring _SteamAppID  = L"";
};

// External declarations

extern PopupState  GameMenu;            // Library: used to show context menu for games
extern PopupState  ServiceMenu;         // Library / Service Mode: used to show an options menu for the service when right clicking
extern PopupState  EmptySpaceMenu;      // Library: used to show an options menu for the library when right clicking around the play/service buttons
extern PopupState  AddGamePopup;        // Library: show an  add  custom game prompt
extern PopupState  RemoveGamePopup;     // Library: show a remove custom game prompt
extern PopupState  ModifyGamePopup;     // Library: show a modify custom game prompt
extern PopupState  PopupCategoryModify; // Library: show a modify category prompt
extern PopupState  UpdatePromptPopup;   // App Mode: show an update prompt
extern PopupState  KeyboardHint;        // Library: show a modify category prompt

extern HWND        SKIF_ImGui_hWnd;     // Main ImGui platform window (aka the main window of SKIF)
extern HWND        SKIF_Notify_hWnd;    // Notification area icon "window" that also doubles as a handler for the stuff previously tied to the now removed SKIF_hWnd 0x0 hidden window

extern float       SKIF_ImGui_GlobalDPIScale;      // DPI scale of the window currently being built (per monitor; updated by SKIF_ImGui_OnChangedViewport)
extern float       SKIF_ImGui_MainDPIScale;        // DPI scale of the main window (SKIF_ImGui_hWnd)
extern float       SKIF_ImGui_MainDPIScale_Last;   // DPI scale that SKIF_vecCurrentMode was measured at (the main window's as of the last frame)
extern float       fBottomDist;

extern std::string SKIF_StatusBarText;
extern std::string SKIF_StatusBarHelp;

extern bool        PopulatedGames;
extern bool        SKIF_StartupFinished; // Set once the first frame has been presented (see SKIF_OnStartupFinished)
extern std::atomic<bool>
                   SKIF_D3D11_FlushPending; // A D3D11 resource was released (any thread): flush before SKIF sleeps, so its memory is reclaimed (SKIF.cpp)
extern bool        RepopulateGames;
extern bool        RefreshHardwareTab;
extern bool        SKIF_DisplaysOff; // The displays are turned off to save power (SKIF.cpp)
extern bool        RefreshSettingsTab;

// Shell (SKIF.cpp)
void               SKIF_Shell_AddJumpList (std::wstring name, std::wstring path, std::wstring parameters, std::wstring directory, std::wstring icon_path, bool bService);
