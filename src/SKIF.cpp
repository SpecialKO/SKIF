//
// Copyright 2020 - 2026  Andon "Kaldaien" Coleman and Aemony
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

#include "../resource.h"
#include "../version.h"

#include <strsafe.h>
#include <cwctype>
#include <dxgi1_5.h>

#include <MinHook.h>
#include <SKIF.h>
#include <thread>
#include <mutex>
#include <atomic>
#include <chrono>
#include <cmath>
#include <sstream>
#include <functional>

// Plog ini includes (must be included after SKIF.h)
#include "plog/Initializers/RollingFileInitializer.h"
#include "plog/Appenders/ConsoleAppender.h"
#include "plog/Appenders/DebugOutputAppender.h"
#include <utility/plog_formatter.h>

#include <utility/utility.h>
#include <utility/skif_imgui.h>
#include <utility/hotkeys.h>
#include <utility/gamepad.h>
#include <utility/render.h>

#include <utility/injection.h>

#include <fonts/fa_621.h>

#include <imgui/imgui.h>
#include <imgui/imgui_impl_win32.h>
#include "imgui/imgui_impl_dx11.h"
#include <imgui/imgui_internal.h>
#include <ImGuiNotify.hpp>

#include <utility/fsutil.h>
#include <xinput.h>

#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <concurrent_queue.h>
#include <oleidl.h>
#include <utility/droptarget.hpp>

#include <d3d11.h>
#define DIRECTINPUT_VERSION 0x0800

#include <stores/Steam/app_record.h>
#include <stores/Xbox/xbox_library.h>
#include <stores/SKIF/skiv_library.h>

#include <tabs/monitor.h>
#include <tabs/hardware.h>
#include <tabs/settings.h>
#include <tabs/about.h>
#include <tabs/local.h>

#include <utility/registry.h>
#include <utility/launch_behaviors.h>
#include <utility/env_vars.h>
#include <utility/jumplist.h>
#include <utility/crash_handler.h>
#include <utility/updater.h>

#include <utility/drvreset.h>
#include <utility/skplugin.h>
#include <tabs/common_ui.h>
#include <Dbt.h>

// Header Files for Jump List features
#include <objectarray.h>
#include <shobjidl.h>
#include <propkey.h>
#include <propvarutil.h>
#include <knownfolders.h>
#include <shlobj.h>
#include <netlistmgr.h>
#include <dwmapi.h>
#include <utility/artwork.h>

// Last, as it defines short macros such as _ ( )
#include <utility/l10n.h>

bool  RecreateD3DDevice         = false;
bool  RecreateSwapChains        = false;
bool  RecreateSwapChainsPending = false;
bool  RecreateWin32Windows      = false;
bool  RepositionSKIF            = false;
bool  RespectMonBoundaries      = false;
bool  changedHiDPIScaling       = false;
bool  invalidateStyle           = false;
bool  invalidateFonts           = false;
DWORD invalidatedFonts          = 0;
DWORD invalidatedDevice         = 0;
bool  startedMinimized          = false;
bool  msgDontRedraw             = false;
bool  coverFadeActive           = false;
std::atomic<bool> SKIF_Shutdown = false;
bool  SKIF_NoInternet           = false;
int   SKIF_ExitCode             = 0;
int   SKIF_nCmdShow             = -1;
std::atomic<int>  SKIF_FrameCount = 0;
int   addAdditionalFrames       = 0;

// D3D11 destroys released resources lazily, once the immediate context is flushed (otherwise the next Present). Anything
//   that releases one (the release queue, a thumbnail worker dropping its texture) sets this, and the main loop flushes
//     once before it goes to sleep, so the memory isn't kept until SKIF wakes up.
std::atomic<bool> SKIF_D3D11_FlushPending = false;
DWORD dwDwmPeriod               = 62500; // Assume 60 Hz (16 ms) by default
bool  SteamOverlayDisabled      = false;
bool  SKIF_MouseDragMoveAllowed = true;
ImRect SKIF_ImGui_CaptionArea; // Screen coordinates of the empty space between the tabs and the window buttons (double-click to maximize/restore)
bool  SKIF_ImGui_CaptionDoubleClicked = false; // Set by the window procedure when the caption area is double-clicked through the OS (HTCAPTION)
bool  SKIF_debuggerPresent      = false;
DWORD SKIF_startupTime          = 0; // Used as a basis of how long the initialization took
bool  SKIF_FirstPresentDone     = false; // Set by ImGui_ImplDX11_SwapBuffers ( ) on the first successful Present ( )
DWORD SKIF_firstFrameTime       = 0; // Used as a basis of how long the initialization took
HANDLE SteamProcessHandle       = NULL;

int32_t ImGuiToast::maxAssignedId = 0;

// Shell messages (registered window messages)
UINT SHELL_TASKBAR_RESTART        = 0; // TaskbarCreated
UINT SHELL_TASKBAR_BUTTON_CREATED = 0; // TaskbarButtonCreated

// A fixed size for the application window fixes the wobble that otherwise
//   occurs when switching between tabs as the size isn't dynamically calculated.

// --- App Mode (regular)
ImVec2 SKIF_vecRegularMode          = ImVec2 (0.0f, 0.0f);        // DPI-aware
ImVec2 SKIF_vecRegularModeDefault   = ImVec2 (1000.0f, 944.0f);   // Does not include the status bar // SKIF_fStatusBarHeight == 31.0f
ImVec2 SKIF_vecRegularModeAdjusted  = SKIF_vecRegularModeDefault; // Adjusted for status bar and tooltips (NO DPI scaling!)
// --- Service Mode
ImVec2 SKIF_vecServiceMode          = ImVec2 (0.0f, 0.0f);        // DPI-aware
ImVec2 SKIF_vecServiceModeDefault   = ImVec2 (415.0f, 305.0f);    // Default Service Mode size
// --- Horizontal Mode (used when regular mode is not available)
ImVec2 SKIF_vecHorizonMode          = ImVec2 (0.0f, 0.0f);        // DPI-aware
ImVec2 SKIF_vecHorizonModeDefault   = ImVec2 (1000.0f, 374.0f);   // Does not include the status bar (2024-01-20: 325 -> 375; 2024-05-19: 375 -> 374 to fix cover scaling at default size)
ImVec2 SKIF_vecHorizonModeAdjusted  = SKIF_vecHorizonModeDefault; // Adjusted for status bar and tooltips (NO DPI scaling!)
// --- Variables
ImVec2 SKIF_vecCurrentPosition      = ImVec2 (0.0f, 0.0f); // Gets updated after ImGui::EndFrame()
ImVec2 SKIF_vecCurrentMode          = ImVec2 (0.0f, 0.0f); // Gets updated after ImGui::EndFrame()
ImVec2 SKIF_vecCurrentModeNext      = ImVec2 (0.0f, 0.0f); // Holds the new expected size
ImVec2 SKIF_vecRestoredPosition     = ImVec2 (-1.0f, -1.0f); // Position of the window when it was last neither maximized nor minimized
ImVec2 SKIF_vecRestoredModeDPIUnaware = ImVec2 (0.0f, 0.0f); // DPI-unaware size of the window when it was last neither maximized nor minimized (regular/horizon mode)
float  SKIF_fStatusBarHeight        = 31.0f; // Status bar enabled // 33 ?
float  SKIF_fStatusBarDisabled      = 8.0f;  // Status bar disabled
float  SKIF_fStatusBarHeightTips    = 18.0f; // Disabled tooltips (two-line status bar)

// Custom Global Key States used for moving SKIF around using WinKey + Arrows
bool KeyWinKey = false;
int  SnapKeys  = 0;     // 2 = Left, 4 = Up, 8 = Right, 16 = Down

// GOG Galaxy stuff
std::wstring GOGGalaxy_Path        = L"";
std::wstring GOGGalaxy_Folder      = L"";
std::wstring GOGGalaxy_UserID      = L"";
bool         GOGGalaxy_Installed   = false;

bool     RepopulateGames           = false,
         RefreshHardwareTab        = false,
         RefreshSettingsTab        = false,
         SKIF_DisplaysOff          = false;
uint32_t SelectNewSKIFGame         = 0;

bool  HoverTipActive               = false;
DWORD HoverTipDuration             = 0;

// Notification icon stuff
static const GUID SKIF_NOTIFY_GUID = // {8142287D-5BC6-4131-95CD-709A2613E1F5}
{ 0x8142287d, 0x5bc6, 0x4131, { 0x95, 0xcd, 0x70, 0x9a, 0x26, 0x13, 0xe1, 0xf5 } };
#define SKIF_NOTIFY_ICON                    0x1330 // 4912
#define SKIF_NOTIFY_EXIT                    0x1331 // 4913
#define SKIF_NOTIFY_START                   0x1332 // 4914
#define SKIF_NOTIFY_STOP                    0x1333 // 4915
#define SKIF_NOTIFY_STARTWITHSTOP           0x1334 // 4916
#define SKIF_NOTIFY_RUN_UPDATER             0x1335 // 4917
#define WM_SKIF_NOTIFY_ICON      (WM_USER + 0x150) // 1360
bool SKIF_isTrayed = false;
NOTIFYICONDATA niData;
HMENU hMenu;

// Cmd line argument stuff
SKIF_Signals _Signal;

PopupState UpdatePromptPopup = PopupState_Closed;
UITab SKIF_Tab_Selected      = UITab_Library,
      SKIF_Tab_ChangeTo      = UITab_None;

// Variables related to the display SKIF is visible on
ImVec2  windowPos;
ImRect  windowRect       = ImRect(0.0f, 0.0f, 0.0f, 0.0f);
ImRect  monitor_extent   = ImRect(0.0f, 0.0f, 0.0f, 0.0f);

HMODULE hModSKIF     = nullptr;
HICON   hIcon        = nullptr;
#define GCL_HICON      (-14)

// Texture related locks to prevent driver crashes
concurrency::concurrent_queue <IUnknown*> SKIF_ResourcesToFree; // CComPtr <IUnknown>

float fBottomDist = 0.0f;

ID3D11Device*           SKIF_pd3dDevice           = nullptr;
ID3D11DeviceContext*    SKIF_pd3dDeviceContext    = nullptr;

// At launch SKIF starts on a WARP device (software rendering, quick to create), while the hardware device -- which
//   takes 100+ ms to create, mostly loading the display driver -- is created on another thread. Once that's ready,
//   ImGui_ImplDX11_NewFrame ( ) switches to it (SKIF_D3D11_AdoptPendingDevice). See CreateDeviceD3D ( ).
static std::atomic <bool>    SKIF_DeviceSwitchPending      = false;   // On WARP, waiting for the hardware device
static std::atomic <bool>    SKIF_PendingDeviceReady       = false;   // The hardware device below can be switched to
static ID3D11Device*         SKIF_pd3dPendingDevice        = nullptr;
static ID3D11DeviceContext*  SKIF_pd3dPendingDeviceContext = nullptr;
static std::atomic <bool>    SKIF_TexturesOnWARP           = false;   // A texture was created on WARP: reload after the switch
static DWORD                 SKIF_MainThreadId             = 0;
//ID3D11RenderTargetView* SKIF_g_mainRenderTargetView = nullptr;

// Forward declarations
bool                CreateDeviceD3D         (HWND hWnd);
void                CleanupDeviceD3D        (void);
static void         CleanupPendingDeviceD3D (void);
LRESULT WINAPI      SKIF_WndProc            (HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);
LRESULT WINAPI      SKIF_Notify_WndProc     (HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);
void                SKIF_Initialize         (LPWSTR lpCmdLine);
bool                SKIF_Shell_PromoteJumpListItem      (const std::wstring& arguments);
void                SKIF_Shell_PromoteJumpListItemAsync (const std::wstring& arguments);

// WM_COPYDATA: a launcher instance hands the jump list update of its launch over to the running instance (the arguments, UTF-16)
constexpr ULONG_PTR SKIF_CopyData_PromoteJumpListItem = 0x534B4A4C; // 'SKJL'

CHandle hInjectAck       (0); // Signalled when injection service should be stopped
CHandle hInjectAckEx     (0); // Signalled when a successful injection occurs (minimizes SKIF)
CHandle hInjectExitAckEx (0); // Signalled when an injected game exits (restores SKIF)

// Holds the DPI scaling of the window currently being built, 1.0f == 100%, 1.5f == 150%.
//   Updated per window by SKIF_ImGui_OnChangedViewport (per-monitor DPI), and identical to SKIF_ImGui_MainDPIScale
//     within the main window and between frames.
float SKIF_ImGui_GlobalDPIScale      = 1.0f;
// Holds the DPI scaling of the main window (SKIF_ImGui_hWnd), 1.0f == 100%, 1.5f == 150%.
float SKIF_ImGui_MainDPIScale        = 1.0f;
// Holds the DPI scaling that SKIF_vecCurrentMode was measured at (the main window's scale as of the last frame), so it can
//   be rescaled as (SKIF_vecCurrentMode / SKIF_ImGui_MainDPIScale_Last) * SKIF_ImGui_MainDPIScale, even if the DPI scaling
//     changed more than once since then. Always identical to SKIF_ImGui_MainDPIScale within ImGui::NewFrame()
float SKIF_ImGui_MainDPIScale_Last   = 1.0f;
//float SKIF_ImGui_GlobalDPIScale_New  = 1.0f;
float SKIF_ImGui_FontSizeDefault     = 18.0f; // 18.0F

std::string SKIF_StatusBarText = "";
std::string SKIF_StatusBarHelp = "";
HWND        SKIF_ImGui_hWnd    = NULL;
HWND        SKIF_Notify_hWnd   = NULL;

HWND  hWndOrigForeground;
HWND  hWndForegroundFocusOnExit = nullptr; // Game HWND as reported by Special K through WM_SKIF_EVENT_SIGNAL
DWORD pidForegroundFocusOnExit  = NULL;    // Used to hold the game process ID that SKIF launched

void SKIF_Shell_CreateNotifyIcon       (void);
void SKIF_Shell_CreateUpdateNotifyMenu (void);

bool SKIF_NotifyIconDeferred = false; // The notification icon is created by SKIF_OnStartupFinished ( )

static UINT SKIF_HardwareDeviceFlags = 0; // D3D11CreateDevice ( ) flags for the hardware device (see CreateDeviceD3D)

// Started on WARP: starts creating the hardware device on another thread (see SKIF_DeviceSwitchPending). Called once SKIF
//   has started: loading the display driver holds the Windows loader lock for 100-300 ms, which held up the main thread
//   creating and showing its window (that loads DLLs too) and every thread started meanwhile.
static void
SKIF_D3D11_StartHardwareDevice (void)
{
  static bool started = false;

  if (started || ! SKIF_DeviceSwitchPending.load ( ))
    return;

  started = true;

  const DWORD dwThreadCreated   = SKIF_Util_timeGetTime1 ( );
  const UINT  createDeviceFlags = SKIF_HardwareDeviceFlags;

  std::thread ([createDeviceFlags, dwThreadCreated]
  {
    DWORD dwStart = SKIF_Util_timeGetTime1 ( );

    SKIF_Util_SetThreadDescription (GetCurrentThread (), L"SKIF_D3D11DeviceWorker");

    // SKIF prefers the E-cores from now on, but this is still part of starting up
    SKIF_Util_SetThreadPrefersPCores ( );

    PLOG_VERBOSE << "Creating D3D11 device with driver type: Hardware (in the background, " << (dwStart - SKIF_startupTime)
                 << " ms after init; the thread started " << (dwStart - dwThreadCreated) << " ms after it was created)";

    const D3D_FEATURE_LEVEL
                      featureLevelArray [4] = {
      D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
      D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0
    };

    ID3D11Device*        pDevice = nullptr;
    ID3D11DeviceContext* pDevCtx = nullptr;
    D3D_FEATURE_LEVEL    level;

    HRESULT hrHardware = SKIF_DXGI_D3D11CreateDevice ( nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                                          createDeviceFlags, featureLevelArray,
                                                                      sizeof (featureLevelArray) / sizeof level,
                                                            D3D11_SDK_VERSION,
                                                                    &pDevice,
                                                                            &level,
                                                                    &pDevCtx);

    if (SUCCEEDED (hrHardware))
    {
      PLOG_DEBUG << "Created the hardware D3D11 device in " << (SKIF_Util_timeGetTime1 ( ) - dwStart) << " ms (" << (SKIF_Util_timeGetTime1 ( ) - SKIF_startupTime) << " ms after init).";

      SKIF_pd3dPendingDevice        = pDevice;
      SKIF_pd3dPendingDeviceContext = pDevCtx;
      SKIF_PendingDeviceReady.store (true);

      // Wake the main loop up, in case it's waiting for messages: it switches devices on its next frame
      if (SKIF_Notify_hWnd != NULL)
        PostMessage (SKIF_Notify_hWnd, WM_NULL, 0x0, 0x0);
    }

    else
    {
      PLOG_WARNING << "D3D11CreateDevice failed when using hardware. Staying on WARP...";

      // Threads waiting for the hardware device (SKIF_D3D11_GetDevice) continue on WARP
      SKIF_DeviceSwitchPending.store (false);
    }
  }).detach ( );
}

// Set once SKIF has started (see SKIF_OnStartupFinished)
bool SKIF_StartupFinished = false;

// The Direct3D DLLs (dxgi.dll, d3d11.dll, d3d10warp.dll) are loaded, and the first DXGI factory is created, on a thread
//   of their own as soon as SKIF starts, alongside the init. The first factory of the process takes ~7 ms (it sets up
//   the adapter enumeration), even with dxgi.dll loaded; CreateDeviceD3D ( ) takes it over the first time (DXGI
//   factories are thread-safe). [Startup] timing (verbose) logged by CreateDeviceD3D ( ).
static std::atomic <bool> SKIF_D3DDllPreloadDone      = false;
static DWORD              SKIF_D3DDllPreloadEndTime   = 0;       // SKIF_Util_timeGetTime1 ( ), set before ..Done
static double             SKIF_D3DDllPreloadMs        = 0.0;     // Set before ..Done
static double             SKIF_D3DDllPreloadFactoryMs = 0.0;     // Set before ..Done
static IDXGIFactory2*     SKIF_D3DDllPreloadFactory   = nullptr; // Set before ..Done; taken by CreateDeviceD3D ( )

// [Startup] timing (verbose) with sub-ms precision
static double
SKIF_StartupMs (std::chrono::steady_clock::time_point from, std::chrono::steady_clock::time_point to = std::chrono::steady_clock::now ( ))
{
  return std::round (std::chrono::duration <double, std::milli> (to - from).count ( ) * 10.0) / 10.0;
}

// [Startup] timing (verbose) of the ImGui platform/renderer callbacks until the first present: creating, sizing and
//   showing the window, creating its swapchain, and rendering and presenting the first frame. The wrappers stay
//   installed afterwards, but then only call the backend's function. (Round 13 also logged each window message
//   handled during them, which showed that Platform_UpdateWindow's ~8 ms was the window's first activation, but
//   logging every message added ~5 ms to the startup, so it was removed.)
#define SKIF_STARTUP_TIMED_CALLBACK(member, params, args)                                                          \
  static decltype (ImGuiPlatformIO::member) SKIF_StartupOrig_##member = nullptr;                                  \
  static void SKIF_StartupTimed_##member params                                                                    \
  {                                                                                                                \
    if (SKIF_FirstPresentDone)                                                                                     \
      return SKIF_StartupOrig_##member args;                                                                       \
    const auto start = std::chrono::steady_clock::now ( );                                                         \
    SKIF_StartupOrig_##member args;                                                                                \
    PLOG_VERBOSE << "[Startup] " #member " ( ) took " << SKIF_StartupMs (start) << " ms ("                         \
                 << (SKIF_Util_timeGetTime1 ( ) - SKIF_startupTime) << " ms after init).";                         \
  }

SKIF_STARTUP_TIMED_CALLBACK (Platform_CreateWindow,   (ImGuiViewport* vp),                    (vp))
SKIF_STARTUP_TIMED_CALLBACK (Platform_ShowWindow,     (ImGuiViewport* vp),                    (vp))
SKIF_STARTUP_TIMED_CALLBACK (Platform_UpdateWindow,   (ImGuiViewport* vp),                    (vp))
SKIF_STARTUP_TIMED_CALLBACK (Platform_SetWindowFocus, (ImGuiViewport* vp),                    (vp))
SKIF_STARTUP_TIMED_CALLBACK (Platform_SetWindowPos,   (ImGuiViewport* vp, ImVec2 v),          (vp, v))
SKIF_STARTUP_TIMED_CALLBACK (Platform_SetWindowSize,  (ImGuiViewport* vp, ImVec2 v),          (vp, v))
SKIF_STARTUP_TIMED_CALLBACK (Platform_SetWindowTitle, (ImGuiViewport* vp, const char* title), (vp, title))
SKIF_STARTUP_TIMED_CALLBACK (Renderer_CreateWindow,   (ImGuiViewport* vp),                    (vp))
SKIF_STARTUP_TIMED_CALLBACK (Renderer_SetWindowSize,  (ImGuiViewport* vp, ImVec2 v),          (vp, v))
SKIF_STARTUP_TIMED_CALLBACK (Renderer_SwapBuffers,    (ImGuiViewport* vp, void* arg),         (vp, arg))

// Rendering the first frame: submitting the draws. (Waiting here for the device to finish them was tried in round 10:
//   on WARP the drawing took ~10-13 ms and the present itself ~3 ms, but the wait's GetData ( ) polling, which flushes
//   each time, slowed WARP down and added several ms to the startup, so it was removed.)
static decltype (ImGuiPlatformIO::Renderer_RenderWindow) SKIF_StartupOrig_Renderer_RenderWindow = nullptr;
static void
SKIF_StartupTimed_Renderer_RenderWindow (ImGuiViewport* vp, void* arg)
{
  if (SKIF_FirstPresentDone)
    return SKIF_StartupOrig_Renderer_RenderWindow (vp, arg);

  const auto start = std::chrono::steady_clock::now ( );

  SKIF_StartupOrig_Renderer_RenderWindow (vp, arg);

  PLOG_VERBOSE << "[Startup] Renderer_RenderWindow ( ) took " << SKIF_StartupMs (start) << " ms submitting the draws"
               << ((vp->DrawData != nullptr) ? " (" + std::to_string (vp->DrawData->CmdLists.Size) + " draw lists, " + std::to_string (vp->DrawData->TotalVtxCount) + " vertices)" : "")
               << "; the device draws them during the Present ( ).";
}

static void
SKIF_StartupTimedCallbacks_Install (void)
{
  ImGuiPlatformIO& platform_io = ImGui::GetPlatformIO ( );

#define SKIF_STARTUP_INSTALL(member)                                \
  if (platform_io.member != nullptr)                                \
  {                                                                 \
    SKIF_StartupOrig_##member = platform_io.member;                 \
    platform_io.member        = &SKIF_StartupTimed_##member;        \
  }

  SKIF_STARTUP_INSTALL (Platform_CreateWindow)
  SKIF_STARTUP_INSTALL (Platform_ShowWindow)
  SKIF_STARTUP_INSTALL (Platform_UpdateWindow)
  SKIF_STARTUP_INSTALL (Platform_SetWindowFocus)
  SKIF_STARTUP_INSTALL (Platform_SetWindowPos)
  SKIF_STARTUP_INSTALL (Platform_SetWindowSize)
  SKIF_STARTUP_INSTALL (Platform_SetWindowTitle)
  SKIF_STARTUP_INSTALL (Renderer_CreateWindow)
  SKIF_STARTUP_INSTALL (Renderer_SetWindowSize)
  SKIF_STARTUP_INSTALL (Renderer_RenderWindow)
  SKIF_STARTUP_INSTALL (Renderer_SwapBuffers)

#undef SKIF_STARTUP_INSTALL
}

// Work that waits until SKIF has started, so that it doesn't delay the first frame. Called once the first frame has
//   been presented, or by a fallback timer if nothing is presented (e.g. started without showing the window).
//  - On hybrid CPUs SKIF prefers the E-cores, but only from now on: until then (D3D device, fonts, the first frames and
//    the first present, as well as the first library load) it uses all cores, as the user waits on it.
//  - The notification icon is created (when SKIF starts minimized or to the tray it is created right away instead).
//  - Started on WARP: the hardware device is created (SKIF_D3D11_StartHardwareDevice).
//  - The gamepad input thread is spawned (it loads XInput).
//  - SKIF_StartupFinished is set, after which the library tab registers the drop target (RegisterDragDrop) and starts
//    the icon and cover workers.
static void
SKIF_OnStartupFinished (void)
{
  static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( );
  static bool                   done        = false;

  if (done)
    return;

  done = true;

  SKIF_StartupFinished = true; // E.g. the drop target is registered, and the icon and cover workers start, from now on

  // Make sure a few more frames follow, so the library starts its icon and cover workers right away
  if (SKIF_Notify_hWnd != NULL)
    PostMessage (SKIF_Notify_hWnd, WM_SKIF_ICON, 0x0, 0x0);

  if (SKIF_Notify_hWnd != NULL)
    KillTimer (SKIF_Notify_hWnd, cIDT_TIMER_STARTUP);

  // Detected on a thread of its own at launch (waits for it if it hasn't finished)
  _registry._ProcessorHasECores = SKIF_Util_IsHybridCPU ( );

  // Set process preference to E-cores using only CPU sets, :)
  //  as affinity masks are inherited by child processes... :(
  if (_registry._ProcessorHasECores)
    SKIF_Util_SetProcessPrefersECores ( );

  // Started on WARP: create the hardware device now
  SKIF_D3D11_StartHardwareDevice ( );

  // Spawn the gamepad input thread: it loads XInput right away, which holds the loader lock for as long as it takes
  //   (up to ~65 ms with a custom XInput1_4.dll), and any other thread loading a DLL or starting up waits on it.
  //   Spawned this late, it can no longer stall the startup.
  static SKIF_GamePadInputHelper& _gamepad = SKIF_GamePadInputHelper::GetInstance ( );
  _gamepad.SpawnChildThread ( );

  if (SKIF_NotifyIconDeferred)
  {
    SKIF_NotifyIconDeferred = false;

    SKIF_Shell_CreateNotifyIcon       ();
    SKIF_Shell_CreateUpdateNotifyMenu ();
  }
}

static VOID CALLBACK
SKIF_StartupTimerProc (HWND hWnd, UINT Msg, UINT_PTR idEvent, DWORD dwTime)
{
  UNREFERENCED_PARAMETER (hWnd);
  UNREFERENCED_PARAMETER (Msg);
  UNREFERENCED_PARAMETER (idEvent);
  UNREFERENCED_PARAMETER (dwTime);

  PLOG_VERBOSE << "Nothing has been presented 5 seconds after startup; finishing startup now.";

  SKIF_OnStartupFinished ( );
}

void CALLBACK
SKIF_EfficiencyModeTimerProc (HWND hWnd, UINT Msg, UINT wParamIDEvent, DWORD dwTime)
{
  UNREFERENCED_PARAMETER (Msg);
  UNREFERENCED_PARAMETER (wParamIDEvent);
  UNREFERENCED_PARAMETER (dwTime);

  static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( );

  KillTimer (hWnd, cIDT_TIMER_EFFICIENCY);

  if (_registry.bEfficiencyMode && ! _registry._EfficiencyMode && ! SKIF_ImGui_IsFocused ( ))
  {
    _registry._EfficiencyMode = true;
    msgDontRedraw = true;

    PLOG_DEBUG << "Engaging efficiency mode";

    // Enable Efficiency Mode in Windows 11 (requires idle (low) priority + EcoQoS)
    SKIF_Util_SetProcessPowerThrottling (SKIF_Util_GetCurrentProcess(), 1);
    SetPriorityClass (SKIF_Util_GetCurrentProcess(), IDLE_PRIORITY_CLASS );

    // SKIF is idle and in the background: unload the grid view's thumbnails out of view now, rather than once their time
    //   is up (timers are slow in efficiency mode). Their textures are released after the next frames.
    if (SKIF_LibraryArtwork::Get ( ).UnloadThumbnailsOutOfView (true) > 0)
    {
      msgDontRedraw        = false;
      addAdditionalFrames += 3;
    }

    // Likewise the frames of an animated cover (they load again once it is hovered), and those kept loaded for the grid
    //   view (they load again from their cache once their tiles are shown)
    const bool releasedCover  = SKIF_LibraryArtwork::Get ( ).ReleaseAnimatedCover      ( );
    const bool releasedThumbs = SKIF_LibraryArtwork::Get ( ).ReleaseAnimatedThumbnails ( );

    if (releasedCover || releasedThumbs)
    {
      msgDontRedraw        = false;
      addAdditionalFrames += 3;
    }
  }
}

// Flushes the immediate context if resources were released since the last flush (SKIF_D3D11_FlushPending), so the
//   memory of released resources is reclaimed while SKIF sleeps. In efficiency mode (idle in the background) it also gives
//     back the memory the driver keeps for reuse, as Microsoft recommends for apps going idle (IDXGIDevice3::Trim, Windows
//       8.1+; ClearState first, as documented). The next frame sets up its render state again.
static void
_FlushReleasedResources (void)
{
  static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( );

  if (SKIF_pd3dDeviceContext == nullptr || ! SKIF_D3D11_FlushPending.exchange (false))
    return;

  SKIF_pd3dDeviceContext->Flush ( );

  if (_registry._EfficiencyMode)
  {
    CComPtr   <ID3D11Device> pDevice;
    SKIF_pd3dDeviceContext->GetDevice (&pDevice.p);

    CComQIPtr <IDXGIDevice3> pDXGIDevice3 (pDevice);

    if (pDXGIDevice3 != nullptr)
    {
      SKIF_pd3dDeviceContext->ClearState ( );
      pDXGIDevice3->Trim ( );

      PLOG_VERBOSE << "Trimmed the graphics memory of the device (efficiency mode)";
    }
  }
}

void
SKIF_Startup_SetGameAsForeground (void)
{
  // Exit if there is nothing to actually do
  if (pidForegroundFocusOnExit  == NULL ||
      hWndForegroundFocusOnExit == nullptr)
    return;

  DWORD _pid = 0;

  if (hWndForegroundFocusOnExit != nullptr &&
      hWndForegroundFocusOnExit == GetForegroundWindow ())
  {
    // This is a nop, bail-out before screwing things up even more
    PLOG_VERBOSE << "hWndForegroundFocusOnExit is the foreground window already";
    return;
  }

  if (GetWindowThreadProcessId (GetForegroundWindow (), &_pid))
  {
    if (_pid == pidForegroundFocusOnExit)
    {
      // This is a nop, bail-out before screwing things up even more
      PLOG_VERBOSE << "pidForegroundFocusOnExit is the foreground window already";
      return;
    }
  }

  if (SKIF_ImGui_hWnd != NULL &&
      SKIF_ImGui_hWnd == GetForegroundWindow ( ))
    PLOG_VERBOSE << "SKIF_ImGui_hWnd is the foreground window";

  if (SKIF_Notify_hWnd != NULL &&
      SKIF_Notify_hWnd == GetForegroundWindow ( ))
    PLOG_VERBOSE << "SKIF_Notify_hWnd is the foreground window";

  PLOG_INFO << "Attempting to find game window to set as foreground...";

  // Primary approach -- use the HWND reported by Special K
  if (hWndForegroundFocusOnExit != nullptr)
  {
    if (GetWindowThreadProcessId (hWndForegroundFocusOnExit,  &_pid) &&
                                   pidForegroundFocusOnExit == _pid)
    {
      if (IsWindowVisible (hWndForegroundFocusOnExit))
      {
        PLOG_INFO << "Special K reported a game window, setting as foreground...";
        if (! SetForegroundWindow (hWndForegroundFocusOnExit))
          PLOG_WARNING << "SetForegroundWindow ( ) failed!";
      }

      return;
    }
  }

  // Fallback approach -- attempt to find a window belonging to the process
  EnumWindows ( []( HWND   hWnd,
                    LPARAM lParam ) -> BOOL
  {
    DWORD                                _pid = 0;
    if (GetWindowThreadProcessId (hWnd, &_pid))
    {
      if (_pid != NULL &&
          _pid == (DWORD)lParam)
      {
        PLOG_INFO << "Found game window, setting as foreground...";

        // Try to make this awful thing more reliable, by narrowing down the candidates to
        //   windows that show up in the taskbar when they're activated.
        LONG_PTR dwExStyle =
          GetWindowLongPtrW (hWnd, GWL_EXSTYLE);

        // If it doesn't have this style, then don't set it foreground.
        if (dwExStyle & WS_EX_APPWINDOW)
        {
          if (IsWindowVisible (hWnd))
          {
            if (! SetForegroundWindow (hWnd))
              PLOG_WARNING << "SetForegroundWindow ( ) failed!";
          }

          return FALSE; // Stop enumeration
        }
      }
    }
    return TRUE;
  }, (LPARAM)pidForegroundFocusOnExit);
}

void
SKIF_Startup_ProcessCmdLineArgs (LPWSTR lpCmdLine)
{
  // A Special K plug-in opened from Explorer: its path sets none of the signals
  //   below (a folder named Temp would otherwise read as "Start Temp"). It is installed in a window of its own,
  //     also while SKIF is running, so no running instance is looked for
  if (StrStrIW (lpCmdLine, L".skplugin") != NULL)
  {
    _Signal.PlugInPackage = TRUE;
    return;
  }

  _Signal.Start =
    StrStrIW (lpCmdLine, L"Start")       != NULL;

  _Signal.Temporary =
    StrStrIW (lpCmdLine, L"Temp")        != NULL;

  _Signal.Stop =
    StrStrIW (lpCmdLine, L"Stop")        != NULL;

  _Signal.Quit =
    StrStrIW (lpCmdLine, L"Quit")        != NULL;

  _Signal.Minimize =
    StrStrIW (lpCmdLine, L"Minimize")    != NULL;

  _Signal.AddSKIFGame =
    StrStrIW (lpCmdLine, L"AddGame=")    != NULL;

  _Signal.LauncherURI =
    StrStrIW (lpCmdLine, L"SKIF_URI=")   != NULL;

  _Signal._RemoveSteamAppIDtxt =
    StrStrIW (lpCmdLine, L"SKIF_SteamAppIDtxt=0") != NULL;

  _Signal.CheckForUpdates =
    StrStrIW (lpCmdLine, L"RunUpdater")  != NULL;

  _Signal.ServiceMode =
    StrStrIW (lpCmdLine, L"ServiceMode") != NULL;

  // Both AddSKIFGame, SKIF_URI, and Launcher can include .exe in
  //   the argument so only set Launcher if the others are false.
  if (! _Signal.AddSKIFGame &&
      ! _Signal.LauncherURI)
        _Signal.Launcher =
      StrStrIW (lpCmdLine, L".exe")     != NULL;

  // Check if we are dealing with a .bat target
  if (! _Signal.Launcher &&
      StrStrIW (lpCmdLine, L".bat")     != NULL)
        _Signal.Launcher    =
        _Signal.LauncherBAT = true;

  // The running SKIF to hand the command line over to: not an instance installing a plug-in, which is a window of its
  //   own (its notification window has a title of its own) that quits once done
  HWND hWndInstance = NULL;

  while ((hWndInstance = FindWindowExW (NULL, hWndInstance, SKIF_NotifyIcoClass, nullptr)) != NULL)
  {
    wchar_t                                 wszTitle [64] = { };
    InternalGetWindowText (hWndInstance,    wszTitle, 64);

    if (wcscmp (wszTitle, SKIF_NotifyIcoTitlePlugIn) != 0)
      break;
  }

  _Signal._RunningInstance = hWndInstance;
}

// Special K plug-ins (.skplugin), opened from Explorer (see utility/skplugin.h): installed by this instance, in a window
//   of its own (also while SKIF is running), which quits once done
void
SKIF_Startup_OpenPlugIn (LPWSTR lpCmdLine)
{
  std::filesystem::path file;

  int     argc = 0;
  LPWSTR* argv = CommandLineToArgvW (lpCmdLine, &argc);

  for (int i = 0; argv != nullptr && i < argc; i++)
  {
    if (StrStrIW (argv [i], L".skplugin") != NULL)
      file = argv [i];
  }

  if (argv != nullptr)
    LocalFree (argv);

  // A file that is not there is reported by the installer, in SKIF's window
  std::error_code ec;

  file = std::filesystem::absolute (file, ec);

  // The main loop installs it once the library is in (SKIF_PlugIn_ProcessPending)
  SKIF_PlugIn_Queue (file);
}

// Opens .skplugin files with SKIF, for the current user
void
SKIF_Startup_RegisterPlugInType (void)
{
  wchar_t wszExe [MAX_PATH + 2] = { };
  GetModuleFileNameW (nullptr, wszExe, MAX_PATH);

  const std::wstring command = SK_FormatStringW (LR"("%ws" "%%1")", wszExe);
  const std::wstring icon    = SK_FormatStringW (LR"("%ws",0)",     wszExe);

  struct value_s { const wchar_t* key; const wchar_t* data; };

  const value_s values [] = {
    { LR"(Software\Classes\.skplugin)",                         L"SKIF.PlugIn"       },
    { LR"(Software\Classes\SKIF.PlugIn)",                       L"Special K Plug-In" },
    { LR"(Software\Classes\SKIF.PlugIn\DefaultIcon)",           icon.c_str ( )       },
    { LR"(Software\Classes\SKIF.PlugIn\shell\open\command)",    command.c_str ( )    }
  };

  bool changed = false;

  for (const auto& v : values)
  {
    wchar_t current [MAX_PATH * 2] = { };
    DWORD   size                   = sizeof (current);

    if (ERROR_SUCCESS == RegGetValueW (HKEY_CURRENT_USER, v.key, nullptr, RRF_RT_REG_SZ, nullptr, current, &size) &&
        wcscmp (current, v.data) == 0)
      continue;

    HKEY hKey = nullptr;

    if (ERROR_SUCCESS == RegCreateKeyExW (HKEY_CURRENT_USER, v.key, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &hKey, nullptr))
    {
      RegSetValueExW (hKey, nullptr, 0, REG_SZ, (const BYTE *)v.data, (DWORD)((wcslen (v.data) + 1) * sizeof (wchar_t)));
      RegCloseKey    (hKey);

      changed = true;
    }
  }

  if (changed)
  {
    PLOG_INFO << "Registered the .skplugin file type";
    SHChangeNotify (SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
  }
}

void
SKIF_Startup_AddGame (LPWSTR lpCmdLine)
{
  if (! _Signal.AddSKIFGame)
    return;

  PLOG_INFO << "Adding custom game to SKIF...";

  // O:\WindowsApps\DevolverDigital.MyFriendPedroWin10_1.0.6.0_x64__6kzv4j18v0c96\MyFriendPedro.exe

  std::wstring cmdLine        = std::wstring(lpCmdLine);
  std::wstring cmdLineArgs    = cmdLine;
  std::wstring workingDir     = L"";

  // Transform to lowercase
  std::wstring cmdLineLower   = SKIF_Util_ToLowerW (cmdLine);

  std::wstring splitPos1Lower = L"addgame="; // Start split
  std::wstring splitEXELower  = L".exe";     // Stop split (exe)
  std::wstring splitLNKLower  = L".lnk";     // Stop split (lnk)

  // Exclude anything before "addgame=", if any
  cmdLine = cmdLine.substr(cmdLineLower.find(splitPos1Lower) + splitPos1Lower.length());

  // First position is a space -- skip that one
  if (cmdLine.find(L" ") == 0)
    cmdLine = cmdLine.substr(1);

  // First position is a quotation mark -- we need to strip those
  if (cmdLine.find(L"\"") == 0)
    cmdLine = cmdLine.substr(1, cmdLine.find(L"\"", 1) - 1) + cmdLine.substr(cmdLine.find(L"\"", 1) + 1, std::wstring::npos);

  // Update lowercase
  cmdLineLower   = SKIF_Util_ToLowerW (cmdLine);

  // If .exe is part of the string
  if (cmdLineLower.find(splitEXELower) != std::wstring::npos)
  {
    // Extract proxied arguments, if any
    cmdLineArgs = cmdLine.substr(cmdLineLower.find(splitEXELower) + splitEXELower.length());

    // Exclude anything past ".exe"
    cmdLine = cmdLine.substr(0, cmdLineLower.find(splitEXELower) + splitEXELower.length());
  }

  // If .lnk is part of the string
  else if (cmdLineLower.find(splitLNKLower) != std::wstring::npos)
  {
    // Exclude anything past ".lnk" since we're reading the arguments from the shortcut itself
    cmdLine = cmdLine.substr(0, cmdLineLower.find(splitLNKLower) + splitLNKLower.length());

    WCHAR wszTarget    [MAX_PATH + 2] = { };
    WCHAR wszWorkingDir[MAX_PATH + 2] = { };
    WCHAR wszArguments [    1024 + 2] = { };

    SKIF_Util_ResolveShortcut (SKIF_ImGui_hWnd, cmdLine.c_str(), wszTarget, wszArguments, wszWorkingDir, MAX_PATH * sizeof (WCHAR), sizeof (wszArguments));

    cmdLine     = std::wstring(wszTarget);
    cmdLineArgs = std::wstring(wszArguments);
    workingDir  = std::wstring(wszWorkingDir);
  }

  // Clear var if no valid path was found
  else {
    cmdLine.clear();
  }

  // Only proceed if we have an actual valid path
  if (cmdLine.length() > 0)
  {
    // First position of the arguments is a space -- skip that one
    if (cmdLineArgs.find(L" ") == 0)
      cmdLineArgs = cmdLineArgs.substr(1);

    extern int          SKIF_AddCustomAppID         (std::wstring name, std::wstring exePath, std::wstring args, std::wstring workingPath);

    if (PathFileExists (cmdLine.c_str()))
    {
      std::wstring productName = SKIF_Util_GetProductName (cmdLine.c_str());

      if (productName == L"")
        productName = std::filesystem::path (cmdLine).replace_extension().filename().wstring();

      SelectNewSKIFGame = (uint32_t)SKIF_AddCustomAppID (productName, cmdLine, cmdLineArgs, workingDir);

      // If a running instance of SKIF already exists, terminate this one as it has served its purpose
      if (SelectNewSKIFGame > 0 && _Signal._RunningInstance != 0)
      {
        SendMessage (_Signal._RunningInstance, WM_SKIF_REFRESHGAMES, SelectNewSKIFGame, 0x0);
        PLOG_DEBUG << "Terminating due to one of these contions were found to be true:";
        PLOG_DEBUG << "SelectNewSKIFGame > 0: "  << (SelectNewSKIFGame  > 0);
        PLOG_DEBUG << "hwndAlreadyExists != 0: " << (_Signal._RunningInstance != 0);
        ExitProcess (0x0);
      }
    }

    else {
      PLOG_ERROR << "Non-valid path detected: " << cmdLine;
    }
  }

  else {
    PLOG_ERROR << "Non-valid string detected: " << lpCmdLine;
  }
}

// The environment variables of the launch (SKIF_Env=), e.g. from a jump list item of a launch option that sets them
static SKIF_EnvVars::List SKIF_Startup_LauncherEnv;

// The command line of the launch, to find the jump list item it was started from (see SKIF_Startup_PromoteJumpListItem)
static std::wstring       SKIF_Startup_LauncherCmdLine;

// An Xbox Instant Play launch (SKIF_XboxApp=), e.g. from a jump list item: the package and the index of its application
static std::wstring       SKIF_Startup_XboxPackageFamily;
static int                SKIF_Startup_XboxAppIndex = 0;

void
SKIF_Startup_LaunchGamePreparation (LPWSTR lpCmdLine)
{
  if (! _Signal.Launcher)
    return;

  SKIF_Startup_LauncherCmdLine = lpCmdLine;

  PLOG_INFO << "Preparing game path, launch options, and working directory...";

  static SKIF_CommonPathsCache& _path_cache = SKIF_CommonPathsCache::GetInstance ( );
  static SKIF_InjectionContext& _inject     = SKIF_InjectionContext::GetInstance ( );

  std::wstring cmdLine        = std::wstring(lpCmdLine);
  std::wstring delimiter      = (_Signal.LauncherBAT) ? L".bat" : L".exe"; // split lpCmdLine at the .bat/.exe

  // First position is a quotation mark -- we need to strip those
  if (cmdLine.find(L"\"") == 0)
    cmdLine = cmdLine.substr(1, cmdLine.find(L"\"", 1) - 1) + cmdLine.substr(cmdLine.find(L"\"", 1) + 1, std::wstring::npos);

  // Transform to lowercase
  std::wstring cmdLineLower = SKIF_Util_ToLowerW (cmdLine);

  // Extract the SKIF_SteamAppID cmd line argument
  const std::wstring argSKIF_SteamAppID = L"skif_steamappid=";
  size_t posSKIF_SteamAppID_start       = cmdLineLower.find (argSKIF_SteamAppID);
  std::wstring steamAppId               = L"";

  if (posSKIF_SteamAppID_start != std::wstring::npos)
  {
    size_t
      posSKIF_SteamAppID_end    = cmdLineLower.find (L" ", posSKIF_SteamAppID_start);

    if (posSKIF_SteamAppID_end == std::wstring::npos)
      posSKIF_SteamAppID_end    = cmdLineLower.length ( );

    // Length of the substring to remove
    posSKIF_SteamAppID_end -= posSKIF_SteamAppID_start;

    steamAppId = cmdLineLower.substr(posSKIF_SteamAppID_start + argSKIF_SteamAppID.length ( ), posSKIF_SteamAppID_end - argSKIF_SteamAppID.length ( ));

    // Remove substring from the original variables
    cmdLine     .erase (posSKIF_SteamAppID_start, posSKIF_SteamAppID_end);
    cmdLineLower.erase (posSKIF_SteamAppID_start, posSKIF_SteamAppID_end);
  }

  // Extract the SKIF_SteamAppIDtxt=0 cmd line argument
  const std::wstring argSKIF_SteamAppIDtxt = L"skif_steamappidtxt=0";
  size_t posSKIF_SteamAppIDtxt_start       = cmdLineLower.find (argSKIF_SteamAppIDtxt);

  if (posSKIF_SteamAppIDtxt_start != std::wstring::npos)
  {
    size_t
      posSKIF_SteamAppIDtxt_end    = cmdLineLower.find (L" ", posSKIF_SteamAppIDtxt_start);

    if (posSKIF_SteamAppIDtxt_end == std::wstring::npos)
      posSKIF_SteamAppIDtxt_end    = cmdLineLower.length ( );

    // Length of the substring to remove
    posSKIF_SteamAppIDtxt_end -= posSKIF_SteamAppIDtxt_start;

    // Remove substring from the original variables
    cmdLine     .erase (posSKIF_SteamAppIDtxt_start, posSKIF_SteamAppIDtxt_end);
    cmdLineLower.erase (posSKIF_SteamAppIDtxt_start, posSKIF_SteamAppIDtxt_end);
  }

  // Extract the SKIF_Env cmd line argument (environment variables of the launch, see SKIF_EnvVars::ToCommandLine).
  //   Its value is case-sensitive, so it is read from the original command line (both have the same length)
  const std::wstring argSKIF_Env = L"skif_env=";
  size_t posSKIF_Env_start       = cmdLineLower.find (argSKIF_Env);

  if (posSKIF_Env_start != std::wstring::npos)
  {
    size_t
      posSKIF_Env_end    = cmdLineLower.find (L" ", posSKIF_Env_start);

    if (posSKIF_Env_end == std::wstring::npos)
      posSKIF_Env_end    = cmdLineLower.length ( );

    // Length of the substring to remove
    posSKIF_Env_end -= posSKIF_Env_start;

    const std::wstring encoded = cmdLine.substr (posSKIF_Env_start + argSKIF_Env.length ( ), posSKIF_Env_end - argSKIF_Env.length ( ));

    if (! SKIF_EnvVars::FromCommandLine (encoded, SKIF_Startup_LauncherEnv))
      PLOG_ERROR << "Could not read the environment variables of the SKIF_Env cmd line argument!";

    // Remove substring from the original variables
    cmdLine     .erase (posSKIF_Env_start, posSKIF_Env_end);
    cmdLineLower.erase (posSKIF_Env_start, posSKIF_Env_end);
  }

  // Extract the SKIF_XboxApp cmd line argument (an Xbox Instant Play launch, e.g. from a jump list item; see
  //   app_record_xbox_s::Launch): <PackageFamilyName>!<index of the application in appxmanifest.xml>. Read from the
  //     original command line as well, to keep the case of the package family name
  const std::wstring argSKIF_XboxApp = L"skif_xboxapp=";
  size_t posSKIF_XboxApp_start       = cmdLineLower.find (argSKIF_XboxApp);

  if (posSKIF_XboxApp_start != std::wstring::npos)
  {
    size_t
      posSKIF_XboxApp_end    = cmdLineLower.find (L" ", posSKIF_XboxApp_start);

    if (posSKIF_XboxApp_end == std::wstring::npos)
      posSKIF_XboxApp_end    = cmdLineLower.length ( );

    // Length of the substring to remove
    posSKIF_XboxApp_end -= posSKIF_XboxApp_start;

    const std::wstring value     = cmdLine.substr (posSKIF_XboxApp_start + argSKIF_XboxApp.length ( ), posSKIF_XboxApp_end - argSKIF_XboxApp.length ( ));
    const size_t       separator = value.rfind (L'!');

    if (separator != std::wstring::npos && separator > 0)
    {
      SKIF_Startup_XboxPackageFamily = value.substr (0, separator);
      SKIF_Startup_XboxAppIndex      = _wtoi (value.c_str ( ) + separator + 1);
    }

    else
      PLOG_ERROR << "Could not read the SKIF_XboxApp cmd line argument: " << value;

    // Remove substring from the original variables
    cmdLine     .erase (posSKIF_XboxApp_start, posSKIF_XboxApp_end);
    cmdLineLower.erase (posSKIF_XboxApp_start, posSKIF_XboxApp_end);
  }

  // Extract the target path and any proxied command line arguments
  std::wstring path           = cmdLine.substr(0, cmdLineLower.find(delimiter) + delimiter.length());                        // path
  std::wstring proxiedCmdLine = cmdLine.substr(   cmdLineLower.find(delimiter) + delimiter.length(), cmdLineLower.length()); // proxied command line

  SKIF_Util_TrimSpacesW (proxiedCmdLine);

  std::wstring workingDirectory = _path_cache.skif_workdir_org;

  // Fall back to using the folder of the game executable if the original working directory fails a few simple checks
  if (workingDirectory.empty() || _wcsicmp (_path_cache.skif_workdir_org, _path_cache.skif_workdir) == 0 || workingDirectory.find(L"system32") != std::wstring::npos)
    workingDirectory = std::filesystem::path(path).parent_path().wstring();

  // Path does not seem to be absolute -- add the current working directory in front of the path
  if (path.find(L"\\") == std::wstring::npos)
    path = SK_FormatStringW (LR"(%ws\%ws)", workingDirectory.c_str(), path.c_str()); //orgWorkingDirectory.wstring() + L"\\" + path;

  PLOG_INFO                               << "Executable:        " << path;
  PLOG_INFO_IF (! proxiedCmdLine.empty()) << "Command Line Args: " << proxiedCmdLine;
  PLOG_INFO                               << "Working Directory: " << workingDirectory;

  if (PathFileExists (path.c_str()))
  {
    _Signal._GamePath        = path;
    _Signal._GameArgs        = proxiedCmdLine;
    _Signal._GameWorkDir     = workingDirectory;
    if (! steamAppId.empty())
      _Signal._SteamAppID    = steamAppId;

    // Per-executable and per-folder launch behaviors (registry, and the legacy SpecialK.deny / SpecialK.admin files),
    //   and the blacklists; see SKIF_InjectionContext::ResolveServiceFor
    //     The Steam client sets the SteamAppId environment variable for what it launches (SKIF %COMMAND%)
    std::wstring gameSteamAppId = steamAppId;

    if (gameSteamAppId.empty ( ))
    {
      wchar_t wszSteamAppId [32] = { };
      const DWORD len = GetEnvironmentVariableW (L"SteamAppId", wszSteamAppId, ARRAYSIZE (wszSteamAppId));

      if (len > 0 && len < ARRAYSIZE (wszSteamAppId))
        gameSteamAppId = wszSteamAppId;
    }

    const SKIF_InjectionContext::ServiceDecision decision =
      _inject.ResolveServiceFor (path, gameSteamAppId);

    // The launch behaviors can have the service used anyway (e.g. for a blocked launcher, so the game it starts
    //   gets Special K). Special K stays disabled for the executable itself, so it is then not whitelisted either.
    PLOG_INFO_IF (decision.ignoreBlacklist) << "The service will be used as the launch behavior is set to ignore the blacklist.";

    _Signal._DoNotUseService = (! decision.useService);

    if (! _Signal._DoNotUseService)
    {
      // Whitelist the path if it haven't been already
      if (! decision.isBlacklisted ( ))
        _inject.WhitelistPath (SK_WideCharToUTF8(path));

      // Special K itself does not read the launch behaviors: make sure it stays inactive, also without a SpecialK.deny file
      else if (decision.isLocalBlacklisted)
        _inject.BlacklistExecutable (path);

      _Signal._ElevatedService = decision.elevated;
    }

    _Signal._AutoStopBehavior = decision.autoStopBehavior;

    // The registry, or a game known to require it, can request the removal as well (an explicit SKIF_SteamAppIDtxt=0 always removes it)
    if (decision.removeSteamAppIDtxt)
      _Signal._RemoveSteamAppIDtxt = TRUE;

    // The user wants us to remove any steam_appid.txt file that might be present in the working directory
    if (_Signal._RemoveSteamAppIDtxt)
    {
      std::wstring steamAppIdTxt = SK_FormatStringW (L"%s\\steam_appid.txt",
                                                      std::filesystem::path(path).parent_path().wstring().c_str()                  // full path to parent folder
      );

      if (PathFileExists (steamAppIdTxt.c_str()))
      {
        PLOG_INFO << "Found steam_appid.txt in the working directory; attempting to delete.";

        if (! DeleteFile (steamAppIdTxt.c_str()))
          PLOG_ERROR << "Failed to delete steam_appid.txt: " << SKIF_Util_GetErrorAsWStr ( );
      }
    }
  }

  else {
    PLOG_ERROR << "Non-valid path detected: " << path;

    ExitProcess (0x0);
  }
}

void
SKIF_Startup_LaunchURIPreparation (LPWSTR lpCmdLine)
{
  if (! _Signal.LauncherURI)
    return;

  SKIF_Startup_LauncherCmdLine = lpCmdLine;

  PLOG_INFO << "Preparing the shell execute call...";

  if (! _Signal.Start)
    _Signal._DoNotUseService = true;

  static SKIF_CommonPathsCache& _path_cache = SKIF_CommonPathsCache::GetInstance ( );
  //static SKIF_InjectionContext& _inject     = SKIF_InjectionContext::GetInstance ( );

  std::wstring cmdLine      = std::wstring     (lpCmdLine);
  std::wstring cmdLineLower = SKIF_Util_ToLowerW (cmdLine);

  const std::wstring argSKIF_URI = L"skif_uri=";
  std::wstring argSKIF_URI_found = L"";
  size_t posArgumentStart        = cmdLineLower.find (argSKIF_URI);

  // Extract the SKIF_XXX cmd line argument
  if (posArgumentStart != std::wstring::npos)
  {
    size_t
      posArgumentEnd = cmdLineLower.find (L" ", posArgumentStart);

    if (posArgumentEnd == std::wstring::npos)
      posArgumentEnd = cmdLineLower.length ( );

    // Length of the substring to remove
    posArgumentEnd -= posArgumentStart;

    argSKIF_URI_found = cmdLine.substr(posArgumentStart + argSKIF_URI.length ( ), posArgumentEnd);

    // Remove substring from the original variables
    cmdLine     .erase (posArgumentStart, posArgumentEnd);
    cmdLineLower.erase (posArgumentStart, posArgumentEnd);
  }

  if (! argSKIF_URI_found.empty())
  {
    PLOG_INFO << "URI: " << argSKIF_URI_found;

    _Signal._GamePath = argSKIF_URI_found;

    // If we are dealing with an executable path, also find a working directory
    if (StrStrIW (argSKIF_URI_found.c_str(), L".exe") != NULL)
    {
      std::wstring workingDirectory = _path_cache.skif_workdir_org;

      // Fall back to using the folder of the game executable if the original working directory fails a few simple checks
      if (workingDirectory.empty() || _wcsicmp (_path_cache.skif_workdir_org, _path_cache.skif_workdir) == 0 || workingDirectory.find(L"system32") != std::wstring::npos)
        workingDirectory = std::filesystem::path (argSKIF_URI_found).parent_path().wstring();

      _Signal._GameWorkDir = workingDirectory;

      // Per-executable and per-folder launch behaviors (registry; see utility/launch_behaviors.h)
      if (PathFileExistsW (argSKIF_URI_found.c_str()))
      {
        using Service   = SKIF_LaunchBehaviors::Service;
        using Elevation = SKIF_LaunchBehaviors::Elevation;

        SKIF_LaunchBehaviors::Resolved behaviors =
          SKIF_LaunchBehaviors::Resolve (argSKIF_URI_found);

        if (behaviors.service == Service::Blocked)
          _Signal._DoNotUseService = true;

        _Signal._ElevatedService  = (behaviors.elevation == Elevation::Elevated);
        _Signal._AutoStopBehavior = static_cast <int> (behaviors.autoStop);
      }
    }
  }

  else {
    PLOG_ERROR << "Non-valid URI detected: " << cmdLine;

    ExitProcess (0x0);
  }
}

void
SKIF_Startup_LaunchGameService (void)
{
  if (_Signal._GamePath.empty())
    return;

  static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( );
  static SKIF_InjectionContext& _inject     = SKIF_InjectionContext::GetInstance ( );

  if (_Signal._DoNotUseService)
  {
    // 2023-11-14: I am unsure how effective _inject.bCurrentState is here...
    //             Is it even accurate at this point in time? // Aemony
    if (_Signal._RunningInstance && (_inject.bCurrentState || _Signal.LauncherURI))
    {
      PLOG_INFO << "Stopping injection service...";
      SendMessage (_Signal._RunningInstance, WM_SKIF_STOP, 0x0, 0x0);
    }
  }

  else {
    PLOG_INFO << "Suppressing the initial 'Please launch a game to continue' notification...";
    _registry._SuppressServiceNotification = true;

    PLOG_INFO << "Starting injection service...";

    if (_Signal._RunningInstance)
      SendMessage (_Signal._RunningInstance, WM_SKIF_LAUNCHER, _Signal._ElevatedService, _Signal._AutoStopBehavior);

    else if (! _inject.bCurrentState)
    {
      // "Never" keeps the service running, so do not wait for it to stop before exiting
      _registry._ExitOnInjection = (_Signal._AutoStopBehavior != 3);
      _inject._StartStopInject (false, true, _Signal._ElevatedService, _Signal._AutoStopBehavior);
    }
  }
}


// Moves the jump list item the launch was started from to the top of the Recent category (see utility/jumplist.h).
//   A launcher instance often exits right after starting the game, so if SKIF is already running, the update is handed over to
//     that instance, which sticks around. Otherwise (or if it does not take it, e.g. an elevated instance) it is done right here,
//       and finished before this instance can exit.
static void
SKIF_Startup_PromoteJumpListItem (void)
{
  if (SKIF_Startup_LauncherCmdLine.empty ( ))
    return;

  if (_Signal._RunningInstance != NULL)
  {
    COPYDATASTRUCT
      cds        = { };
      cds.dwData = SKIF_CopyData_PromoteJumpListItem;
      cds.cbData = static_cast <DWORD> ((SKIF_Startup_LauncherCmdLine.length ( ) + 1) * sizeof (wchar_t));
      cds.lpData = (PVOID) SKIF_Startup_LauncherCmdLine.c_str ( );

    DWORD_PTR dwResult = 0;

    if (SendMessageTimeoutW (_Signal._RunningInstance, WM_COPYDATA, 0x0, (LPARAM) &cds, SMTO_ABORTIFHUNG | SMTO_BLOCK, 2000, &dwResult) &&
        dwResult == TRUE)
    {
      PLOG_INFO << "Handed the jump list update over to the running instance.";
      return;
    }

    PLOG_WARNING << "The running instance did not take the jump list update, so it is done by this instance.";
  }

  SKIF_Shell_PromoteJumpListItem (SKIF_Startup_LauncherCmdLine);
}

void
SKIF_Startup_LaunchGame (void)
{
  if (_Signal._GamePath.empty())
    return;

  PLOG_INFO                                    << "Launching executable : " << _Signal._GamePath;
  PLOG_INFO_IF(! _Signal._GameWorkDir.empty()) << "   Working directory : " << _Signal._GameWorkDir;
  PLOG_INFO_IF(! _Signal._GameArgs   .empty()) << "           Arguments : " << _Signal._GameArgs;

  std::map <std::wstring, std::wstring> overrides;

  if (! _Signal._SteamAppID.empty ( ))
  {
    PLOG_INFO << "        Steam App ID : " << _Signal._SteamAppID;
    overrides.emplace (L"SteamAppId",  _Signal._SteamAppID);
    overrides.emplace (L"SteamGameId", _Signal._SteamAppID);
  }

  // Xbox Instant Play (SKIF_XboxApp=, e.g. a jump list item): the executable is started within its package through
  //   PowerShell, the same way the library does it. PowerShell reads appxmanifest.xml from the working directory, which
  //     is the closest folder above the executable that has one. As in the library, neither environment variables nor
  //       arguments are passed on.
  if (! SKIF_Startup_XboxPackageFamily.empty ( ))
  {
    std::wstring workDir = _Signal._GameWorkDir;

    for (std::filesystem::path folder  = std::filesystem::path (_Signal._GamePath).parent_path ( );
                               folder.has_relative_path ( );
                               folder  = folder.parent_path ( ))
    {
      if (PathFileExistsW ((folder / L"appxmanifest.xml").c_str ( )))
      {
        workDir = folder.wstring ( );
        break;
      }
    }

    PLOG_INFO << "   Xbox Instant Play : " << SKIF_Startup_XboxPackageFamily << " (application " << SKIF_Startup_XboxAppIndex << ")";
    PLOG_INFO << "   Working directory : " << workDir;

    PLOG_WARNING_IF (! SKIF_Startup_LauncherEnv.empty ( ) || ! _Signal._SteamAppID.empty ( ) || ! _Signal._GameArgs.empty ( ))
      << "Environment variables and arguments are not passed on to an Xbox Instant Play launch.";

    SKIF_Util_CreateProcess_s proc;

    if (SKIF_Util_CreateProcess (L"",
          SKIF_Xbox_GetCustomLaunchCommandW (SKIF_Startup_XboxAppIndex,
                                             SK_WideCharToUTF8 (SKIF_Startup_XboxPackageFamily),
                                             SK_WideCharToUTF8 (_Signal._GamePath)),
          workDir, nullptr, &proc))
    {
      // SKIF_Util_CreateProcess ( ) starts the process on a worker thread, and this instance may exit next
      if (HANDLE hWorkerThread = proc.hWorkerThread.load ( ); hWorkerThread != NULL)
      {
        WaitForSingleObject (hWorkerThread, INFINITE);
        CloseHandle         (hWorkerThread);
      }

      // The process is PowerShell rather than the game, so it is not set as the foreground window
      if (HANDLE hProcess = proc.hProcess.load ( ); hProcess != NULL)
        CloseHandle (hProcess);
    }

    else
      PLOG_ERROR << "The Xbox Instant Play launch failed!";
  }

  // With environment variables of its own (SKIF_Env=, e.g. a jump list item of a launch option that sets them): started
  //   the same way as the library starts the launch option (Instant Play), which also applies them to an executable that
  //     requires elevation (SKIF_Util_CreateProcess ( ) waits for its worker thread here, as this instance may exit next)
  else if (! SKIF_Startup_LauncherEnv.empty ( ))
  {
    PLOG_INFO << "   Environment variables : " << SKIF_Startup_LauncherEnv.size ( );

    SKIF_EnvVars::ApplyTo (SKIF_Startup_LauncherEnv, overrides);

    SKIF_Util_CreateProcess_s proc;

    if (SKIF_Util_CreateProcess (_Signal._GamePath, _Signal._GameArgs, _Signal._GameWorkDir, &overrides, &proc))
    {
      if (HANDLE hWorkerThread = proc.hWorkerThread.load ( ); hWorkerThread != NULL)
      {
        WaitForSingleObject (hWorkerThread, INFINITE);
        CloseHandle         (hWorkerThread);
      }

      // Set the new process as foreground window
      if (HANDLE hProcess = proc.hProcess.load ( ); hProcess != NULL)
      {
        pidForegroundFocusOnExit = proc.dwProcessId.load ( );
        CloseHandle (hProcess);
      }
    }
  }

  else
  {
    SHELLEXECUTEINFOW
      sexi              = { };
      sexi.cbSize       = sizeof (SHELLEXECUTEINFOW);
      sexi.lpVerb       = L"OPEN";
      sexi.lpFile       = _Signal._GamePath.c_str();
      sexi.lpParameters = (! _Signal._GameArgs.empty()) ? _Signal._GameArgs.c_str() : NULL;
      sexi.lpDirectory  = _Signal._GameWorkDir.c_str();
      sexi.nShow        = SW_SHOWNORMAL;
      sexi.fMask        = SEE_MASK_NOCLOSEPROCESS | // We need the PID of the process that gets started
                          SEE_MASK_NOASYNC        | // Never async since our own process might stop executing before the new process is ready
                          SEE_MASK_NOZONECHECKS;    // No zone check needs to be performed

    // An executable that Windows elevates would not inherit SKIF's environment (the Steam App ID, the variables Steam
    //   sets for SKIF %COMMAND%, ...), so it is started through an elevated instance of SKIF instead, with this environment
    bool elevatedLaunch = false;

    if (SKIF_Util_RequiresElevation (_Signal._GamePath))
    {
      PLOG_INFO << "The executable requires elevation.";

      HANDLE hProcess    = NULL;
      DWORD  dwProcessId = 0;
      DWORD  error       = SKIF_Util_CreateProcessElevated (_Signal._GamePath, _Signal._GameArgs, _Signal._GameWorkDir, overrides, true, &hProcess, &dwProcessId);

      if (error == NO_ERROR || error == ERROR_CANCELLED)
      {
        elevatedLaunch = true;

        PLOG_INFO_IF (error == ERROR_CANCELLED) << "The elevation prompt was declined.";

        if (error == NO_ERROR)
          pidForegroundFocusOnExit = dwProcessId;

        if (hProcess != NULL)
          CloseHandle (hProcess);
      }

      else
        PLOG_ERROR << "The elevated launch failed (" << SKIF_Util_GetErrorAsWStr (error) << "), so ShellExecuteEx is used instead.";
    }

    // Launch executable (the new process inherits SKIF's environment, so the Steam App ID is only applied
    //   for the duration of the call, after which the previous values are restored)
    if (! elevatedLaunch)
    {
      SKIF_Util_ScopedEnvironment scopedEnv (overrides);
      ShellExecuteExW (&sexi);
    }

    // Set the new process as foreground window
    if (sexi.hInstApp  > (HINSTANCE)32 &&
        sexi.hProcess != NULL)
    {
      pidForegroundFocusOnExit = GetProcessId (sexi.hProcess);
      CloseHandle (sexi.hProcess);
    }
  }

  // Move the jump list item of the launch to the top of the Recent list
  SKIF_Startup_PromoteJumpListItem ( );

  // If a running instance of SKIF already exists, or the game was blacklisted, terminate this one as it has served its purpose
  if (_Signal._RunningInstance || _Signal._DoNotUseService)
  {
    SKIF_Startup_SetGameAsForeground ( );
    PLOG_INFO << "Terminating as this instance has fulfilled its purpose.";

    ExitProcess (0x0);
  }
}

void
SKIF_Startup_ProxyCommandLineArguments (void)
{
  if (! _Signal._RunningInstance)
    return;

  if (! _Signal.Start            &&
      ! _Signal.Stop             &&
      ! _Signal.Minimize         &&
      ! _Signal.CheckForUpdates  &&
      ! _Signal.Quit)
    return;

  PLOG_INFO << "Proxying command line arguments...";

  if (_Signal.Start)
  {
    // This means we proxied this cmd to ourselves, in which
    // case we want to set up bExitOnInjection as well
    if (SKIF_Notify_hWnd != NULL && _Signal._RunningInstance == SKIF_Notify_hWnd)
    {
      PostMessage (_Signal._RunningInstance, (_Signal.Temporary) ? WM_SKIF_TEMPSTARTEXIT : WM_SKIF_START, 0x0, 0x0);
      _Signal.Quit = false; // Disallow using Start and Quit at the same time, but only if Temp is not being used
    }
    else
      PostMessage (_Signal._RunningInstance, (_Signal.Temporary) ? WM_SKIF_TEMPSTART     : WM_SKIF_START, 0x0, 0x0);
  }

  if (_Signal.Stop)
    PostMessage (_Signal._RunningInstance, WM_SKIF_STOP, 0x0, 0x0);

  if (_Signal.Minimize)
  {
    //PostMessage (_Signal._RunningInstance, WM_SKIF_MINIMIZE, 0x0, 0x0);

    // Send WM_SKIF_MINIMIZE to all running instances (including ourselves, though we won't act upon it if SKIF_ImGui_hWnd hasn't been created)
    EnumWindows ( []( HWND   hWnd,
                      LPARAM lParam ) -> BOOL
    {
      wchar_t                         wszRealWindowClass [64] = { };
      if (RealGetWindowClassW (hWnd,  wszRealWindowClass, 64))
        if (StrCmpIW ((LPWSTR)lParam, wszRealWindowClass) == 0)
          PostMessage (hWnd, WM_SKIF_MINIMIZE, 0x0, 0x0);
      return TRUE;
    }, (LPARAM)SKIF_NotifyIcoClass);
  }

  if (_Signal.CheckForUpdates)
  {
    // PostMessage (_Signal._RunningInstance, WM_SKIF_RUN_UPDATER, 0x0, 0x0);

    // Send WM_SKIF_RUN_UPDATER to all running instances (including ourselves)
    EnumWindows ( []( HWND   hWnd,
                      LPARAM lParam ) -> BOOL
    {
      wchar_t                         wszRealWindowClass [64] = { };
      if (RealGetWindowClassW (hWnd,  wszRealWindowClass, 64))
        if (StrCmpIW ((LPWSTR)lParam, wszRealWindowClass) == 0)
          PostMessage (hWnd, WM_SKIF_RUN_UPDATER, 0x0, 0x0);
      return TRUE;
    }, (LPARAM)SKIF_NotifyIcoClass);
  }

  if (_Signal.Quit)
  {
    // PostMessage (_Signal._RunningInstance, WM_CLOSE, 0x0, 0x0);

    // Send WM_CLOSE to all running instances (including ourselves)
    EnumWindows ( []( HWND   hWnd,
                      LPARAM lParam ) -> BOOL
    {
      wchar_t                         wszRealWindowClass [64] = { };
      if (RealGetWindowClassW (hWnd,  wszRealWindowClass, 64))
        if (StrCmpIW ((LPWSTR)lParam, wszRealWindowClass) == 0)
          PostMessage (hWnd, WM_CLOSE, 0x0, 0x0);
      return TRUE;
    }, (LPARAM)SKIF_NotifyIcoClass);
  }

  // Restore the foreground state to whatever app had it before
  if (SKIF_Notify_hWnd == NULL)
  {
    if (hWndOrigForeground != 0)
    {
      if (IsIconic        (hWndOrigForeground))
        ShowWindow        (hWndOrigForeground, SW_SHOWNA);
      SetForegroundWindow (hWndOrigForeground);
    }

    PLOG_INFO << "Terminating due to this instance having done its job.";
    ExitProcess (0x0);
  }
}

void
SKIF_Startup_RaiseRunningInstance (void)
{
  if (! _Signal._RunningInstance)
    return;

  // We must allow the existing process to set the foreground window
  //   as this is part of the WM_SKIF_RESTORE procedure
  DWORD pidAlreadyExists = 0;
  GetWindowThreadProcessId (_Signal._RunningInstance, &pidAlreadyExists);
  if (pidAlreadyExists)
    AllowSetForegroundWindow (pidAlreadyExists);

  PLOG_INFO << "Attempting to restore the running instance: " << pidAlreadyExists;
  SendMessage (_Signal._RunningInstance, WM_SKIF_RESTORE, 0x0, 0x0);

  PLOG_INFO << "Terminating due to this instance having done its job.";
  ExitProcess (0x0);
}

void SKIF_Shell_CreateUpdateNotifyMenu (void)
{
  if (hMenu != NULL)
    DestroyMenu (hMenu);

  static SKIF_InjectionContext& _inject   = SKIF_InjectionContext::GetInstance ( );

  bool svcRunning         = false,
       svcRunningAutoStop = false,
       svcStopped         = false;

  if (_inject.bCurrentState      && hInjectAck.m_h <= 0)
    svcRunning         = true;
  else if (_inject.bCurrentState && hInjectAck.m_h != 0)
    svcRunningAutoStop = true;
  else
    svcStopped         = true;

  hMenu = CreatePopupMenu ( );
  if (hMenu != NULL)
  {
    AppendMenu (hMenu, MF_STRING | ((svcRunningAutoStop) ? MF_CHECKED | MF_GRAYED : (svcRunning)         ? MF_GRAYED : 0x0), SKIF_NOTIFY_STARTWITHSTOP, W_("Start Service"));
    AppendMenu (hMenu, MF_STRING | ((svcRunning)         ? MF_CHECKED | MF_GRAYED : (svcRunningAutoStop) ? MF_GRAYED : 0x0), SKIF_NOTIFY_START,         W_("Start Service (manual stop)"));
    AppendMenu (hMenu, MF_STRING | ((svcStopped)         ? MF_CHECKED | MF_GRAYED :                                    0x0), SKIF_NOTIFY_STOP,          W_("Stop Service"));
    AppendMenu (hMenu, MF_SEPARATOR, 0, NULL);
    AppendMenu (hMenu, MF_STRING, SKIF_NOTIFY_RUN_UPDATER,   W_("Check for updates"));

  //AppendMenu (hMenu, MF_STRING | ((  _inject.bCurrentState) ? MF_CHECKED | MF_GRAYED : 0x0), SKIF_NOTIFY_START, L"Start Injection");
  //AppendMenu (hMenu, MF_STRING | ((! _inject.bCurrentState) ? MF_CHECKED | MF_GRAYED : 0x0), SKIF_NOTIFY_STOP,  L"Stop Injection");
    AppendMenu (hMenu, MF_SEPARATOR, 0, NULL);
    AppendMenu (hMenu, MF_STRING, SKIF_NOTIFY_EXIT,          W_("Exit"));
  }
}

// This creates a notification icon
void SKIF_Shell_CreateNotifyIcon (void)
{
  static SKIF_InjectionContext& _inject   = SKIF_InjectionContext::GetInstance ( );

  ZeroMemory (&niData,  sizeof (NOTIFYICONDATA));
  niData.cbSize       = sizeof (NOTIFYICONDATA); // 6.0.6 or higher (Windows Vista and later)
  niData.uID          = SKIF_NOTIFY_ICON;
//niData.guidItem     = SKIF_NOTIFY_GUID; // Prevents notification icons from appearing for separate running instances
  niData.uFlags       = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP; // NIF_GUID
  niData.hIcon        = (_inject.bCurrentState)
    ? LoadIcon (hModSKIF, MAKEINTRESOURCE (IDI_SKIFONNOTIFY))
    : LoadIcon (hModSKIF, MAKEINTRESOURCE (IDI_SKIF));
  niData.hWnd         = SKIF_Notify_hWnd;
  niData.uVersion     = NOTIFYICON_VERSION_4;
  wcsncpy_s (niData.szTip,      128, L"Special K",   128);

  niData.uCallbackMessage = WM_SKIF_NOTIFY_ICON;

  Shell_NotifyIcon (NIM_ADD, &niData);
  //Shell_NotifyIcon (NIM_SETVERSION, &niData); // Breaks shit, lol
}

// This populates the notification icon with the appropriate icon
void SKIF_Shell_UpdateNotifyIcon (void)
{
  static SKIF_InjectionContext& _inject   = SKIF_InjectionContext::GetInstance ( );

  niData.uFlags       = NIF_ICON;
  niData.hIcon        = (_inject.bCurrentState)
    ? LoadIcon (hModSKIF, MAKEINTRESOURCE (IDI_SKIFONNOTIFY))
    : LoadIcon (hModSKIF, MAKEINTRESOURCE (IDI_SKIF));
  Shell_NotifyIcon (NIM_MODIFY, &niData);
}

// This deletes the notification icon
void SKIF_Shell_DeleteNotifyIcon (void)
{
  Shell_NotifyIcon (NIM_DELETE, &niData);
  DeleteObject     (niData.hIcon);
  niData.hIcon = 0;
}

// Show a desktop notification
// SKIF_NTOAST_UPDATE  - Appears always
// SKIF_NTOAST_SERVICE - Appears conditionally
void SKIF_Shell_CreateNotifyToast (UINT type, std::wstring message, std::wstring title = L"")
{
  static SKIF_RegistrySettings& _registry = SKIF_RegistrySettings::GetInstance ( );

  if (  (type == SKIF_NTOAST_UPDATE)  ||
      (_registry.iNotifications == 1) ||                             // Always
      (_registry.iNotifications == 2  && ! SKIF_ImGui_IsFocused ( )) // When Unfocused
     )
  {
    niData.uFlags       =
        NIF_INFO  | NIF_REALTIME;  // NIF_REALTIME to indicate the notifications should be discarded if not displayed immediately

    niData.dwInfoFlags  =
      (type == SKIF_NTOAST_SERVICE)
      ? NIIF_NONE | NIIF_RESPECT_QUIET_TIME | NIIF_NOSOUND // Mute the sound for service notifications
      : NIIF_NONE | NIIF_RESPECT_QUIET_TIME;
    // Cut to fit (translations may be longer than the English text); not between the two halves of a surrogate pair
    auto _CopyTruncated = [](wchar_t* dest, size_t size, const std::wstring& src)
    {
      wcsncpy_s (dest, size, src.c_str(), _TRUNCATE);

      size_t len = wcslen (dest);
      if (len < src.length() && len > 0 && IS_HIGH_SURROGATE (dest [len - 1]))
        dest [len - 1] = L'\0';
    };

    _CopyTruncated (niData.szInfoTitle, _countof (niData.szInfoTitle), title);
    _CopyTruncated (niData.szInfo,      _countof (niData.szInfo),      message);

    Shell_NotifyIcon (NIM_MODIFY, &niData);

    // Set up a timer that automatically refreshes SKIF when the notification clears,
    //   allowing us to perform some maintenance and whatnot when that occurs
    SetTimer (SKIF_Notify_hWnd, IDT_REFRESH_NOTIFY, _registry.iNotificationsDuration, NULL);
  }
}

void SKIF_Shell_CreateJumpList (void);

// Runs the job (if any) and then creates the jump list again, on a thread of its own (~30 ms of COM / shell work).
//   The jump list is only created again if the job returns true.
void SKIF_Shell_UpdateJumpListAsync (std::function <bool (void)> job)
{
  std::thread ([job = std::move (job)]
  {
    SKIF_Util_SetThreadDescription (GetCurrentThread (), L"SKIF_JumpListWorker");

    if (SUCCEEDED (CoInitializeEx (nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)))
    {
      DWORD dwStart = SKIF_Util_timeGetTime1 ( );

      // One at a time (the language may change while the jump list of the previous one is being created)
      static std::mutex           lockJumpList;
      std::lock_guard <std::mutex> lock (lockJumpList);

      if (! job || job ( ))
      {
        SKIF_Shell_CreateJumpList ( );

        PLOG_VERBOSE << "Created the jump list in " << (SKIF_Util_timeGetTime1 ( ) - dwStart) << " ms.";
      }

      CoUninitialize ( );
    }
  }).detach ( );
}

// Creates the jump list on a thread of its own
void SKIF_Shell_CreateJumpListAsync (void)
{
  SKIF_Shell_UpdateJumpListAsync (nullptr);
}

void SKIF_Shell_CreateJumpList (void)
{
  static SKIF_CommonPathsCache& _path_cache = SKIF_CommonPathsCache::GetInstance ( );

  CComPtr <ICustomDestinationList>   pDestList;                                 // The jump list
  CComPtr <IObjectCollection>        pObjColl;                                  // Object collection to hold the custom tasks.
  CComPtr <IShellLink>               pLink;                                     // Reused for the custom tasks
  CComPtr <IObjectArray>             pRemovedItems;                             // Items the user removed from the Recent category
  PROPVARIANT                        pv;                                        // Used to give the custom tasks a title
  UINT                               cMaxSlots = 10;                            // How many items the Recent category may show

  // The Recent category and the jump list are changed by one instance of SKIF at a time
  SKIF_JumpList::Lock                lockJumpList;

  // Create a jump list COM object.
  if     (SUCCEEDED (pDestList.CoCreateInstance (CLSID_DestinationList)))
  {
    pDestList     ->SetAppID        (SKIF_AppUserModelID);
    pDestList     ->BeginList       (&cMaxSlots, IID_PPV_ARGS (&pRemovedItems));

    // The Recent category is SKIF's own (see utility/jumplist.h), ordered by when each item was last used
    SKIF_JumpList::AppendRecentCategory (pDestList, pRemovedItems, cMaxSlots);

    if   (SUCCEEDED (pObjColl.CoCreateInstance (CLSID_EnumerableObjectCollection)))
    {

      // Task #2: Start Service (w/ auto stop)
      if (SUCCEEDED (pLink.CoCreateInstance (CLSID_ShellLink)))
      {
        CComQIPtr <IPropertyStore>   pPropStore = pLink.p;                      // The link title is kept in the object's property store, so QI for that interface.

        pLink     ->SetPath         (_path_cache.skif_executable);
        pLink     ->SetArguments    (L"Start Temp");                            // Set the arguments
        pLink     ->SetIconLocation (_path_cache.skif_executable, 1);           // Set the icon location.
        pLink     ->SetDescription  (W_("Starts the injection service and\n"
                                        "stops it after injection."));          // Set the link description (tooltip on the jump list item)
        InitPropVariantFromString   (W_("Start Service"), &pv);
        pPropStore->SetValue               (PKEY_Title, pv);                    // Set the title property.
        PropVariantClear                              (&pv);
        pPropStore->Commit          ( );                                        // Save the changes we made to the property store
        pObjColl  ->AddObject       (pLink);                                    // Add this shell link to the object collection.
        pPropStore .Release         ( );
        pLink      .Release         ( );
      }

      // Task #1: Start Service (w/o autostop)
      if (SUCCEEDED (pLink.CoCreateInstance (CLSID_ShellLink)))
      {
        CComQIPtr <IPropertyStore>   pPropStore = pLink.p;                      // The link title is kept in the object's property store, so QI for that interface.

        pLink     ->SetPath         (_path_cache.skif_executable);
        pLink     ->SetArguments    (L"Start");                                 // Set the arguments
        pLink     ->SetIconLocation (_path_cache.skif_executable, 1);           // Set the icon location.
        pLink     ->SetDescription  (W_("Starts the injection service but\n"
                                        "does not stop it after injection."));  // Set the link description (tooltip on the jump list item)
        InitPropVariantFromString   (W_("Start Service (manual stop)"), &pv);
        pPropStore->SetValue                 (PKEY_Title, pv);                  // Set the title property.
        PropVariantClear                                (&pv);
        pPropStore->Commit          ( );                                        // Save the changes we made to the property store
        pObjColl  ->AddObject       (pLink);                                    // Add this shell link to the object collection.
        pPropStore .Release         ( );
        pLink      .Release         ( );
      }

      // Task #3: Stop Service
      if (SUCCEEDED (pLink.CoCreateInstance (CLSID_ShellLink)))
      {
        CComQIPtr <IPropertyStore>   pPropStore = pLink.p;                      // The link title is kept in the object's property store, so QI for that interface.

        pLink     ->SetPath         (_path_cache.skif_executable);
        pLink     ->SetArguments    (L"Stop");                                  // Set the arguments
        pLink     ->SetIconLocation (_path_cache.skif_executable, 2);           // Set the icon location.
        pLink     ->SetDescription  (W_("Stops the injection service"));        // Set the link description (tooltip on the jump list item)
        InitPropVariantFromString   (W_("Stop Service"), &pv);
        pPropStore->SetValue                (PKEY_Title, pv);                   // Set the title property.
        PropVariantClear                               (&pv);
        pPropStore->Commit          ( );                                        // Save the changes we made to the property store
        pObjColl  ->AddObject       (pLink);                                    // Add this shell link to the object collection.
        pPropStore .Release         ( );
        pLink      .Release         ( );
      }

      // Separator
      if (SUCCEEDED (pLink.CoCreateInstance (CLSID_ShellLink)))
      {
        CComQIPtr <IPropertyStore>   pPropStore = pLink.p;                      // The link title is kept in the object's property store, so QI for that interface.

        InitPropVariantFromBoolean  (TRUE, &pv);
        pPropStore->SetValue (PKEY_AppUserModel_IsDestListSeparator, pv);       // Set the separator property.
        PropVariantClear                                  (&pv);
        pPropStore->Commit          ( );                                        // Save the changes we made to the property store
        pObjColl  ->AddObject       (pLink);                                    // Add this shell link to the object collection.
        pPropStore .Release         ( );
        pLink      .Release         ( );
      }

      // Task #4: Check for Updates
      if (SUCCEEDED (pLink.CoCreateInstance (CLSID_ShellLink)))
      {
        CComQIPtr <IPropertyStore>   pPropStore = pLink.p;                      // The link title is kept in the object's property store, so QI for that interface.

        pLink     ->SetPath         (_path_cache.skif_executable);
        pLink     ->SetArguments    (L"RunUpdater");                            // Set the arguments
        pLink     ->SetIconLocation (_path_cache.skif_executable, 0);           // Set the icon location.
        pLink     ->SetDescription  (W_("Checks for any available updates"));   // Set the link description (tooltip on the jump list item)
        InitPropVariantFromString   (W_("Check for Updates"), &pv);
        pPropStore->SetValue                   (PKEY_Title, pv);                // Set the title property.
        PropVariantClear                                  (&pv);
        pPropStore->Commit          ( );                                        // Save the changes we made to the property store
        pObjColl  ->AddObject       (pLink);                                    // Add this shell link to the object collection.
        pPropStore .Release         ( );
        pLink      .Release         ( );
      }

      /*
      // Separator
      if (SUCCEEDED (pLink.CoCreateInstance (CLSID_ShellLink)))
      {
        CComQIPtr <IPropertyStore>   pPropStore = pLink.p;                      // The link title is kept in the object's property store, so QI for that interface.

        InitPropVariantFromBoolean  (TRUE, &pv);
        pPropStore->SetValue (PKEY_AppUserModel_IsDestListSeparator, pv);       // Set the separator property.
        PropVariantClear                                  (&pv);
        pPropStore->Commit          ( );                                        // Save the changes we made to the property store
        pObjColl  ->AddObject       (pLink);                                    // Add this shell link to the object collection.
        pPropStore .Release         ( );
        pLink      .Release         ( );
      }
      */

      // Task #5: Exit
      if (SUCCEEDED (pLink.CoCreateInstance (CLSID_ShellLink)))
      {
        CComQIPtr <IPropertyStore>   pPropStore = pLink.p;                      // The link title is kept in the object's property store, so QI for that interface.

        pLink     ->SetPath         (_path_cache.skif_executable);
        pLink     ->SetArguments    (L"Quit");                                  // Set the arguments
        pLink     ->SetIconLocation (_path_cache.skif_executable, 0);           // Set the icon location.
      //pLink     ->SetDescription  (L"Closes the application");                // Set the link description (tooltip on the jump list item)
        InitPropVariantFromString   (W_("Exit"), &pv);
        pPropStore->SetValue                (PKEY_Title, pv);                   // Set the title property.
        PropVariantClear                               (&pv);
        pPropStore->Commit          ( );                                        // Save the changes we made to the property store
        pObjColl  ->AddObject       (pLink);                                    // Add this shell link to the object collection.
        pPropStore .Release         ( );
        pLink      .Release         ( );
      }

      CComQIPtr <IObjectArray>       pTasksArray = pObjColl.p;                  // Get an IObjectArray interface for AddUserTasks.
      pDestList   ->AddUserTasks    (pTasksArray);                              // Add the tasks to the jump list.
      pDestList   ->CommitList      ( );                                        // Save the jump list.
      pTasksArray  .Release         ( );

      pObjColl     .Release         ( );
    }
    else
      PLOG_ERROR << "Failed to create CLSID_EnumerableObjectCollection object!";

    pDestList      .Release         ( );
  }
  else
    PLOG_ERROR << "Failed to create CLSID_DestinationList object!";
}

// Adds a launch from the library to the Recent category of the jump list (or moves it to the top, if it is there)
void SKIF_Shell_AddJumpList (std::wstring name, std::wstring path, std::wstring parameters, std::wstring directory, std::wstring icon_path, bool bService)
{
  static SKIF_CommonPathsCache& _path_cache = SKIF_CommonPathsCache::GetInstance ( );

  // When it was launched, as the list is updated on another thread
  const uint64_t used = SKIF_JumpList::Now ( );

  bool uriLaunch = (path.empty() || ! PathFileExists (path.c_str()));

  if (uriLaunch)
  {
    parameters = L"SKIF_URI=" + parameters;

    if (! bService)
      name       = name + L" (w/o Special K)";
    else
      parameters = L"Start Temp " + parameters;
  }

  else {
    parameters = SK_FormatStringW (LR"("%ws" %ws)", path.c_str(), parameters.c_str());
  }

  if (! PathFileExists (icon_path.c_str()))
    icon_path.clear ( );

  // The item starts SKIF.exe (its launcher mode) with the arguments
  SKIF_Shell_UpdateJumpListAsync ([name, executable = std::wstring (_path_cache.skif_executable), parameters, directory, icon_path, used]
  {
    SKIF_JumpList::Add (name, executable, parameters, directory, icon_path, used);
    return true;
  });
}

// Moves the item of the Recent category whose arguments are the given ones (the command line of a launch) to the top,
//   and creates the jump list again. Returns false if there is no such item. Requires COM on the calling thread.
bool SKIF_Shell_PromoteJumpListItem (const std::wstring& arguments)
{
  if (! SKIF_JumpList::Touch (arguments, SKIF_JumpList::Now ( )))
    return false;

  SKIF_Shell_CreateJumpList ( );

  return true;
}

// Used by the running instance when a launcher instance hands the update over (see SKIF_Startup_PromoteJumpListItem)
void SKIF_Shell_PromoteJumpListItemAsync (const std::wstring& arguments)
{
  const uint64_t used = SKIF_JumpList::Now ( );

  SKIF_Shell_UpdateJumpListAsync ([arguments, used]
  {
    return SKIF_JumpList::Touch (arguments, used);
  });
}


void SKIF_Initialize (LPWSTR lpCmdLine)
{
  static bool isInitalized = false;

  if (isInitalized)
    return;

  isInitalized = true;

  static SKIF_CommonPathsCache& _path_cache = SKIF_CommonPathsCache::GetInstance ( );

  // Let's change the current working directory to the folder of the executable itself.
  SetCurrentDirectory (_path_cache.specialk_install);

  // Generate 8.3 filenames
  //SK_Generate8Dot3    (_path_cache.skif_workdir_org);
  SK_Generate8Dot3    (_path_cache.specialk_install);

  bool fallback = true;

  // See if we can interact with the install folder
  // This section of the code triggers a refresh of the DLL files for other running SKIF instances
  // TODO: Find a better way to determine permissions that does not rely on creating dummy files/folders?
  std::filesystem::path testDir  (_path_cache.specialk_install);
  std::filesystem::path testFile (testDir);

  testDir  /= L"SKIFTMPDIR";
  testFile /= L"SKIFTMPFILE.tmp";

  // Try to delete any existing tmp folder or file (won't throw an exception at least)
  RemoveDirectory (testDir.c_str());
  DeleteFile      (testFile.wstring().c_str());

  std::error_code ec;
  // See if we can create a folder
  if (! std::filesystem::exists (            testDir, ec) &&
        std::filesystem::create_directories (testDir, ec))
  {
    // Delete it
    RemoveDirectory (testDir.c_str());

    // See if we can create a file
    HANDLE h = CreateFile ( testFile.wstring().c_str(),
            GENERIC_READ | GENERIC_WRITE,
              FILE_SHARE_DELETE | FILE_SHARE_READ | FILE_SHARE_WRITE,
                NULL,
                  CREATE_NEW,
                    FILE_ATTRIBUTE_NORMAL,
                      NULL );

    // If the file was created successfully
    if (h != INVALID_HANDLE_VALUE)
    {
      // We need to close the handle as well
      CloseHandle (h);

      // Delete it
      DeleteFile (testFile.wstring().c_str());

      // Use current path as we have write permissions
      wcsncpy_s ( _path_cache.specialk_userdata, MAX_PATH,
                  _path_cache.specialk_install, _TRUNCATE );

      // No need to rely on the fallback
      fallback = false;
    }
  }

  if (fallback)
  {
    // Fall back to appdata in case of issues
    std::wstring fallbackDir =
      std::wstring (_path_cache.my_documents.path) + LR"(\My Mods\SpecialK\)";

    wcsncpy_s ( _path_cache.specialk_userdata, MAX_PATH,
                fallbackDir.c_str(), _TRUNCATE);

    // Create any missing directories
    if (! std::filesystem::exists (            fallbackDir, ec))
          std::filesystem::create_directories (fallbackDir, ec);
  }

  // Now we can proceed with initializing the logging
  // If SKIF is used as a launcher, or to install a plug-in (also while SKIF is running), use a separate log file
  const wchar_t* logName = (_Signal.Launcher || _Signal.LauncherURI) ? L"SKIF_launcher"
                         : (_Signal.PlugInPackage)                   ? L"SKIF_plugin"
                                                                     : L"SKIF";

  std::wstring logPath =
    SK_FormatStringW (LR"(%ws\%ws.log)", _path_cache.specialk_userdata, logName);

  std::wstring logPath_old = logPath + L".bak";

  // Delete the .old log file and rename any previous log to .old
  DeleteFile (logPath_old.c_str());
  MoveFile   (logPath.c_str(), logPath_old.c_str());

  // Engage logging!
  static plog::RollingFileAppender<plog::LogFormatterUtcTime> fileAppender(logPath.c_str(), 10000000, 1);
  plog::init (plog::debug, &fileAppender);

  // From here on, a crash is logged with its cause, and a minidump is written next to the log
  SKIF_CrashHandler_Install (SK_FormatStringW (LR"(%ws\%ws.dmp)", _path_cache.specialk_userdata, logName));

  // Let us do a one-time check if a debugger is attached,
  //   and if so set up PLOG to push logs there as well
  BOOL isRemoteDebuggerPresent = FALSE;
  CheckRemoteDebuggerPresent (SKIF_Util_GetCurrentProcess(), &isRemoteDebuggerPresent);

  if (isRemoteDebuggerPresent || IsDebuggerPresent())
  {
    static plog::DebugOutputAppender<plog::TxtFormatter> debugOutputAppender;
    plog::get()->addAppender (&debugOutputAppender);

    SKIF_debuggerPresent = true;
  }

  GetCurrentDirectoryW    (MAX_PATH, _path_cache.skif_workdir);


#ifdef _WIN64
  PLOG_INFO << "Initializing Special K Injection Frontend (SKIF) 64-bit..."
#else
  PLOG_INFO << "Initializing Special K Injection Frontend (SKIF) 32-bit..."
#endif
            << "\n+------------------+-------------------------------------+"
            << "\n| SKIF Executable  | " << _path_cache.skif_executable
            << "\n|    > version     | " << SKIF_VERSION_STR_A
            << "\n|    > build       | " << __DATE__ ", " __TIME__
            << "\n|    > mode        | " << ((_Signal.Launcher || _Signal.LauncherURI) ? "Launcher" : "Regular")
            << "\n|    > arguments   | " << lpCmdLine
            << "\n|    > directory   | "
            << "\n|      > original  | " << _path_cache.skif_workdir_org
            << "\n|      > adjusted  | " << _path_cache.skif_workdir
            << "\n| SK Install       | " << _path_cache.specialk_install
            << "\n| SK User Data     | " << _path_cache.specialk_userdata
            << "\n+------------------+-------------------------------------+";
}

// Hotkeys pressed this frame, acted on next frame: see "Hotkeys" in the main loop
static struct {
  bool F5, F6, F7, F8, F9, F11,
       CtrlQ, CtrlW, CtrlR, CtrlT, CtrlA,
       Ctrl1, Ctrl2, Ctrl3, Ctrl4, Ctrl5,
       CtrlShiftN, CtrlShiftM, CtrlShiftD;
} s_hotkeysPressed = { };

bool bKeepWindowAlive  = true,
     bKeepProcessAlive = true;

// Uninstall registry keys
// Current User: HKEY_CURRENT_USER\Software\Microsoft\Windows\CurrentVersion\Uninstall\{F4A43527-9457-424A-90A6-17CF02ACF677}_is1
// All Users:   HKEY_LOCAL_MACHINE\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\{F4A43527-9457-424A-90A6-17CF02ACF677}_is1

// Install folders
// Legacy:                              Documents\My Mods\SpecialK
// Modern (Current User; non-elevated): %LOCALAPPDATA%\Programs\Special K
// Modern (All Users;        elevated): %PROGRAMFILES%\Special K


using LoadLibraryA_pfn   = HMODULE (WINAPI*)(LPCSTR);
using LoadLibraryW_pfn   = HMODULE (WINAPI*)(LPCWSTR);
using LoadLibraryExA_pfn = HMODULE (WINAPI*)(LPCSTR,HANDLE,DWORD);
using LoadLibraryExW_pfn = HMODULE (WINAPI*)(LPCWSTR,HANDLE,DWORD);

LoadLibraryA_pfn   LoadLibraryA_Original   = nullptr;
LoadLibraryW_pfn   LoadLibraryW_Original   = nullptr;
LoadLibraryExA_pfn LoadLibraryExA_Original = nullptr;
LoadLibraryExW_pfn LoadLibraryExW_Original = nullptr;

HMODULE
WINAPI
LoadLibraryExW_Hook (LPCWSTR lpLibFileName, HANDLE hFile, DWORD dwFlags)
{
  if (StrStrIW (lpLibFileName, L"GameOverlayRenderer") || StrStrIW (lpLibFileName, L"RTSS"))
  {
    SetLastError (ERROR_MOD_NOT_FOUND);
    return nullptr;
  }

  return
    LoadLibraryExW_Original (lpLibFileName, hFile, dwFlags);
}

HMODULE
WINAPI
LoadLibraryExA_Hook (LPCSTR lpLibFileName, HANDLE hFile, DWORD dwFlags)
{
  if (StrStrIA (lpLibFileName, "GameOverlayRenderer") || StrStrIA (lpLibFileName, "RTSS"))
  {
    SetLastError (ERROR_MOD_NOT_FOUND);
    return nullptr;
  }

  return
    LoadLibraryExA_Original (lpLibFileName, hFile, dwFlags);
}

HMODULE
WINAPI
LoadLibraryW_Hook (LPCWSTR lpLibFileName)
{
  if (StrStrIW (lpLibFileName, L"GameOverlayRenderer") || StrStrIW (lpLibFileName, L"RTSS"))
  {
    SetLastError (ERROR_MOD_NOT_FOUND);
    return nullptr;
  }

  return
    LoadLibraryW_Original (lpLibFileName);
}

HMODULE
WINAPI
LoadLibraryA_Hook (LPCSTR lpLibFileName)
{
  if (StrStrIA (lpLibFileName, "GameOverlayRenderer") || StrStrIA (lpLibFileName, "RTSS"))
  {
    SetLastError (ERROR_MOD_NOT_FOUND);
    return nullptr;
  }

  return
    LoadLibraryA_Original (lpLibFileName);
}

// Main code
int
APIENTRY
wWinMain ( _In_     HINSTANCE hInstance,
           _In_opt_ HINSTANCE hPrevInstance,
           _In_     LPWSTR    lpCmdLine,
           _In_     int       nCmdShow )
{
  UNREFERENCED_PARAMETER (hPrevInstance);
  UNREFERENCED_PARAMETER (hInstance);

  // An elevated instance that only starts a game elevated with its environment variables (SKIF_Util_CreateProcessElevated):
  //   it does nothing else, and exits with the result as its exit code
  if (SKIF_Util_IsElevatedLaunch (lpCmdLine))
    ExitProcess (SKIF_Util_ElevatedLaunchWorker (lpCmdLine));

  MH_Initialize ();

  MH_CreateHookApi (L"kernel32.dll", "LoadLibraryW",   LoadLibraryW_Hook,   (LPVOID *)&LoadLibraryW_Original);
  MH_CreateHookApi (L"kernel32.dll", "LoadLibraryExW", LoadLibraryExW_Hook, (LPVOID *)&LoadLibraryExW_Original);
  MH_CreateHookApi (L"kernel32.dll", "LoadLibraryA",   LoadLibraryA_Hook,   (LPVOID *)&LoadLibraryA_Original);
  MH_CreateHookApi (L"kernel32.dll", "LoadLibraryExA", LoadLibraryExA_Hook, (LPVOID *)&LoadLibraryExA_Original);

  MH_QueueEnableHook (MH_ALL_HOOKS);
  MH_ApplyQueued     ();


  SetErrorMode (SEM_FAILCRITICALERRORS | SEM_NOALIGNMENTFAULTEXCEPT);

  SKIF_Util_SetThreadDescription (GetCurrentThread (), L"SKIF_MainThread");

  // Load the Direct3D DLLs alongside the init (see SKIF_D3DDllPreloadDone). Started after the LoadLibrary hooks above
  //   are in place. The modules stay loaded (SKIF_CreateDXGIFactory1 and SKIF_D3D11CreateDevice load them again).
  std::thread ([](void)
  {
    SKIF_Util_SetThreadDescription (GetCurrentThread (), L"SKIF_D3DDllPreload");

    const auto start = std::chrono::steady_clock::now ( );

    LoadLibraryExW (L"dxgi.dll",      nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    LoadLibraryExW (L"d3d11.dll",     nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    LoadLibraryExW (L"d3d10warp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);

    const auto factoryStart = std::chrono::steady_clock::now ( );

    IDXGIFactory2* pFactory = nullptr;
    if (SUCCEEDED (SKIF_DXGI_CreateDXGIFactory1 (__uuidof (IDXGIFactory2), (void **)&pFactory)))
      SKIF_D3DDllPreloadFactory = pFactory;

    SKIF_D3DDllPreloadFactoryMs = SKIF_StartupMs (factoryStart);
    SKIF_D3DDllPreloadMs      = SKIF_StartupMs (start);
    SKIF_D3DDllPreloadEndTime = SKIF_Util_timeGetTime1 ( );
    SKIF_D3DDllPreloadDone.store (true, std::memory_order_release);
    SKIF_D3DDllPreloadDone.notify_all ( );
  }).detach ( );

  //CoInitializeEx (nullptr, 0x0);
  OleInitialize (NULL); // Needed for IDropTarget

  // Initialize
  extern   CRITICAL_SECTION   VFSManifestSection;
  InitializeCriticalSection (&VFSManifestSection);

  if (StrStrIW (lpCmdLine, L"DisableOverlayMode") != NULL)
  {
    if (::IsUserAnAdmin ( ))
    {
      // HKLM\SYSTEM\CurrentControlSet\Control\GraphicsDrivers\ -> DisableOverlays (DWORD; 1 = disabled)
      // HKLM\SOFTWARE\Microsoft\Windows\Dwm\                   -> OverlayTestMode (DWORD; 5 = disabled)

      HKEY hKey;
      DWORD valueDisableOverlays = 1;
      DWORD valueOverlayTestMode = 5;

      if (ERROR_SUCCESS == RegOpenKeyExW (HKEY_LOCAL_MACHINE, LR"(SYSTEM\CurrentControlSet\Control\GraphicsDrivers\)", 0, KEY_READ | KEY_WRITE | KEY_WOW64_64KEY, &hKey))
      {
        RegSetKeyValueW (hKey, NULL, L"DisableOverlays", REG_DWORD, &valueDisableOverlays, sizeof(valueDisableOverlays));
        RegCloseKey     (hKey);
      }

      if (ERROR_SUCCESS == RegOpenKeyExW (HKEY_LOCAL_MACHINE, LR"(SOFTWARE\Microsoft\Windows\Dwm\)", 0, KEY_READ | KEY_WRITE | KEY_WOW64_64KEY, &hKey))
      {
        RegSetKeyValueW (hKey, NULL, L"OverlayTestMode", REG_DWORD, &valueOverlayTestMode, sizeof(valueOverlayTestMode));
        RegCloseKey     (hKey);
      }
    }

    else {
      MessageBox(NULL, L"The 'DisableOverlayMode' command line argument requires"
                       L" elevated permissions to work properly.",
                       L"Admin privileges required",
               MB_ICONERROR | MB_OK);
    }
  }

  if (StrStrIW (lpCmdLine, L"ResetOverlayMode") != NULL)
  {
    if (::IsUserAnAdmin ( ))
    {
      // HKLM\SYSTEM\CurrentControlSet\Control\GraphicsDrivers\ -> DisableOverlays (DWORD; 1 = disabled)
      // HKLM\SOFTWARE\Microsoft\Windows\Dwm\                   -> OverlayTestMode (DWORD; 5 = disabled)

      HKEY hKey;

      if (ERROR_SUCCESS == RegOpenKeyExW (HKEY_LOCAL_MACHINE, LR"(SYSTEM\CurrentControlSet\Control\GraphicsDrivers\)", 0, KEY_READ | KEY_WRITE | KEY_WOW64_64KEY, &hKey))
      {
        RegDeleteValueW (hKey, L"DisableOverlays");
        RegCloseKey     (hKey);
      }

      if (ERROR_SUCCESS == RegOpenKeyExW (HKEY_LOCAL_MACHINE, LR"(SOFTWARE\Microsoft\Windows\Dwm\)", 0, KEY_READ | KEY_WRITE | KEY_WOW64_64KEY, &hKey))
      {
        RegDeleteValueW (hKey, L"OverlayTestMode");
        RegCloseKey     (hKey);
      }
    }

    else {
      MessageBox(NULL, L"The 'ResetOverlayMode' command line argument requires"
                       L" elevated permissions to work properly.",
                       L"Admin privileges required",
               MB_ICONERROR | MB_OK);
    }
  }

  if (StrStrIW (lpCmdLine, L"RestartDisplDrv" ) != NULL)
  {
    if (::IsUserAnAdmin ( ))
    {
      if (! RestartDriver ( ))
        SKIF_Util_GetErrorAsMsgBox (L"Failed to restart display driver");
    }

    else {
      MessageBox(NULL, L"The 'RestartDisplDrv' command line argument requires"
                       L" elevated permissions to work properly.",
                       L"Admin privileges required",
               MB_ICONERROR | MB_OK);
    }
  }

  if (StrStrIW (lpCmdLine, L"RestartDWM" ) != NULL)
  {
    if (::IsUserAnAdmin ( ))
    {
      BOOL   dwmTerminated = 0;

      /* Error 5: Access Denied, so let's not even bother...
      PROCESSENTRY32W pe32 = SKIF_Util_FindProcessByName (L"dwm.exe");

      if (pe32.th32ProcessID != 0)
      {
        HANDLE DWMProcessHandle = OpenProcess (PROCESS_ALL_ACCESS, FALSE, pe32.th32ProcessID);

        if (DWMProcessHandle != NULL)
        {
          dwmTerminated = TerminateProcess (DWMProcessHandle, 0);
          CloseHandle (DWMProcessHandle);
        }
      }
      */

      dwmTerminated = (ShellExecuteW (nullptr, L"runas", L"taskkill", L"/f /im dwm.exe", nullptr, SW_SHOWNORMAL) > (HINSTANCE)32);

      if (dwmTerminated == 0)
        SKIF_Util_GetErrorAsMsgBox (L"Failed to restart DWM");
    }

    else {
      MessageBox(NULL, L"The 'RestartDWM' command line argument requires"
                       L" elevated permissions to work properly.",
                       L"Admin privileges required",
               MB_ICONERROR | MB_OK);
    }
  }

  // Don't stick around if any of these commands are being used.
  if (StrStrIW (lpCmdLine, L"DisableOverlayMode") != NULL ||
      StrStrIW (lpCmdLine, L"ResetOverlayMode")   != NULL ||
      StrStrIW (lpCmdLine, L"RestartDisplDrv" )   != NULL ||
      StrStrIW (lpCmdLine, L"RestartDWM" )        != NULL)
    ExitProcess (0x0);

  // Get the current time to use as a basis of how long the initialization took
  SKIF_startupTime = SKIF_Util_timeGetTime1();

  // [Startup] timing (verbose) of the steps until ImGui is initialized, logged there. Also how long the process ran
  //   before init (loading SKIF.exe and its DLLs, the C runtime, MinHook, OleInitialize, the cmd line checks above).
  double startupProcessMs = -1.0;
  {
    FILETIME ftCreation = { }, ftExit = { }, ftKernel = { }, ftUser = { }, ftNow = { };

    if (GetProcessTimes (GetCurrentProcess ( ), &ftCreation, &ftExit, &ftKernel, &ftUser))
    {
      SKIF_Util_GetSystemTimePreciseAsFileTime (&ftNow);

      ULARGE_INTEGER creation, now;
      creation.LowPart = ftCreation.dwLowDateTime; creation.HighPart = ftCreation.dwHighDateTime;
      now     .LowPart = ftNow     .dwLowDateTime; now     .HighPart = ftNow     .dwHighDateTime;

      startupProcessMs = std::round (static_cast <double> (now.QuadPart - creation.QuadPart) / 1000.0) / 10.0; // 100 ns units
    }
  }

  std::vector <std::pair <const char*, std::chrono::steady_clock::time_point>> startupSteps;
  startupSteps.reserve (16);
  startupSteps.emplace_back ("init", std::chrono::steady_clock::now ( ));
  auto _StartupStep = [&](const char* step) { startupSteps.emplace_back (step, std::chrono::steady_clock::now ( )); };

  // Process cmd line arguments (1/4) -- this sets up the necessary variables
  SKIF_Startup_ProcessCmdLineArgs (lpCmdLine);
  _StartupStep ("cmd line (1/4)");

  // This constructs these singleton objects
  static SKIF_CommonPathsCache& _path_cache = SKIF_CommonPathsCache::GetInstance ( ); // Does not rely on anything
  _StartupStep ("paths");
  static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( ); // Does not rely on anything
  _StartupStep ("registry settings");

  // Initialize SKIF
  SKIF_Initialize (lpCmdLine); // Relies on _path_cache and sets up logging
  _StartupStep ("SKIF_Initialize (logging)");

  plog::get()->setMaxSeverity((plog::Severity) _registry.iLogging);

  PLOG_INFO << "Max severity to log was set to " << _registry.iLogging;

  // Load the translations and apply the language of the UI (relies on logging and _path_cache)
  SKIF_L10n::GetInstance ( ).Initialize (std::wstring (_path_cache.specialk_install) + LR"(\Languages)", SK_WideCharToUTF8 (_registry.wsLanguage));
  _StartupStep ("localization");

  // A plug-in file opened from Explorer: installed by this instance, in a window of its own (also while SKIF is running),
  //   which quits once done. It leaves the last selected game to SKIF (as if already written), as it does not select any
  if (_Signal.PlugInPackage)
  {
    SKIF_Startup_OpenPlugIn (lpCmdLine);
    _registry._LastSelectedWritten = true;
  }

  // Detect if the system is running on a hybrid CPU (e.g. Intel Alder Lake). It moves a thread across every logical
  //   processor, which can take tens of ms (e.g. right after a restart), and nothing needs the result until SKIF has
  //   started (SKIF_OnStartupFinished sets _registry._ProcessorHasECores), so it runs on a thread of its own
  std::thread ([](void)
  {
    SKIF_Util_SetThreadDescription (GetCurrentThread (), L"SKIF_HybridDetect");
    SKIF_Util_IsHybridCPU ( ); // Runs the detection (SKIF_Util_GetProcessInfoHybridDetect)
  }).detach ( );

  // The preference for E-cores is set once SKIF has started (see SKIF_OnStartupFinished)
  _StartupStep ("starting the CPU detection");

  // This constructs the singleton object
  static SKIF_InjectionContext& _inject     = SKIF_InjectionContext::GetInstance ( ); // Relies on SKIF_Initialize (working dir) + _path_cache (cached paths) + logging

  // Process cmd line arguments (2/4)
  hWndOrigForeground = // Remember what third-party window is currently in the foreground
    GetForegroundWindow ( );
  SKIF_Startup_AddGame               (lpCmdLine);
  SKIF_Startup_LaunchGamePreparation (lpCmdLine);
  SKIF_Startup_LaunchURIPreparation  (lpCmdLine);
  _StartupStep ("injection context, cmd line (2/4)");

  // Force a one-time check so we know whether to start/stop the service...
  _inject._TestServletRunlevel (true);
  _StartupStep ("service runlevel");

  // If there already an instance of SKIF running we do not
  //   need to create a window to service the cmd line args
  // Process cmd line arguments (3/4)
  if (_Signal._RunningInstance)
  {
    PLOG_INFO << "An already running instance was detected.";

    SKIF_Startup_LaunchGameService         ( );
    SKIF_Startup_LaunchGame                ( );

    // The below only execute if SKIF is not used as a launcher
    SKIF_Startup_ProxyCommandLineArguments ( );
    if (! _registry.bAllowMultipleInstances)
      SKIF_Startup_RaiseRunningInstance    ( );
  }

  _StartupStep ("cmd line (3/4)");

  // Sets the current process app user model ID (used for jump lists and the like)
  if (FAILED (SKIF_Util_SetCurrentProcessExplicitAppUserModelID (SKIF_AppUserModelID)))
    PLOG_ERROR << "Call to SKIF_Util_SetCurrentProcessExplicitAppUserModelID failed!";
  _StartupStep ("app user model ID");

  SKIF_Startup_RegisterPlugInType ( );
  _StartupStep ("plug-in file type");

  // Load the SKIF.exe module (used to populate the icon here and there)
  hModSKIF =
    GetModuleHandleW (nullptr);

  //SKIF_Util_Debug_LogUserNames ( );

  // A plug-in is installed in a small window of its own, which is always shown as is (it asks, and has no notification icon)
  if (_Signal.PlugInPackage)
    nCmdShow = SW_SHOWNORMAL;

  // First round
  if (_Signal.Minimize)
    nCmdShow = SW_MINIMIZE;

  if (nCmdShow == SW_MINIMIZE && _registry.bCloseToTray)
    nCmdShow = SW_HIDE;

  // "Run: Minimized" uses SW_SHOWMINNOACTIVE but that causes an empty window on the desktop...? Weird...
  else if (nCmdShow == SW_SHOWMINNOACTIVE)
    nCmdShow = SW_MINIMIZE;

  // "Run: Maximized" uses SW_SHOWMAXIMIZED, which is handled in ImGui_ImplWin32_ShowWindow ( )

  // Second round
  if (nCmdShow == SW_MINIMIZE)
    startedMinimized = true;
  else if (nCmdShow == SW_HIDE)
    startedMinimized = SKIF_isTrayed = true;

  SKIF_nCmdShow = nCmdShow;

  // Check if Controlled Folder Access is enabled
  if (! _Signal.Launcher && ! _Signal.LauncherURI && ! _Signal.Quit && ! _Signal.ServiceMode && ! _Signal.PlugInPackage)
  {
    if (_registry.bDisableCFAWarning == false && SKIF_Util_GetControlledFolderAccess())
    {
      // TRANSLATORS: Controlled Folder Access is a feature of Windows (use the name Windows uses in your language)
      if (IDYES == MessageBox(NULL, W_("Controlled Folder Access is enabled in Windows and may prevent Special K and even some games from working properly. "
                                       "It is recommended to either disable the feature or add exclusions for games where Special K is used as well as SKIF (this application)."
                                       "\n\n"
                                       "Do you want to disable this warning for all future launches?"
                                       "\n\n"
                                       "Microsoft's support page with more information will open when you select any of the options below."),
                                    W_("Warning about Controlled Folder Access"),
                 MB_ICONWARNING | MB_YESNOCANCEL))
      {
        _registry.regKVDisableCFAWarning.putData (true);
      }

      SKIF_Util_OpenURI (L"https://support.microsoft.com/windows/allow-an-app-to-access-controlled-folders-b5b6627a-b008-2ca2-7931-7e51e912b034");
    }

    // Register SKIF in Windows to enable quick launching.

    PLOG_INFO << "Checking global registry values..."
              << "\n+------------------+-------------------------------------+"
              << "\n| Central path     | " << _registry.wsPath
              << "\n| App registration | " << _registry.wsAppRegistration
              << "\n+------------------+-------------------------------------+";

    SKIF_Util_RegisterApp ( );
  }

  _StartupStep ("CFA check, global registry values, app registration");

  // Generate install GUID if relevant and one does not exist
  SKIF_Util_GenerateInstallGUID ( );

  // Set up OS decorations
  SKIF_Util_UpdateAppColorMode ( );

  _StartupStep ("install GUID, app color mode");

  PLOG_INFO << "Creating notification icon...";

  // Create invisible notify window (for the traybar icon and notification toasts, and for doing D3D11 tests)
  WNDCLASSEX wcNotify =
  { sizeof (WNDCLASSEX),
            CS_CLASSDC, SKIF_Notify_WndProc,
            0L,         0L,
        NULL, nullptr,  nullptr,
              nullptr,  nullptr,
              SKIF_NotifyIcoClass,
              nullptr          };

  if (! ::RegisterClassEx (&wcNotify))
  {
    return 0;
  }

  // An instance installing a plug-in has a title of its own, so that SKIF started meanwhile does not take it for the
  //   running SKIF (SKIF_Startup_ProcessCmdLineArgs), while it still gets what is sent to every instance (e.g. Quit)
  SKIF_Notify_hWnd      =
    CreateWindowExW (                                            WS_EX_NOACTIVATE,
      wcNotify.lpszClassName, (_Signal.PlugInPackage) ? SKIF_NotifyIcoTitlePlugIn
                                                      : L"Special K Notification Icon", WS_ICONIC,
                         0, 0,
                         0, 0,
                   nullptr, nullptr,
        wcNotify.hInstance, nullptr
    );

  // Windows does not report MPO support for displays that are turned off, so keep track of that (see WM_POWERBROADCAST).
  //   The current state is sent on registration.
  HPOWERNOTIFY hDisplayPowerNotify =
    RegisterPowerSettingNotification (SKIF_Notify_hWnd, &GUID_CONSOLE_DISPLAY_STATE, DEVICE_NOTIFY_WINDOW_HANDLE);

  // Watches on network folders that could not be set up are tried again when the network changes
  SKIF_Util_RegisterNetworkEvents ( );

  hIcon = LoadIcon (hModSKIF, MAKEINTRESOURCE (IDI_SKIF));

  // The notify window has been created but not displayed.
  // Now we have a parent window to which a notification tray icon can be associated.
  //   It is created once SKIF has started (SKIF_OnStartupFinished), so that it doesn't delay the first frame, unless
  //   SKIF starts minimized or to the tray, or runs without its window: then it is needed right away.
  //     Not for a plug-in: its window is a small one of its own, which quits once done (and SKIF may be running)
  if (_Signal.PlugInPackage)
    PLOG_INFO << "No notification icon, as this instance installs a plug-in.";

  else if (startedMinimized || SKIF_isTrayed || _Signal.Launcher || _Signal.LauncherURI || _Signal.Quit || _Signal.ServiceMode)
  {
    SKIF_Shell_CreateNotifyIcon       ();
    SKIF_Shell_CreateUpdateNotifyMenu ();
  }

  else
    SKIF_NotifyIconDeferred = true;

  _StartupStep ("notification window");

  // Initialize the gamepad input child thread
  static SKIF_GamePadInputHelper& _gamepad =
         SKIF_GamePadInputHelper::GetInstance ( );

  // If there were not an instance of SKIF already running
  //   we need to handle any remaining tasks here after
  //   we have a window ready to handle remaining cmds
  // Process cmd line arguments (4/4)
  if (! _Signal._RunningInstance || _registry.bAllowMultipleInstances)
  {
    if (! _Signal._GamePath.empty())
    {
      SKIF_Startup_LaunchGameService ( );
      SKIF_Startup_LaunchGame        ( );
      _registry.bMiniMode = true;

      // We do not want the Steam overlay to draw upon SKIF so we have to disable it,
      // though we need to set this _after_ we have launched any game but before we set up Direct3D.
      // It is later removed when the user switches away from the small mode
      PLOG_INFO << "Setting SteamNoOverlayUIDrawing to prevent the Steam overlay from hooking SKIF...";
      SKIF_Util_SetEnvironmentVariable (L"SteamNoOverlayUIDrawing", L"1");
      SteamOverlayDisabled = true;
    }

    // If we are not acting as a launcher,
    //   send messages to ourselves.
    else {
      _Signal._RunningInstance = SKIF_Notify_hWnd;
      SKIF_Startup_ProxyCommandLineArguments ( );

      // If we are starting the service,
      //   let us start in small mode
      //if (_Signal.Start)
      //  _registry.bMiniMode = true;

      if (_Signal.ServiceMode)
        _registry.bMiniMode = true;

      // Installing a plug-in: in mini mode, which shows how far it got, until it is done
      if (_Signal.PlugInPackage)
        _registry.bMiniMode = true;

      // If we are intending to quit, let us
      //   start in small mode so that the
      //     updater etc are not executed...
      if (_Signal.Quit)
        _registry.bMiniMode = true;
    }
  }

  // Restore the maximized state of the last session, unless we are starting in mini mode
  //   or were asked to start minimized/hidden (or maximized, in which case it already is)
  if (_registry.bUIMaximized && ! _registry.bMiniMode &&
     (SKIF_nCmdShow == SW_SHOWNORMAL || SKIF_nCmdShow == SW_SHOWDEFAULT || SKIF_nCmdShow == SW_SHOW))
  {
    PLOG_INFO << "Restoring the maximized state of the last session...";
    SKIF_nCmdShow = SW_SHOWMAXIMIZED; // Handled in ImGui_ImplWin32_ShowWindow ( )
  }

  _StartupStep ("cmd line (4/4), window mode");

  {
    std::ostringstream steps;

    for (size_t i = 1; i < startupSteps.size ( ); i++)
      steps << ((i > 1) ? ", " : "") << SKIF_StartupMs (startupSteps [i - 1].second, startupSteps [i].second) << " ms " << startupSteps [i].first;

    PLOG_VERBOSE << "[Startup] The process ran for " << startupProcessMs << " ms before init. Init -> ImGui took "
                 << SKIF_StartupMs (startupSteps.front ( ).second, startupSteps.back ( ).second) << " ms: " << steps.str ( ) << ".";
  }

  // ImGui is initialized before Direct3D, so the font atlas can be built while the D3D device is created (see below)
  PLOG_INFO << "Initializing ImGui...";

  // Setup Dear ImGui context
  IMGUI_CHECKVERSION   ();
  ImGui::CreateContext ();

  ImGuiIO& io =
    ImGui::GetIO ();

  (void)io; // WTF does this do?!

  io.IniFilename = "SKIF.ini";                                // nullptr to disable imgui.ini
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;       // Enable Keyboard Controls
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;        // Enable Gamepad Controls
//io.ConfigFlags |= ImGuiConfigFlags_NavEnableSetMousePos;
//io.ConfigFlags |= ImGuiConfigFlags_DpiEnableScaleFonts;     // FIXME-DPI: THIS CURRENTLY DOESN'T WORK AS EXPECTED. DON'T USE IN USER APP!
//io.ConfigFlags |= ImGuiConfigFlags_DpiEnableScaleViewports; // FIXME-DPI

  // Viewports
  io.ConfigFlags |= ImGuiConfigFlags_ViewportsEnable;         // Enable Multi-Viewport / Platform Windows
  io.ConfigViewportsNoAutoMerge      =  true; // Having this set to false can cause child windows to break unless using ImGuiWindowClass { .ViewportFlagsOverrideSet |= ImGuiViewportFlags_NoAutoMerge }
  io.ConfigViewportsNoTaskBarIcon    = false;
  io.ConfigViewportsNoDecoration     = false; // We want decoration (OS-provided animations etc)
  io.ConfigViewportsNoDefaultParent  = false;

  // Docking
//io.ConfigFlags |= ImGuiConfigFlags_DockingEnable; // Enable Docking
//io.ConfigDockingAlwaysTabBar       = false;
//io.ConfigDockingTransparentPayload =  true;

#ifndef _DEBUG
  io.ConfigDebugHighlightIdConflicts = false; // ImGui 1.91+: avoid showing ID-conflict warnings to users
#endif

  // Main window override flags
  ImGuiWindowClass SKIF_AppWindow;
  // This prevents the main window from ever being merged into the implicit Debug##Default fallback window...
  // ... which works around a pesky bug that occurs on OS snapping/resizing...
  // ... which was caused by io.ConfigViewportsNoAutoMerge being set to false...
  SKIF_AppWindow.ViewportFlagsOverrideSet |= ImGuiViewportFlags_NoAutoMerge;

  // Enable ImGui's debug logging output, except InputRouting as that is insanely spammy...
  ImGui::GetCurrentContext()->DebugLogFlags =  ImGuiDebugLogFlags_OutputToTTY | ((_registry.isDevLogging())
                                            ? (ImGuiDebugLogFlags_EventMask_ & ~ImGuiDebugLogFlags_EventInputRouting)
                                            :  ImGuiDebugLogFlags_EventViewport);

  // Setup Dear ImGui style
  ImGuiStyle& style =
      ImGui::GetStyle ( );
  SKIF_ImGui_SetStyle (&style);

#if 0
  // When viewports are enabled we tweak WindowRounding/WindowBg
  //   so platform windows can look identical to regular ones.

  if (io.ConfigFlags & ImGuiConfigFlags_ViewportsEnable)
  {
    style.WindowRounding               = 5.0F;
    style.Colors [ImGuiCol_WindowBg].w = 1.0F;
  }
#endif

  // Setup Platform/Renderer bindings
  PLOG_INFO << "Initializing ImGui Win32 platform...";
  ImGui_ImplWin32_Init (nullptr); // This sets up a separate window/hWnd as well, though it will first be created at the end of the main loop

  // Per-monitor DPI: ImGui calls this from Begin ()/End () when switching to a window on another viewport,
  //   which scales the style and fonts of each window to the DPI of the monitor it is on
  ImGui::GetPlatformIO ( ).Platform_OnChangedViewport = SKIF_ImGui_OnChangedViewport;

  //SKIF_Util_GetMonitorHzPeriod (SKIF_hWnd, MONITOR_DEFAULTTOPRIMARY, dwDwmPeriod);
  //OutputDebugString((L"Initial refresh rate period: " + std::to_wstring (dwDwmPeriod) + L"\n").c_str());

  // Message queue/pump
  MSG msg = { };

  RepositionSKIF   = (! PathFileExistsW (L"SKIF.ini") || _registry.bOpenAtCursorPosition);

  // Add the status bar if it is not disabled
  SKIF_ImGui_AdjustAppModeSize (NULL);

  // Initialize ImGui fonts
  PLOG_INFO << "Initializing ImGui fonts...";
  SKIF_ImGui_SetUILanguage (SKIF_L10n::GetInstance ( ).GetLanguage ( )); // Font order and regional font of the UI language
  SKIF_ImGui_InitFonts (SKIF_ImGui_FontSizeDefault, (! _Signal.Launcher && ! _Signal.LauncherURI && ! _Signal.Quit && ! _Signal.ServiceMode && ! _Signal.PlugInPackage) );

  // Since ImGui 1.92 there is no font atlas to build up front: glyphs are rasterized when they are first drawn,
  //   and the renderer backend creates the atlas texture on the first frame.

  PLOG_INFO << "Initializing Direct3D...";

  DWORD temp_time = SKIF_Util_timeGetTime1();

  // Initialize Direct3D
  if (! CreateDeviceD3D (SKIF_Notify_hWnd))
  {
    CleanupDeviceD3D ();
    return 1;
  }

  PLOG_DEBUG << "Operation [CreateDeviceD3D] took " << (SKIF_Util_timeGetTime1() - temp_time) << " ms.";

  // Register to be notified if the effective power mode changes
  //SKIF_Util_SetEffectivePowerModeNotifications (true); // (this serves no purpose yet)

  // The DropTarget object used for drag-and-drop support for new covers
  static SKIF_DropTargetObject& _drag_drop  = SKIF_DropTargetObject::GetInstance ( );

  PLOG_INFO << "Initializing ImGui D3D11 platform...";
  ImGui_ImplDX11_Init  (SKIF_pd3dDevice, SKIF_pd3dDeviceContext);

  // [Startup] timing (verbose) of the window callbacks until the first present
  SKIF_StartupTimedCallbacks_Install ( );

  // Variable related to continue/pause processing behaviour
  bool HiddenFramesContinueProcessing = true;  // We always have hidden frames that require to continue processing on init
  bool svcTransitionFromPendingState  = false; // This is used to continue processing if we transitioned over from a pending state (which kills the refresh timer)

  bool repositionToCenter = false;

  // Toggle ImGui Debug + Demo windows
  bool showImGuiDebugDemo = false;

  // Do final checks and actions if we are expected to live longer than a few seconds
  if (! _Signal.Launcher && ! _Signal.LauncherURI && ! _Signal.Quit && ! _Signal.ServiceMode && ! _Signal.PlugInPackage)
  {
    // Register HDR toggle hotkey (if applicable)
    SKIF_Util_RegisterHotKeyHDRToggle (_registry.kbToggleHDRDisplay.getKeybind());

    // Register service (auto-stop) hotkey
    SKIF_Util_RegisterHotKeySVCTemp   (_registry.kbStartService.getKeybind());
  }

  // The gamepad input thread is spawned once startup has finished (see SKIF_OnStartupFinished)

  PLOG_INFO << "Initializing updater...";
  // Initialize the updater
  static SKIF_Updater& _updater =
         SKIF_Updater::GetInstance ( );

  // Finish startup after 5 seconds if nothing has been presented by then (see SKIF_OnStartupFinished)
  if (SKIF_Notify_hWnd != NULL)
    SetTimer (SKIF_Notify_hWnd, cIDT_TIMER_STARTUP, 5000, &SKIF_StartupTimerProc);

  // Main loop
  PLOG_INFO << "Entering main loop...";
  SKIF_firstFrameTime = SKIF_Util_timeGetTime1 ( );

  // [Startup] timing (verbose): the frames until the first one has been presented
  bool  startupTiming     = true;
  int   startupFrame      = 0;
  DWORD startupFrameEnd   = 0;
  DWORD startupNewFrame   = 0, // Before ImGui_ImplDX11_NewFrame ( )
        startupUI         = 0, // After ImGui::NewFrame ( )
        startupLibrary    = 0, // Time spent in SKIF_UI_Tab_DrawLibrary ( )
        startupRender     = 0, // Before ImGui::Render ( )
        startupRendered   = 0; // After ImGui::Render ( )

  while (! SKIF_Shutdown.load() ) // && IsWindow (hWnd) )
  {
    const DWORD frameStart = SKIF_Util_timeGetTime1 ( );

    if (startupTiming && startupFrame > 0)
      PLOG_VERBOSE << "[Startup] Waited " << (frameStart - startupFrameEnd) << " ms before frame " << (startupFrame + 1) << ".";
    // Reset on each frame
    SKIF_MouseDragMoveAllowed = true;
    coverFadeActive           = false; // Assume there's no cover fade effect active
    msg                       = { };
    static UINT uiLastMsg     = 0x0;

#ifdef DEBUG

    // When built in debug mode, we should check if a debugger has been attached
    //   on every frame to identify and output to debuggers attached later
    if (! SKIF_debuggerPresent)
    {
      BOOL isRemoteDebuggerPresent = FALSE;
      CheckRemoteDebuggerPresent (SKIF_Util_GetCurrentProcess(), &isRemoteDebuggerPresent);

      if (isRemoteDebuggerPresent || IsDebuggerPresent())
      {
        static plog::DebugOutputAppender<plog::TxtFormatter> debugOutputAppender;
        plog::get()->addAppender (&debugOutputAppender);
        SKIF_debuggerPresent = true;
      }
    }

#endif // DEBUG

    // Hotkeys (include/utility/hotkeys.h lists them all, with their scopes)
    //   Detected with ImGui::Shortcut ( ) during the previous frame ("Hotkeys: Main" in the main window, "Hotkeys: App" after
    //     all windows), and acted on during this frame, as the appearance ones (F6-F9) have to be applied before
    //       ImGui::NewFrame ( ). The same timing as when the keys were polled here (which read the previous frame's input).
    //         Some are also set by buttons further down (Ctrl+Q, Ctrl+T, Ctrl+Shift+M)
    bool hotkeyF5         = s_hotkeysPressed.F5,         // Library/Hardware/Settings: Refresh data
         hotkeyF6         = s_hotkeysPressed.F6,         // Appearance: Toggle DPI scaling
         hotkeyF7         = s_hotkeysPressed.F7,         // Appearance: Cycle between color themes
         hotkeyF8         = s_hotkeysPressed.F8,         // Appearance: Toggle UI borders
         hotkeyF9         = s_hotkeysPressed.F9,         // Appearance: Toggle color depth
         hotkeyF11        = s_hotkeysPressed.F11,        // Appearance: Toggle app mode (Library/Service)
         hotkeyCtrlQ      = s_hotkeysPressed.CtrlQ,      // Close the app
         hotkeyCtrlW      = s_hotkeysPressed.CtrlW,      // Close the app (from the main window)
         hotkeyCtrlR      = s_hotkeysPressed.CtrlR,      // Library/Hardware/Settings: Refresh data
         hotkeyCtrlT      = s_hotkeysPressed.CtrlT,      // Appearance: Toggle app mode (Library/Service)
         hotkeyCtrlA      = s_hotkeysPressed.CtrlA,      // Library: Add game
         hotkeyCtrl1      = s_hotkeysPressed.Ctrl1,      // Switch to Library
         hotkeyCtrl2      = s_hotkeysPressed.Ctrl2,      // Switch to Monitor
         hotkeyCtrl3      = s_hotkeysPressed.Ctrl3,      // Switch to Hardware
         hotkeyCtrl4      = s_hotkeysPressed.Ctrl4,      // Switch to Settings
         hotkeyCtrl5      = s_hotkeysPressed.Ctrl5,      // Switch to About
         hotkeyCtrlShiftN = s_hotkeysPressed.CtrlShiftN, // Open an INI Editor
         hotkeyCtrlShiftM = s_hotkeysPressed.CtrlShiftM, // Local Manager
         hotkeyCtrlShiftD = s_hotkeysPressed.CtrlShiftD; // ImGui Debug + Demo
    s_hotkeysPressed = { };

    // The window of a plug-in is only that: it does not switch to SKIF's other modes, or open its other windows
    if (_Signal.PlugInPackage)
      hotkeyF11 = hotkeyCtrlT = hotkeyCtrlA = hotkeyCtrlShiftN = hotkeyCtrlShiftM = false;

    bool minimizeWindow = false; // Replaced old Ctrl+N boolean
    bool toggleMaximize = false; // Maximize the window, or restore it if it is already maximized

    auto _TranslateAndDispatch = [&](void) -> bool
    {
      while (! SKIF_Shutdown.load() && PeekMessage (&msg, 0, 0U, 0U, PM_REMOVE))
      {
        if (msg.message == WM_QUIT)
        {
          SKIF_Shutdown.store (true);
          SKIF_ExitCode = (int) msg.wParam;
          return false; // return false on exit or system shutdown
        }

        // There are four different window procedures that a message can be dispatched to based on the HWND of the message
        //
        //                           SKIF_Notify_WndProc ( )  <=  SKIF_Notify_hWnd                         :: Handles messages meant for the notification icon.
        //                                  SKIF_WndProc ( )  <=  SKIF_Notify_hWnd                         :: Handles all custom SKIF window messages and actions.
        //                                                                                                    - Gets called by SKIF_Notify_WndProc ( ).
        //
        // ImGui_ImplWin32_WndProcHandler_PlatformWindow ( )  <=  SKIF_ImGui_hWnd, Other HWNDs             :: Handles messages meant for the overarching ImGui Platform window of SKIF, as well as any
        //                                                                                                      additional swapchain windows (menus/tooltips that stretches beyond SKIF_ImGui_hWnd).
        // ImGui_ImplWin32_WndProcHandler                ( )  <=  SKIF_ImGui_hWnd, Other HWNDs             :: Handles mouse/key input and focus events for ImGui platform windows.
        //                                                                                                    - Gets called by ImGui_ImplWin32_WndProcHandler_PlatformWindow ( ).
        //
        TranslateMessage (&msg);
        DispatchMessage  (&msg);

        if (msg.hwnd == 0) // Don't redraw on thread messages
          msgDontRedraw = true;

        if (msg.message == WM_MOUSEMOVE)
        {
          static LPARAM lParamPrev;
          static WPARAM wParamPrev;

          // Workaround for a bug in System Informer where it sends a fake WM_MOUSEMOVE message to the window the cursor is over
          // Ignore the message if WM_MOUSEMOVE has identical data as the previous msg
          if (msg.lParam == lParamPrev &&
              msg.wParam == wParamPrev)
            msgDontRedraw = true;
          else {
            lParamPrev = msg.lParam;
            wParamPrev = msg.wParam;
          }
        }

        uiLastMsg = msg.message;
      }

      return ! SKIF_Shutdown.load(); // return false on exit or system shutdown
    };

    // A .skplugin opened (by this instance, or handed over by another): its next step (once the library is in, it installs)
    SKIF_PlugIn_ProcessPending ( );

    // Started to install a plug-in: done with it (installed, declined or failed), so quit, as the launcher does once
    //   the game has started; not if the user expanded the window (which clears the signal)
    static bool
        plugInQuitPosted = false;
    if (_Signal.PlugInPackage && ! plugInQuitPosted && ! SKIF_PlugIn_IsPending ( ))
    {   plugInQuitPosted = true;
      PLOG_INFO << "Terminating as the plug-in file has been handled...";
      PostQuitMessage (0);
    }

    static bool restoreOnInjExitAck = false;

    // Injection acknowledgment; minimize SKIF
    if (                     hInjectAckEx.m_h != 0 &&
        WaitForSingleObject (hInjectAckEx.m_h,   0) == WAIT_OBJECT_0)
    {
      PLOG_DEBUG << "Injection was acknowledged!";
      hInjectAckEx.Close ();

      if (SKIF_ImGui_hWnd != NULL)
      {
        // Set up exit acknowledge as well
        if (_registry.bRestoreOnGameExit)
          restoreOnInjExitAck = ! startedMinimized && ! IsIconic (SKIF_ImGui_hWnd) && ! SKIF_isTrayed;

        if (_registry.bMinimizeOnGameLaunch && ! IsIconic (SKIF_ImGui_hWnd) && ! SKIF_isTrayed)
          ShowWindowAsync (SKIF_ImGui_hWnd, SW_SHOWMINNOACTIVE);
      }

      // If we do not use auto-stop mode, reset the signal
      if (! _inject.bAckInj && _inject.bCurrentState)
        _inject.SetInjectAckEx (true);
    }

    // Exit acknowledgement; restores SKIF
    if (                     hInjectExitAckEx.m_h != 0 &&
        WaitForSingleObject (hInjectExitAckEx.m_h,   0) == WAIT_OBJECT_0)
    {
      PLOG_DEBUG << "Game exit was acknowledged!";
      hInjectExitAckEx.Close ();

      if (_registry.bRestoreOnGameExit && restoreOnInjExitAck && (SKIF_ImGui_hWnd != NULL) && IsIconic (SKIF_ImGui_hWnd))
        SendMessage (SKIF_Notify_hWnd, WM_SKIF_RESTORE, 0x0, 0x0);

      restoreOnInjExitAck = false;

      // If we do not use auto-stop mode, reset the signal
      if (! _inject.bAckInj && _inject.bCurrentState)
        _inject.SetInjectExitAckEx (true);
    }

    // Injection acknowledgment; shutdown service
    if (                     hInjectAck.m_h != 0 &&
        WaitForSingleObject (hInjectAck.m_h,   0) == WAIT_OBJECT_0)
    {
      PLOG_DEBUG << "Injection was acknowledged, service is being stopped!";
      hInjectAck.Close ();

      SKIF_Startup_SetGameAsForeground ( );

      _inject.bAckInjSignaled = true;
      _inject._StartStopInject (true);
    }

    // If SKIF is acting as a temporary launcher, exit when the running service has been stopped
    if (_registry._ExitOnInjection && _inject.runState == SKIF_InjectionContext::RunningState::Stopped)
    {
      static DWORD dwExitDelay = SKIF_Util_timeGetTime() + _registry.iNotificationsDuration;

      // MessageDuration seconds delay to allow Windows to send both notifications properly
      // If notifications are disabled, exit immediately
      if (_registry.iNotifications == 0 ||
         (dwExitDelay < SKIF_Util_timeGetTime()))
      {
        SKIF_Startup_SetGameAsForeground ( );

        PLOG_INFO << "Terminating as the app is set to exit on injection...";

        _registry._ExitOnInjection = false;
        //PostMessage (hWnd, WM_QUIT, 0, 0);
        PostQuitMessage (0);
      }
    }

    // Attempt to set the game window as foreground after SKIF's window has appeared
    static bool
        runPostWindowCreation =  true;
    if ((_Signal.Launcher || _Signal.LauncherURI) &&
        runPostWindowCreation && SKIF_ImGui_hWnd != NULL)
    {   runPostWindowCreation =  false;
      SKIF_Startup_SetGameAsForeground ( );
    }

    // Window stuff

    ImRect rectCursorMonitor; // RepositionSKIF

    // RepositionSKIF -- Step 1: Retrieve monitor of cursor
    if (RepositionSKIF)
    {
      ImRect t;
      for (int monitor_n = 0; monitor_n < ImGui::GetPlatformIO().Monitors.Size; monitor_n++)
      {
        const ImGuiPlatformMonitor& tmpMonitor = ImGui::GetPlatformIO().Monitors[monitor_n];
        t = ImRect(tmpMonitor.MainPos, (tmpMonitor.MainPos + tmpMonitor.MainSize));

        POINT               mouse_screen_pos = { };
        if (::GetCursorPos (&mouse_screen_pos))
        {
          ImVec2 os_pos = ImVec2( (float)mouse_screen_pos.x,
                                  (float)mouse_screen_pos.y );
          if (t.Contains (os_pos))
          {
            rectCursorMonitor = t;
            //SKIF_ImGui_GlobalDPIScale = (_registry.bDPIScaling) ? tmpMonitor.DpiScale : 1.0f;
          }
        }
      }
    }

    SKIF_vecServiceMode     = SKIF_vecServiceModeDefault  * SKIF_ImGui_MainDPIScale;
    SKIF_vecHorizonMode     = SKIF_vecHorizonModeAdjusted * SKIF_ImGui_MainDPIScale;
    SKIF_vecRegularMode     = SKIF_vecRegularModeAdjusted * SKIF_ImGui_MainDPIScale;

    // Add support for an even smaller regular mode, at 800x675, but only if the regular size 1000x944 can't be used
    if (monitor_extent.GetWidth() > 0)
    {
      if ((SKIF_vecRegularMode.x > monitor_extent.GetWidth () ||
           SKIF_vecRegularMode.y > monitor_extent.GetHeight()))
      {
        SKIF_vecRegularMode.x = 800.0f * SKIF_ImGui_MainDPIScale;
        SKIF_vecRegularMode.y = 675.0f * SKIF_ImGui_MainDPIScale;
      }
    }

    SKIF_vecServiceMode     = ImFloor (SKIF_vecServiceMode);
    SKIF_vecHorizonMode     = ImFloor (SKIF_vecHorizonMode);
    SKIF_vecRegularMode     = ImFloor (SKIF_vecRegularMode);

    /*
    SKIF_vecCurrentMode =
                  (_registry.bMiniMode) ? SKIF_vecServiceMode :
                  (_registry.bHorizonMode) ? SKIF_vecHorizonMode :
                                             SKIF_vecRegularMode ;
    */

    // F6 to toggle DPI scaling
    if (changedHiDPIScaling || hotkeyF6)
    {
      // We only change bDPIScaling if ImGui::Checkbox (settings tab) was not used,
      //   as otherwise it have already been changed to reflect its new value
      if (! changedHiDPIScaling)
        _registry.bDPIScaling =        ! _registry.bDPIScaling;
      _registry.regKVDPIScaling.putData (_registry.bDPIScaling);

      changedHiDPIScaling = false;

      // Take the current display into account
      HMONITOR monitor =
        ::MonitorFromWindow (SKIF_ImGui_hWnd, MONITOR_DEFAULTTONEAREST);

      SKIF_ImGui_MainDPIScale = (_registry.bDPIScaling) ? ImGui_ImplWin32_GetDpiScaleForMonitor (monitor) : 1.0f;

      // Divide the window size with its associated DPI scale to get the base size, then multiply with the new DPI scale
      SKIF_vecCurrentModeNext = (SKIF_vecCurrentMode / SKIF_ImGui_MainDPIScale_Last) * SKIF_ImGui_MainDPIScale;

      ImGuiStyle            newStyle;
      SKIF_ImGui_SetStyle (&newStyle);

      SKIF_ImGui_AdjustAppModeSize (monitor);

      if (IsZoomed (SKIF_ImGui_hWnd))
        repositionToCenter   = true;
    }

    // Restore the last remembered window size on launch,
    //   but only if we are not running in service mode!
    static bool
        applySizeOnLaunch = true;
    if (applySizeOnLaunch)
    {   applySizeOnLaunch = false;

      if (! _registry.bMiniMode && _registry.iUIWidth > 0 && _registry.iUIHeight > 0)
        SKIF_vecCurrentModeNext =
                       ImVec2 (static_cast<float> (_registry.iUIWidth),
                               static_cast<float> (_registry.iUIHeight));
      else
        SKIF_vecCurrentModeNext =
                      (_registry.bMiniMode)    ? SKIF_vecServiceMode :
                      (_registry.bHorizonMode) ? SKIF_vecHorizonMode :
                                                 SKIF_vecRegularMode ;
    }

    // SKIF_vecCurrentModeNext 1/2
    if (SKIF_vecCurrentModeNext.x != 0.0f)
    {
      // Shrink the window on low-res displays (will be applied on the next frame)
      // Emulates auto-horizon mode
      if (ImGui::GetFrameCount() > 2 &&
          (SKIF_vecCurrentModeNext.x > monitor_extent.GetWidth () ||
           SKIF_vecCurrentModeNext.y > monitor_extent.GetHeight()))
      {
        float arWindow = SKIF_vecCurrentModeNext.x / SKIF_vecCurrentModeNext.y;

        if (monitor_extent.GetWidth() < SKIF_vecCurrentModeNext.x)
        {
          SKIF_vecCurrentModeNext.x = monitor_extent.GetWidth();
          SKIF_vecCurrentModeNext.y = SKIF_vecCurrentModeNext.x / arWindow;
        }

        if (monitor_extent.GetHeight() < SKIF_vecCurrentModeNext.y)
        {
          SKIF_vecCurrentModeNext.y = monitor_extent.GetHeight();
          SKIF_vecCurrentModeNext.x = SKIF_vecCurrentModeNext.y * arWindow;
        }
      }

      SKIF_vecCurrentMode = SKIF_vecCurrentModeNext;
    }

    static bool newHorizonMode = _registry.bHorizonMode;
    static bool newServiceMode = _registry.bMiniMode;

    // Change mode based on window size
    static ImVec2
        last_size  = ImVec2 (0, 0);
    if (last_size != SKIF_vecCurrentMode)
    {   last_size  = SKIF_vecCurrentMode;

      // Regular mode
      if (     SKIF_vecCurrentMode.x >= SKIF_vecRegularMode.x &&
               SKIF_vecCurrentMode.y >= SKIF_vecRegularMode.y)
      {
        newServiceMode = false;
        newHorizonMode = false;
      }

      // Enable service mode
      else if (SKIF_vecCurrentMode.x <= SKIF_vecServiceMode.x * 1.2f &&
               SKIF_vecCurrentMode.y <= SKIF_vecServiceMode.y * 1.2f)
      {
        newServiceMode = true;
      }

      // Enable horizon mode (when above a certain width *and* below a certain height)
      else //if (SKIF_vecCurrentMode.x >= SKIF_vecHorizonMode.x * 0.6f &&
           //    SKIF_vecCurrentMode.y <= SKIF_vecHorizonMode.y * 1.2f)
      {
        newServiceMode = false;
        newHorizonMode = true;
      }

      // Enforce monitor boundaries on resizes (once the mouse button is let go)
      //RespectMonBoundaries = true;
    }

    // Apply new service mode state
    if (newServiceMode != _registry.bMiniMode)
    {
      _registry.bMiniMode = newServiceMode;
      _registry._ExitOnInjection = false;

      PLOG_DEBUG << "Switched to " << ((_registry.bMiniMode) ? "Service mode" : "App mode");

      SKIF_ImGui_AdjustAppModeSize (NULL);

      if (IsZoomed (SKIF_ImGui_hWnd))
        repositionToCenter   = true;

      if (SteamOverlayDisabled)
      {
        PLOG_INFO << "Removing the SteamNoOverlayUIDrawing variable to prevent pollution...";
        SKIF_Util_SetEnvironmentVariable (L"SteamNoOverlayUIDrawing", NULL);
        SteamOverlayDisabled = false;
      }

      // If we switch to small mode, close all popups
      if (newServiceMode)
      {
        ImGui::ClosePopupsOverWindow (ImGui::GetCurrentWindowRead ( ), false);
      }

      // If we switch back to large mode, re-open a few specific ones
      else {
        if (AddGamePopup == PopupState_Opened)
          AddGamePopup = PopupState_Open;

        // If SKIF was used as a launcher, initialize stuff that we did not set up while in the small mode
        if (_Signal.Launcher || _Signal.LauncherURI || _Signal.Quit || _Signal.ServiceMode || _Signal.PlugInPackage)
        {   _Signal.Launcher =  _Signal.LauncherURI =  _Signal.Quit =  _Signal.ServiceMode =  _Signal.PlugInPackage = false;

          // Register HDR toggle hotkey (if applicable)
          SKIF_Util_RegisterHotKeyHDRToggle (_registry.kbToggleHDRDisplay.getKeybind());

          // Register service (auto-stop) hotkey
          SKIF_Util_RegisterHotKeySVCTemp   (_registry.kbStartService.getKeybind());

          /*
          // Check for the presence of an internet connection
          if (SUCCEEDED (hrNLM))
          {
            VARIANT_BOOL connStatus = 0;
            dwNLM = SKIF_Util_timeGetTime ( );

            PLOG_DEBUG << "Checking for an online connection...";
            if (SUCCEEDED (pNLM->get_IsConnectedToInternet (&connStatus)))
              SKIF_NoInternet = (VARIANT_FALSE == connStatus);
          }
          */

          // Kickstart the update thread
          SK_RunOnce (
            _updater.CheckForUpdates ( );
          )
        }
      }
    }

    // Apply new horizon mode state
    // Should auto-engage at a window size of 625x820px or above
    else if (newHorizonMode != _registry.bHorizonMode)
    {
      _registry.bHorizonMode  =                   newHorizonMode;
      _registry.regKVHorizonMode.putData (_registry.bHorizonMode);

      PLOG_DEBUG << "Switched to " << ((_registry.bHorizonMode) ? "Horizon mode" : "App mode");

      SKIF_ImGui_AdjustAppModeSize (NULL);

      if (IsZoomed (SKIF_ImGui_hWnd))
        repositionToCenter   = true;
    }

    // F8 to toggle UI borders
    if (hotkeyF8)
    {
      _registry.bUIBorders = ! _registry.bUIBorders;
      _registry.regKVUIBorders.putData (_registry.bUIBorders);

      invalidateStyle = true;
    }

    // Apply any changes to the ImGui style
    // Do it at the beginning of frames to prevent ImGui::Push... from affecting the styling
    // Note that Win11 rounded border color won't be applied until after a restart

    // F7 to cycle between color themes
    if ( invalidateStyle || (_registry.iStyleTemp != _registry.iStyle) || hotkeyF7)
    {    invalidateStyle = false;

      if ((_registry.iStyleTemp != _registry.iStyle) || hotkeyF7)
      {
        _registry.iStyle            = (_registry.iStyleTemp != _registry.iStyle)
                                    ?  _registry.iStyleTemp
                                    : (_registry.iStyle + 1) % UIStyle_COUNT;
        _registry.regKVStyle.putData  (_registry.iStyle);
        _registry.iStyleTemp        =  _registry.iStyle;
      }

      ImGuiStyle            newStyle;
      SKIF_ImGui_SetStyle (&newStyle);

      extern void
        SKIF_ImGui_ImplWin32_UpdateDWMBorders (void);
        SKIF_ImGui_ImplWin32_UpdateDWMBorders (    );
    }

    // F9 to cycle between color depths
    if (hotkeyF9)
    {
      if (_registry.iHDRMode > 0 && SKIF_Util_IsHDRActive (NULL))
        _registry.iHDRMode = 1 + (_registry.iHDRMode % 2); // Cycle between 1 (10 bpc) and 2 (16 bpc)
      else
        _registry.iSDRMode = (_registry.iSDRMode + 1) % 3; // Cycle between 0 (8 bpc), 1 (10 bpc), and 2 (16 bpc)

      RecreateSwapChains = true;
    }

    // Apply a change of the UI language (Settings tab) at the beginning of frames, so a frame never mixes two languages
    if (SKIF_L10n::GetInstance ( ).ApplyPendingLanguage ( ))
    {
      if (SKIF_ImGui_SetUILanguage (SKIF_L10n::GetInstance ( ).GetLanguage ( )))
        invalidateFonts = true;

      // Rebuild what is built once, in the language at the time: the notification area menu and the jump list
      if (hMenu != NULL)
        SKIF_Shell_CreateUpdateNotifyMenu ( );

      if (SKIF_ImGui_hWnd != NULL && SKIF_FirstPresentDone)
        SKIF_Shell_CreateJumpListAsync ( );
    }

    // Should we invalidate the fonts and/or recreate them?

    // DPI changes of the main window need neither a font reload nor a new style: fonts are loaded at their base size,
    //   and the style sizes and font scale of every window follow the DPI of its own monitor (SKIF_ImGui_OnChangedViewport)
    SKIF_ImGui_MainDPIScale_Last = SKIF_ImGui_MainDPIScale; // SKIF_vecCurrentMode is at this scale from here on

    if (invalidateFonts)
    {
      invalidateFonts = false;
      SKIF_ImGui_InvalidateFonts ( );
    }

    //temp_time = SKIF_Util_timeGetTime1();
    //PLOG_INFO << "Operation took " << (temp_time - SKIF_Util_timeGetTime1()) << " ms.";

#pragma region New UI Frame

#if 0
    if (RecreateSwapChains)
    {
      // If the device have been removed/reset/hung, we need to invalidate all resources
      if (FAILED (SKIF_pd3dDevice->GetDeviceRemovedReason ( )))
      {
        // Invalidate resources
        ImGui_ImplDX11_InvalidateDeviceObjects ( );
        ImGui_ImplDX11_InvalidateDevice        ( );
        CleanupDeviceD3D                       ( );

        // Signal to ImGui_ImplDX11_NewFrame() that the swapchains needs recreating
        RecreateSwapChains = true;

        // Recreate
        CreateDeviceD3D                        (SKIF_Notify_hWnd);
        ImGui_ImplDX11_Init                    (SKIF_pd3dDevice, SKIF_pd3dDeviceContext);

        // This is used to flag that rendering should not occur until
        // any loaded textures and such also have been unloaded
        invalidatedDevice = 1;
      }
    }
#endif

    extern bool
      SKIF_ImGui_ImplWin32_WantUpdateMonitors (void);
    bool _WantUpdateMonitors =
      SKIF_ImGui_ImplWin32_WantUpdateMonitors (    );

    if (startupTiming)
    {
      startupNewFrame = SKIF_Util_timeGetTime1 ( );
      startupLibrary  = 0;
    }

    // Start the Dear ImGui frame
    ImGui_ImplDX11_NewFrame  (); // (Re)create individual swapchain windows
    ImGui_ImplWin32_NewFrame (); // Handle input
    ImGui::NewFrame          ();

    if (startupTiming)
      startupUI = SKIF_Util_timeGetTime1 ( );
    {
      SKIF_FrameCount.store(ImGui::GetFrameCount());

      // Reset every frame (the keybinding dialog sets it again while it is shown); what it was in the previous frame
      //   is kept for the navigation below, which runs before the dialog
      const bool keybindDialogShown = g_activeKeybindPopup;
      g_activeKeybindPopup = false;

      if (SKIF_vecCurrentModeNext.x != 0.0f &&
          SKIF_vecCurrentModeNext   != SKIF_vecCurrentMode)
      {
        SKIF_vecCurrentModeNext.x = 0.0f;

        SKIF_vecCurrentMode = SKIF_vecCurrentModeNext;
      }

      // SKIF_vecCurrentModeNext 2/2
      if (SKIF_vecCurrentModeNext.x != 0.0f)
      {   SKIF_vecCurrentModeNext.x  = 0.0f;
        ImGui::SetNextWindowSizeConstraints (SKIF_vecCurrentMode, SKIF_vecCurrentMode);
      }

      else
        ImGui::SetNextWindowSizeConstraints (SKIF_vecServiceMode, ImVec2 (FLT_MAX, FLT_MAX));

      ImGui::SetNextWindowClass (&SKIF_AppWindow);

      // Restore the last remembered window position on launch
      static bool
          applyPositionOnLaunch = true;
      if (applyPositionOnLaunch)
      {   applyPositionOnLaunch = false;

        POINT cursor = { };

        // A plug-in: below and to the right of the mouse cursor (where its file was opened), within the work area of the
        //   display the cursor is on (to the left of it, or above it, where it does not fit). Not where SKIF was last
        if (_Signal.PlugInPackage && ::GetCursorPos (&cursor))
        {
          const HMONITOR hMonitor = ::MonitorFromPoint (cursor, MONITOR_DEFAULTTONEAREST);
          MONITORINFO    monitor  = { };
          monitor.cbSize          = sizeof (MONITORINFO);

          ::GetMonitorInfo (hMonitor, &monitor);

          // The size the window gets on that display (see SKIF_vecCurrentModeNext, once its DPI is known)
          const float  scale  = (_registry.bDPIScaling) ? ImGui_ImplWin32_GetDpiScaleForMonitor (hMonitor) : 1.0f;
          const ImVec2 size   = ImFloor (SKIF_vecServiceModeDefault * scale);
          const float  offset = 12.0f * scale; // Clear of the pointer
          const ImRect work   = ImRect (static_cast <float> (monitor.rcWork.left),  static_cast <float> (monitor.rcWork.top),
                                        static_cast <float> (monitor.rcWork.right), static_cast <float> (monitor.rcWork.bottom));

          ImVec2 pos = ImVec2 (cursor.x + offset, cursor.y + offset);

          if (pos.x + size.x > work.Max.x)
            pos.x = cursor.x - offset - size.x;
          if (pos.y + size.y > work.Max.y)
            pos.y = cursor.y - offset - size.y;

          pos.x = ImClamp (pos.x, work.Min.x, ImMax (work.Min.x, work.Max.x - size.x));
          pos.y = ImClamp (pos.y, work.Min.y, ImMax (work.Min.y, work.Max.y - size.y));

          ImGui::SetNextWindowPos (ImFloor (pos));
        }

        else if (_Signal.PlugInPackage)
          RepositionSKIF = true;

        else if (_registry.iUIPositionX != -1 &&
                 _registry.iUIPositionY != -1)
          ImGui::SetNextWindowPos (ImVec2 (static_cast<float> (_registry.iUIPositionX),
                                           static_cast<float> (_registry.iUIPositionY)));
        else
          RepositionSKIF = true;
      }

      // RepositionSKIF -- Step 2: Repositon the window
      // Repositions the window in the center of the monitor the cursor is currently on
      if (RepositionSKIF)
        ImGui::SetNextWindowPos (ImVec2 (rectCursorMonitor.GetCenter().x - (SKIF_vecCurrentMode.x / 2.0f),
                                         rectCursorMonitor.GetCenter().y - (SKIF_vecCurrentMode.y / 2.0f)));

      // Calculate new window boundaries and changes to fit within the workspace if it doesn't fit
      //   Delay running the code to on the third frame to allow other required parts to have already executed...
      //     Otherwise window gets positioned wrong on smaller monitors !
      if (RespectMonBoundaries && ImGui::GetFrameCount() > 2 && ! ImGui::IsAnyMouseDown ( ))
      {   RespectMonBoundaries = false;

        ImVec2 topLeft      = windowPos,
               bottomRight  = windowPos + SKIF_vecCurrentMode,
               newWindowPos = windowPos;

        if (      topLeft.x < monitor_extent.Min.x )
             newWindowPos.x = monitor_extent.Min.x;
        if (      topLeft.y < monitor_extent.Min.y )
             newWindowPos.y = monitor_extent.Min.y;

        if (  bottomRight.x > monitor_extent.Max.x )
             newWindowPos.x = monitor_extent.Max.x - SKIF_vecCurrentMode.x;
        if (  bottomRight.y > monitor_extent.Max.y )
             newWindowPos.y = monitor_extent.Max.y - SKIF_vecCurrentMode.y;

        if ( newWindowPos.x != windowPos.x ||
             newWindowPos.y != windowPos.y )
          ImGui::SetNextWindowPos (newWindowPos);
      }

      // If toggling mode when maximized, we need to reposition the window
      if (repositionToCenter && ! ImGui::IsAnyMouseDown ( ))
      {   repositionToCenter = false;
        ImGui::SetNextWindowPos  (monitor_extent.GetCenter(), ImGuiCond_Always, ImVec2 (0.5f, 0.5f));
      }

      // The window of a plug-in is named after it (on the taskbar), and keeps its size (as it has no other mode to go to)
      static const std::string
        plugInWindowName = std::string (_("Special K Plug-In")) + SKIF_WINDOW_HASH;

      ImGui::Begin ( (_Signal.PlugInPackage) ? plugInWindowName.c_str ( ) : SKIF_WINDOW_TITLE_SHORT_A SKIF_WINDOW_HASH,
                       nullptr,
                         ImGuiWindowFlags_NoDocking         | // The main window should never be dockable
                       //ImGuiWindowFlags_NoResize          |
                        (_Signal.PlugInPackage ? ImGuiWindowFlags_NoResize : ImGuiWindowFlags_None) |
                         ImGuiWindowFlags_NoCollapse        |
                         ImGuiWindowFlags_NoTitleBar        |
                         ImGuiWindowFlags_NoScrollbar       | // Hide the scrollbar for the main window
                         ImGuiWindowFlags_NoScrollWithMouse | // Prevent scrolling with the mouse as well
                         ImGuiWindowFlags_NoSavedSettings     // We handle size/position persistently on our own
                      // ImGuiWindowFlags_NoMove              // This was added in #8bf06af, but I am unsure why.
                      // The only comment is that it was DPI related? This prevents Ctrl+Tab from moving the window so must not be used
      );

      SK_RunOnce (ImGui::GetCurrentWindow()->HiddenFramesCannotSkipItems += 2);
      HiddenFramesContinueProcessing = (ImGui::GetCurrentWindowRead()->HiddenFramesCannotSkipItems > 0);
      HoverTipActive = false;

      // Hotkeys: Main (acted on next frame, see "Hotkeys" at the top of the loop)
      //   Only while the main window (or a child window of it) has the focus: not from SKIF's other windows, and not while
      //     a SKIF popup (e.g. Add Game) or a menu has it, much like with a modal popup. An active text field keeps Ctrl+A.
      //       Every Shortcut ( ) is called every frame, as that is what keeps its route registered
      if (! g_activeKeybindPopup)
      {
        s_hotkeysPressed.CtrlW = ImGui::Shortcut (SKIF_Hotkey_CloseMain);
        s_hotkeysPressed.CtrlR = ImGui::Shortcut (SKIF_Hotkey_Refresh);
        s_hotkeysPressed.F5    = ImGui::Shortcut (SKIF_Hotkey_RefreshAlt);
        s_hotkeysPressed.CtrlT = ImGui::Shortcut (SKIF_Hotkey_ToggleMiniMode);
        s_hotkeysPressed.F11   = ImGui::Shortcut (SKIF_Hotkey_ToggleMiniModeAlt);
        s_hotkeysPressed.CtrlA = ImGui::Shortcut (SKIF_Hotkey_AddGame);
        s_hotkeysPressed.Ctrl1 = ImGui::Shortcut (SKIF_Hotkey_TabLibrary);
        s_hotkeysPressed.Ctrl2 = ImGui::Shortcut (SKIF_Hotkey_TabHardware);
        s_hotkeysPressed.Ctrl3 = ImGui::Shortcut (SKIF_Hotkey_TabMonitor);
        s_hotkeysPressed.Ctrl4 = ImGui::Shortcut (SKIF_Hotkey_TabSettings);
        s_hotkeysPressed.Ctrl5 = ImGui::Shortcut (SKIF_Hotkey_TabAbout);
      }

      extern ImGuiPlatformMonitor*
        SKIF_ImGui_ImplWin32_GetPlatformMonitorProxy (ImGuiViewport* viewport, bool center);
      ImGuiPlatformMonitor* actMonitor =
        SKIF_ImGui_ImplWin32_GetPlatformMonitorProxy (ImGui::GetWindowViewport ( ), true);

      // Crop the window on resolutions with a height smaller than what SKIF requires
      if (actMonitor != nullptr)
      {
        static ImGuiPlatformMonitor* preMonitor = nullptr;

        // Only act once at launch or if we are, in fact, on a new display
        if (preMonitor != actMonitor || _WantUpdateMonitors)
        {
          // This is only necessary to run once on launch, to account for the startup display DPI
          SK_RunOnce (SKIF_ImGui_MainDPIScale = (_registry.bDPIScaling) ? ImGui::GetWindowViewport()->DpiScale : 1.0f);

          //ImVec2 tmpCurrentSize  = (_registry.bMiniMode) ? SKIF_vecServiceModeDefault  :
          //                         (_registry.bHorizonMode) ? SKIF_vecHorizonModeAdjusted :
          //                                                    SKIF_vecRegularModeAdjusted ;

          // 2024-05-07: Temporarily limited to only run once on launch and no more,
          //               due to causing issues when snap-moving the window between displays!
          if (preMonitor == nullptr)
          {
            // Divide the window size with its associated DPI scale to get the base size, then multiply with the new DPI scale
            SKIF_vecCurrentModeNext = (SKIF_vecCurrentMode / SKIF_ImGui_MainDPIScale_Last) * SKIF_ImGui_MainDPIScale;

            //if (tmpCurrentSize.y * SKIF_ImGui_GlobalDPIScale > (actMonitor->WorkSize.y))
            //  SKIF_vecAlteredSize.y = (tmpCurrentSize.y * SKIF_ImGui_GlobalDPIScale - (actMonitor->WorkSize.y)); // (actMonitor->WorkSize.y - 50.0f)

            float arWindow = SKIF_vecCurrentModeNext.x / SKIF_vecCurrentModeNext.y;

            if (actMonitor->WorkSize.x < SKIF_vecCurrentModeNext.x)
            {
              SKIF_vecCurrentModeNext.x = actMonitor->WorkSize.x;
              SKIF_vecCurrentModeNext.y = SKIF_vecCurrentModeNext.x / arWindow;
            }

            if (actMonitor->WorkSize.y < SKIF_vecCurrentModeNext.y)
            {
              SKIF_vecCurrentModeNext.y = actMonitor->WorkSize.y;
              SKIF_vecCurrentModeNext.x = SKIF_vecCurrentModeNext.y * arWindow;
            }

            // Ensure we keep within the monitor borders
            RespectMonBoundaries = true;
          }

          // Also recreate the swapchain (applies any HDR/SDR changes between displays)
          //   but not the first time to prevent unnecessary swapchain recreation on launch
          if (preMonitor != nullptr)
            RecreateSwapChains = true;

          preMonitor = actMonitor;
        }
      }

      // RepositionSKIF -- Step 3: The Final Step -- Prevent the global DPI scale from potentially being set to outdated values
      if (RepositionSKIF && ImGui::GetFrameCount() > 2)
        RepositionSKIF = false;

      if (hotkeyCtrlR || hotkeyF5)
      {
        if (SKIF_Tab_Selected == UITab_Library)
        {
          RepopulateGames   = true;

          // Also network drives that could not be reached (e.g. a Steam library on a NAS that was off)
          SKIF_Util_RetryNetworkPaths ( );
        }

        if (SKIF_Tab_Selected == UITab_Hardware)
          RefreshHardwareTab = true;

        if (SKIF_Tab_Selected == UITab_Settings)
          RefreshSettingsTab = true;
      }

      // Only allow navigational hotkeys when in Large Mode and as long as no popups are opened (the keybinding dialog
      //   is a SKIF popup, not an ImGui one, so it is checked separately)
      if (! _registry.bMiniMode && ! SKIF_ImGui_IsAnyPopupOpen ( ) && ! keybindDialogShown)
      {
        int gamepad_tab = 0;

        // Gamepad input also reaches SKIF's other windows (Local Manager, INI Editor, ...), so only switch tabs
        //   when L1/R1 is pressed while the main window has the focus.
        //   Not while ImGui's window switching is in use either (holding the Menu button: NavWindowingOverlay), which
        //     uses L1/R1 to select the window; its inputs are accepted at once, before the overlay is shown
        const bool navWindowing = (ImGui::GetCurrentContext ( )->NavWindowingTarget != nullptr ||
                                   ImGui::IsKeyDown (ImGuiKey_NavGamepadMenu));

        if (SKIF_ImGui_GetFocusedWindow ( ) == SKIF_ImGui_hWnd && ! navWindowing)
        {
          if (ImGui::IsKeyPressed (ImGuiKey_GamepadL1)) gamepad_tab--;
          if (ImGui::IsKeyPressed (ImGuiKey_GamepadR1)) gamepad_tab++;
        }

        if (hotkeyCtrl1)
        {
          if (SKIF_Tab_Selected != UITab_Library)
              SKIF_Tab_ChangeTo  = UITab_Library;
        }

        if (hotkeyCtrl2)
        {
          if (SKIF_Tab_Selected != UITab_Hardware)
              SKIF_Tab_ChangeTo  = UITab_Hardware;
        }

        if (hotkeyCtrl3)
        {
          if (SKIF_Tab_Selected != UITab_Monitor)
              SKIF_Tab_ChangeTo  = UITab_Monitor;
        }

        if (hotkeyCtrl4)
        {
          if (SKIF_Tab_Selected != UITab_Settings)
              SKIF_Tab_ChangeTo  = UITab_Settings;
        }

        if (hotkeyCtrl5)
        {
          if (SKIF_Tab_Selected != UITab_About)
              SKIF_Tab_ChangeTo  = UITab_About;
        }

        if (gamepad_tab != 0)
        {
          int tab_select =
            SKIF_Tab_Selected + gamepad_tab;

          if (tab_select < UITab_Library)
              tab_select = UITab_About;
          if (tab_select > UITab_About)
              tab_select = UITab_Library;

          if (tab_select != SKIF_Tab_Selected)
          {
            SKIF_Tab_ChangeTo = (UITab)tab_select;
          }
        }

        // Main-window hotkey: not from the Local Manager (select all there) or while a text field is active (select all)
        if (hotkeyCtrlA)
        {
          if (SKIF_Tab_Selected != UITab_Library)
              SKIF_Tab_ChangeTo  = UITab_Library;

          AddGamePopup = PopupState_Open;
        }
      }

      // Only from the main window: the INI editor, Local Manager and Properties use Escape to close themselves
      if (SKIF_Hotkey_MainWindowFocused ( ) && ImGui::IsKeyPressed (ImGuiKey_Escape))
      {
        // Properties (ModifyGamePopup) is a window of its own, and handles Escape itself while it has focus
        if (AddGamePopup        != PopupState_Closed ||
            PopupCategoryModify != PopupState_Closed ||
            RemoveGamePopup     != PopupState_Closed  )
        {
          AddGamePopup         = PopupState_Closed;
          PopupCategoryModify  = PopupState_Closed;
          RemoveGamePopup      = PopupState_Closed;

          ImGui::ClosePopupsOverWindow (ImGui::GetCurrentWindowRead ( ), false);
        }
      }

      // Right edge of the last tab (About) in window-local coordinates, used to keep Shelly the Ghost out of the tab bar
      //   Mini mode has no tabs, so Shelly may then use all space up until the window buttons
      float fTabBarRightEdge  = ImGui::GetStyle ( ).WindowPadding.x;
      float fTabBarBottomEdge = 0.0f; // Bottom of the tabs in window-local coordinates, used for the caption area

      // Begin Mini Mode
#pragma region UI: Mini Mode

      if (_registry.bMiniMode)
      {
        SKIF_Tab_Selected = UITab_MiniMode;

        auto miniMode_id =
          ImGui::GetID ("###Small_Mode_Frame");

        // A new line to pad the top a bit
        ImGui::NewLine ();

        SKIF_ImGui_BeginChildFrame ( miniMode_id,
          ImVec2 ( 400.0f * SKIF_ImGui_GlobalDPIScale,
                    12.0f * ImGui::GetTextLineHeightWithSpacing () ),
            ImGuiChildFlags_NavFlattened,
            ImGuiWindowFlags_NoScrollbar       |
            ImGuiWindowFlags_NoScrollWithMouse |
            ImGuiWindowFlags_NoBackground
        );

        // Installing a plug-in (SKIF was started to open a .skplugin): how far it got, instead of the service
        if (_Signal.PlugInPackage)
          SKIF_PlugIn_DrawStatus      ( );
        else
          _inject._GlobalInjectionCtl ( );

        ImGui::EndChild             ( );
      } // End Mini Mode

#pragma endregion

      // Begin Regular Mode
#pragma region UI: Large Mode

      else
      {
        // The titles are shortened to their icon, from the last tab (About) to the first, as the window gets narrower.
        //   The window widths at which that happens are those for English, adjusted by how much wider (or narrower) the
        //     translated titles are than the English ones: each tab keeps its title as long as it and the tabs before it fit.
        struct tab_title_s {
          const char* icon;
          const char* text; // English
          const char* id;
          float       minWidth; // Unscaled, in English
        };

        static constexpr tab_title_s tabTitleDefs [5] = {
          { ICON_FA_GAMEPAD,    NC_("tab", "Library"),  "###SKIF_TAB_BAR-1", 473.0f },
          { ICON_FA_DISPLAY,    NC_("tab", "Hardware"), "###SKIF_TAB_BAR-2", 528.0f },
          { ICON_FA_MICROCHIP,  NC_("tab", "Monitor"),  "###SKIF_TAB_BAR-3", 593.0f },
          { ICON_FA_LIST_CHECK, NC_("tab", "Settings"), "###SKIF_TAB_BAR-4", 648.0f },
          { ICON_FA_COMMENT,    NC_("tab", "About"),    "###SKIF_TAB_BAR-5", 688.0f }
        };

        static std::string tabTitles [5];

        float fTabTitlesExtra = 0.0f; // How much wider the translated titles so far are than the English ones

        for (int i = 0; i < 5; i++)
        {
          const tab_title_s& def  = tabTitleDefs [i];
          const std::string  icon = std::string (" ") + def.icon + " ";
          const std::string  full = icon + CT_("tab", def.text) + " ";

          fTabTitlesExtra += ImGui::CalcTextSize (full.c_str ( )).x - ImGui::CalcTextSize ((icon + def.text + " ").c_str ( )).x;

          const bool fits = (ImGui::GetWindowSize ().x >= def.minWidth * SKIF_ImGui_GlobalDPIScale + fTabTitlesExtra);

          tabTitles [i] = ((fits) ? full : icon) + def.id;
        }

        const char *tabTitleLibrary  = tabTitles [0].c_str ( ),
                   *tabTitleHardware = tabTitles [1].c_str ( ),
                   *tabTitleMonitor  = tabTitles [2].c_str ( ),
                   *tabTitleSettings = tabTitles [3].c_str ( ),
                   *tabTitleAbout    = tabTitles [4].c_str ( );

        ImGui::BeginTabBar ( "###SKIF_TAB_BAR",
                               ImGuiTabBarFlags_FittingPolicyShrink |
                               ImGuiTabBarFlags_FittingPolicyScroll );

        if (ImGui::BeginTabItem (tabTitleLibrary, nullptr, ImGuiTabItemFlags_NoTooltip | ((SKIF_Tab_ChangeTo == UITab_Library) ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None)))
        {
          SKIF_ImGui_BeginTabChildFrame ();

          if (! _registry.bFirstLaunch)
          {
            // Select the About tab on first launch
            _registry.bFirstLaunch = ! _registry.bFirstLaunch;
            SKIF_Tab_ChangeTo = UITab_About;

            // Store in the registry so this only occur once.
            _registry.regKVFirstLaunch.putData(_registry.bFirstLaunch);
          }

          extern float fTint;
          if (SKIF_Tab_Selected != UITab_Library)
          {
            // Reset the dimmed cover when going back to the tab
            if (_registry.iDimCovers == 2)
              fTint = 0.75f;

            PLOG_DEBUG << "Switched to tab: Library";
          }

          // Ensure we have set up the drop target on the Library tab. Not until SKIF has started, as the first
          //   RegisterDragDrop ( ) takes several ms (it sets up COM marshaling and an OLE window), which would
          //   otherwise delay the first present.
          if (SKIF_ImGui_hWnd != NULL && SKIF_StartupFinished)
          {
            static bool loggedRegister = false;

            const DWORD dwRegisterStart = (! loggedRegister) ? SKIF_Util_timeGetTime1 ( ) : 0;

            _drag_drop.Register (SKIF_ImGui_hWnd);

            if (! loggedRegister)
            {   loggedRegister = true;
              PLOG_VERBOSE << "[Startup] Registering the drop target took " << (SKIF_Util_timeGetTime1 ( ) - dwRegisterStart) << " ms.";
            }
          }

          SKIF_Tab_Selected = UITab_Library;
          if (SKIF_Tab_ChangeTo == UITab_Library)
              SKIF_Tab_ChangeTo  = UITab_None;

          extern void
            SKIF_UI_Tab_DrawLibrary (void);

          const DWORD libraryStart = (startupTiming) ? SKIF_Util_timeGetTime1 ( ) : 0;

            SKIF_UI_Tab_DrawLibrary (     );

          if (startupTiming)
            startupLibrary += SKIF_Util_timeGetTime1 ( ) - libraryStart;

          ImGui::EndChild         ( );
          ImGui::EndTabItem       ( );
        }

        // Disable the drop target when navigating away from the library tab
        else
          _drag_drop.Revoke (SKIF_ImGui_hWnd);


        // The max width of the content of the Monitor, Hardware, Settings and About tabs (centered in wider windows)
        const float fTabColumnMaxWidth = 1000.0f * SKIF_ImGui_GlobalDPIScale;

        if (ImGui::BeginTabItem (tabTitleHardware, nullptr, ImGuiTabItemFlags_NoTooltip | ((SKIF_Tab_ChangeTo == UITab_Hardware) ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None)))
        {
          SKIF_ImGui_BeginTabChildFrame ();

          if (SKIF_Tab_Selected != UITab_Hardware)
            PLOG_DEBUG << "Switched to tab: Hardware";

          SKIF_ImGui_BeginCenteredColumn ("###HardwareColumn", fTabColumnMaxWidth);
          SKIF_UI_Tab_DrawHardware( );
          SKIF_ImGui_EndCenteredColumn   (true);

          // Engages auto-scroll mode (left click drag on touch + middle click drag on non-touch)
          SKIF_ImGui_AutoScroll  (true, SKIF_ImGuiAxis_Y, "##AutoScrollHardwareColumn");

          ImGui::EndChild         ( );
          ImGui::EndTabItem       ( );
        }

        if (ImGui::BeginTabItem (tabTitleMonitor, nullptr, ImGuiTabItemFlags_NoTooltip | ((SKIF_Tab_ChangeTo == UITab_Monitor) ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None)))
        {
          SKIF_ImGui_BeginTabChildFrame ();

          if (SKIF_Tab_Selected != UITab_Monitor)
            PLOG_DEBUG << "Switched to tab: Monitor";

          // Centered, with a max width, and never moved by the frame's scrollbar
          SKIF_ImGui_BeginCenteredColumn ("###MonitorColumn", fTabColumnMaxWidth);
          SKIF_UI_Tab_DrawMonitor ( );
          SKIF_ImGui_EndCenteredColumn   ( );

          ImGui::EndChild         ( );
          ImGui::EndTabItem       ( );
        }

        if (ImGui::BeginTabItem (tabTitleSettings, nullptr, ImGuiTabItemFlags_NoTooltip | ((SKIF_Tab_ChangeTo == UITab_Settings) ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None)))
        {
          SKIF_ImGui_BeginTabChildFrame ();

          if (SKIF_Tab_Selected != UITab_Settings)
            PLOG_DEBUG << "Switched to tab: Settings";

          SKIF_ImGui_BeginCenteredColumn ("###SettingsColumn", fTabColumnMaxWidth);
          SKIF_UI_Tab_DrawSettings( );
          SKIF_ImGui_EndCenteredColumn   (true);

          // Engages auto-scroll mode (left click drag on touch + middle click drag on non-touch)
          SKIF_ImGui_AutoScroll  (true, SKIF_ImGuiAxis_Y, "##AutoScrollSettingsColumn");

          ImGui::EndChild         ( );
          ImGui::EndTabItem       ( );
        }

        bool bAboutTabOpen =
          ImGui::BeginTabItem (tabTitleAbout, nullptr, ImGuiTabItemFlags_NoTooltip | ((SKIF_Tab_ChangeTo == UITab_About) ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None));

        // The tab itself is the last item at this point (regardless of whether it is selected or not)
        fTabBarRightEdge  = ImGui::GetItemRectMax ( ).x - ImGui::GetWindowPos ( ).x;
        fTabBarBottomEdge = ImGui::GetItemRectMax ( ).y - ImGui::GetWindowPos ( ).y;

        if (bAboutTabOpen)
        {
          SKIF_ImGui_BeginTabChildFrame ();

          if (SKIF_Tab_Selected != UITab_About)
            PLOG_DEBUG << "Switched to tab: About";

          SKIF_Tab_Selected = UITab_About;
          if (SKIF_Tab_ChangeTo == UITab_About)
              SKIF_Tab_ChangeTo  = UITab_None;

          // About Tab
          SKIF_ImGui_BeginCenteredColumn ("###AboutColumn", fTabColumnMaxWidth);
          SKIF_UI_Tab_DrawAbout   ( );
          SKIF_ImGui_EndCenteredColumn   (true);

          // Engages auto-scroll mode (left click drag on touch + middle click drag on non-touch)
          SKIF_ImGui_AutoScroll  (true, SKIF_ImGuiAxis_Y, "##AutoScrollAboutColumn");

          ImGui::EndChild         ( );
          ImGui::EndTabItem       ( );
        }

        ImGui::EndTabBar          ( );
      } // End Regular Mode

#pragma endregion

#pragma region StatusBar

        // Status Bar at the bottom
      if (! _registry.bMiniMode && _registry.bUIStatusBar)
      {
        // This counteracts math performed on SKIF_vecRegularMode.y at the beginning of the frame
        ImGui::SetCursorPosY (ImGui::GetCursorPosY ( ) - 2.0f * SKIF_ImGui_GlobalDPIScale);
        ImGui::PushStyleVar (ImGuiStyleVar_FrameBorderSize, 0.0f);

        ImVec2 tmpPos = ImGui::GetCursorPos ( );

        // Prevents selecting the Add Game or Filter button with a keyboard or gamepad (fixes awkward and annoying nav selection)
        //if (SKIF_Tab_Selected == UITab_Library)
        //  ImGui::PushItemFlag   (ImGuiItemFlags_NoNav, true);

        // Begin Service Status
        // The state of the injection service, which also starts / stops it when clicked (as the Monitor tab's buttons):
        //   Stopped                          an outlined ring   ImGuiCol_TextDisabled (grey, to not draw the eye)
        //   Running, auto-stop (waiting)     a ring with a dot  ImGuiCol_SKIF_Success (as "Waiting for game...")
        //   Running, no auto-stop            a filled circle    ImGuiCol_SKIF_Yellow  (it stays on until it is stopped)
        // The shapes differ as well, so the states can be told apart without relying on the colors. While the service is
        //   starting or stopping, the state it goes to is shown dimmed, and clicks are ignored.
        if (_inject.bHasServlet)
        {
          const bool pending  = _inject.isPending ( );
          const bool running  = (_inject.runState == SKIF_InjectionContext::RunningState::Started ||
                                 _inject.runState == SKIF_InjectionContext::RunningState::Starting);
          const bool autoStop = (running && _inject.bAckInj);

          const float  fSize  = ImGui::GetFrameHeight ( );
          const ImVec2 vPos   = ImGui::GetCursorScreenPos ( );

          if (ImGui::InvisibleButton ("###ServiceStatus", ImVec2 (fSize, fSize)) && ! pending)
          {
            if (running)
              _inject._StartStopInject (true);
            else
              _inject._StartStopInject (false, _registry.bStopOnInjection);
          }

          if (ImGui::IsItemClicked (ImGuiMouseButton_Right))
            ServiceMenu = PopupState_Open;

          ImVec4 vColor = ImGui::GetStyleColorVec4 ((! running) ? ImGuiCol_TextDisabled :
                                                     (autoStop) ? ImGuiCol_SKIF_Success :
                                                                  ImGuiCol_SKIF_Yellow);

          if (pending)
            vColor.w *= 0.5f;
          else if (ImGui::IsItemHovered ( ))
            vColor    = vColor * ImVec4 (0.8f, 0.8f, 0.8f, 1.0f); // As the service toggle of the library's details

          ImDrawList*  draw_list  = ImGui::GetWindowDrawList ( );
          const ImVec2 vCenter    = ImVec2 (vPos.x + fSize * 0.5f, vPos.y + fSize * 0.5f);
          const float  fRadius    = ImGui::GetFontSize ( ) * 0.3f;
          const float  fThickness = 1.5f * SKIF_ImGui_GlobalDPIScale;
          const ImU32  uColor     = ImGui::GetColorU32 (vColor);

          if (running && ! autoStop)
            draw_list->AddCircleFilled (vCenter, fRadius, uColor);

          else
          {
            draw_list->AddCircle (vCenter, fRadius - fThickness * 0.5f, uColor, 0, fThickness);

            if (autoStop)
              draw_list->AddCircleFilled (vCenter, fRadius * 0.4f, uColor);
          }

          if (! pending)
            SKIF_ImGui_SetMouseCursorHand ( );

          const char* szState  = (_inject.runState == SKIF_InjectionContext::RunningState::Starting) ? _("Starting...")         :
                                 (_inject.runState == SKIF_InjectionContext::RunningState::Stopping) ? _("Stopping...")         :
                                 (autoStop)                                                          ? _("Waiting for game...") :
                                 (running)                                                           ? _("Running")             :
                                                                                                       _("Stopped");
          const char* szAction = (pending) ? nullptr                           :
                                 (running) ? _("Click to stop the service")    :
                                             _("Click to start the service");

          SKIF_ImGui_SetHoverTip ((szAction != nullptr) ? std::string (szState) + "\n" + szAction
                                                        : std::string (szState));

          ImGui::SameLine ( );
        }
        // End Service Status

        // Begin Add Game
        static bool btnHoveredAddGame      = false,
                    btnHoveredLocalManager = false;
        ImGui::PushStyleColor (ImGuiCol_Button,        ImGui::GetStyleColorVec4 (ImGuiCol_WindowBg));
        ImGui::PushStyleColor (ImGuiCol_ButtonHovered, ImGui::GetStyleColorVec4 (ImGuiCol_WindowBg)); //ImColor (64,  69,  82).Value);
        ImGui::PushStyleColor (ImGuiCol_ButtonActive,  ImGui::GetStyleColorVec4 (ImGuiCol_WindowBg)); //ImColor (56, 60, 74).Value);

        ImGui::PushStyleColor (ImGuiCol_Text, ImGui::GetStyleColorVec4 (btnHoveredAddGame ? ImGuiCol_SKIF_TextCaption : ImGuiCol_SKIF_TextBase));
        if (ImGui::Button     (LI_(ICON_FA_SQUARE_PLUS, "Add Game")))
        {
          AddGamePopup = PopupState_Open;
          if (SKIF_Tab_Selected != UITab_Library)
            SKIF_Tab_ChangeTo = UITab_Library;
        }
        ImGui::PopStyleColor  ( ); // ImGuiCol_Text

        btnHoveredAddGame = ImGui::IsItemHovered() || ImGui::IsItemActive();

        ImGui::SameLine ( );

        ImGui::PushStyleColor (ImGuiCol_Text, ImGui::GetStyleColorVec4 (btnHoveredLocalManager ? ImGuiCol_SKIF_TextCaption : ImGuiCol_SKIF_TextBase));
        if (ImGui::Button     (LI_(ICON_FA_CIRCLE_NODES, "Local Manager")))
          hotkeyCtrlShiftM = true;
        ImGui::PopStyleColor  ( ); // ImGuiCol_Text

        btnHoveredLocalManager = ImGui::IsItemHovered() || ImGui::IsItemActive();

        ImGui::PopStyleColor   (3); // ImGuiCol_ButtonActive, ImGuiCol_ButtonHovered, ImGuiCol_Button

        extern float
          fPosXLMEnd;
        fPosXLMEnd = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x
                   + ImGui::GetStyle ( ).ItemSpacing.x * 5.0f; // Spacing

        //if (SKIF_Tab_Selected == UITab_Library)
        //  ImGui::PopItemFlag     ( ); // ImGuiItemFlags_NoNav

        ImGui::SetCursorPos    (tmpPos);
        // End Add Game

        // Begin Pulsating Refresh Icon
        if (_updater.IsRunning ( ))
        {
          ImGui::SetCursorPosX (
            ImGui::GetCursorPosX () +
            ImGui::GetWindowSize ().x -
              ( ImGui::CalcTextSize ( ICON_FA_ROTATE ).x ) -
            ImGui::GetCursorPosX () -
            ImGui::GetStyle   ().ItemSpacing.x * 2
          );

          ImGui::SetCursorPosY ( ImGui::GetCursorPosY () + ImGui::GetStyle ( ).FramePadding.y);

          ImGui::TextColored ( ImGui::GetStyleColorVec4(ImGuiCol_SKIF_TextCaption) *
                                ImVec4 (0.75f, 0.75f, 0.75f, 0.50f + 0.5f * (float)sin (SKIF_Util_timeGetTime() * 1 * 3.14 * 2)
                                ), ICON_FA_ROTATE );
        }

        ImGui::SetCursorPos(tmpPos);
        // End Refresh Icon

        // Begin Status Bar Text
        auto _StatusPartSize = [&](std::string& part) -> float
        {
          return
            part.empty () ?
                      0.0f : ImGui::CalcTextSize (
                                            part.c_str ()
                                                ).x;
        };

        float fStatusWidth = _StatusPartSize (SKIF_StatusBarText),
              fHelpWidth   = _StatusPartSize (SKIF_StatusBarHelp);

        ImGui::SetCursorPosX (
          ImGui::GetCursorPosX () +
          ImGui::GetWindowSize ().x -
            ( fStatusWidth +
              fHelpWidth ) -
          ImGui::GetCursorPosX () -
          ImGui::GetStyle   ().ItemSpacing.x * 2
        );

        ImGui::SetCursorPosY ( ImGui::GetCursorPosY () + ImGui::GetStyle ( ).FramePadding.y);

        ImGui::TextColored ( ImGui::GetStyleColorVec4(ImGuiCol_SKIF_TextCaption) * ImVec4 (0.75f, 0.75f, 0.75f, 1.00f),
                                "%s", SKIF_StatusBarText.c_str ()
        );

        if (! SKIF_StatusBarHelp.empty ())
        {
          ImGui::SameLine ();
          ImGui::SetCursorPosX (
            ImGui::GetCursorPosX () -
            ImGui::GetStyle      ().ItemSpacing.x
          );
          ImGui::TextDisabled ("%s", SKIF_StatusBarHelp.c_str ());
        }

        // Clear the status every frame, it's mostly used for mouse hover tooltips.
        SKIF_StatusBarText.clear ();
        SKIF_StatusBarHelp.clear ();

        // End Status Bar Text

        ImGui::PopStyleVar ();
      }

#pragma endregion

#pragma region WindowButtons

      // 202px - regular mode
      // 116px - service mode

      ImVec2 window_btn_size = ImVec2 (
        202.0f,
         24.0f
      );

      bool showBtnHorizon  = true;
      bool showBtnMaximize = true;

      // If in service mode
      if (_registry.bMiniMode)
      {
        showBtnHorizon  = false;
        showBtnMaximize = false;
        window_btn_size.x -= 86.0f; // -48px and -38px due to two less buttons
      }

      // Regular mode: One less button
      else if (monitor_extent.GetWidth () < SKIF_vecRegularMode.x || // Hide the Horizon button if the display is only large enough to fit it
               monitor_extent.GetHeight() < SKIF_vecRegularMode.y)
      {
        showBtnHorizon = false;
        window_btn_size.x -= 48.0f;
      }

      window_btn_size *= SKIF_ImGui_GlobalDPIScale;

      ImVec2 prevCursorPos =
        ImGui::GetCursorPos ();

      ImVec2 window_btn_pos = ImFloor (
        ImVec2 ( (SKIF_ImGui_GetWindowContentRegionMax ( ).x - window_btn_size.x ),
                ((ImGui::GetStyle().WindowPadding.y) - ImGui::GetStyle().FrameBorderSize * 2 - ImGui::GetStyle().WindowBorderSize * 2))
      );

      ImGui::SetCursorPos (window_btn_pos);

      if (ImGui::BeginChild ("###WINDOW_BUTTONS", window_btn_size, ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground))
      {
        ImGui::PushStyleVar (
          ImGuiStyleVar_FrameRounding, 25.0f * SKIF_ImGui_GlobalDPIScale
        );

        if (showBtnHorizon)
        {
          if (ImGui::Button ((_registry.bHorizonMode ? ICON_FA_CHEVRON_DOWN : ICON_FA_CHEVRON_UP), ImVec2 ( 40.0f * SKIF_ImGui_GlobalDPIScale, 0.0f ))) //
          {
            newHorizonMode = ! _registry.bHorizonMode;

            // Changes the app window to the proper size
            SKIF_vecCurrentModeNext = (newHorizonMode) ? SKIF_vecHorizonMode : SKIF_vecRegularMode;
          }

          SKIF_ImGui_SetHoverTip (_("Toggle horizontal mode"));

          ImGui::SameLine ();
        }

        // A plug-in: switches between how far it got and the details of each step (its window has no other mode)
        if (_Signal.PlugInPackage)
        {
          const bool details = SKIF_PlugIn_IsShowingDetails ( );

          if (details)
            ImGui::PushStyleColor (ImGuiCol_Button, ImGui::GetStyleColorVec4 (ImGuiCol_ButtonActive));

          if (ImGui::Button (ICON_FA_FILE_LINES "###PlugInDetails", ImVec2 ( 40.0f * SKIF_ImGui_GlobalDPIScale, 0.0f )))
            SKIF_PlugIn_ShowDetails (! details);

          if (details)
            ImGui::PopStyleColor ( );

          SKIF_ImGui_SetHoverTip ((details) ? _("Hide the details") : _("Show the details"));
        }

        else
        {
          if (ImGui::Button ((_registry.bMiniMode) ? ICON_FA_EXPAND : ICON_FA_COMPRESS, ImVec2 ( 40.0f * SKIF_ImGui_GlobalDPIScale, 0.0f ))) // ICON_FA_MAXIMIZE : ICON_FA_MINIMIZE
            hotkeyCtrlT = true;

          SKIF_ImGui_SetHoverTip (_("Toggle mini mode"));
        }

        ImGui::SameLine ();

        if (ImGui::Button (ICON_FA_WINDOW_MINIMIZE, ImVec2 ( 30.0f * SKIF_ImGui_GlobalDPIScale, 0.0f )))
          minimizeWindow = true;

        ImGui::SameLine ();

        if (showBtnMaximize)
        {
          if (ImGui::Button ((IsZoomed (SKIF_ImGui_hWnd)) ? ICON_FA_WINDOW_RESTORE : ICON_FA_WINDOW_MAXIMIZE, ImVec2 ( 30.0f * SKIF_ImGui_GlobalDPIScale, 0.0f )))
            toggleMaximize = true;

          ImGui::SameLine ();
        }

        ImGui::PushStyleColor   (ImGuiCol_ButtonHovered, ImGui::GetStyleColorVec4 (ImGuiCol_SKIF_Failure));
        ImGui::PushStyleColor   (ImGuiCol_ButtonActive,  ImGui::GetStyleColorVec4 (ImGuiCol_SKIF_Failure) * ImVec4(1.2f, 1.2f, 1.2f, 1.0f));

        static bool closeButtonHoverActive = false;

        if (_registry._StyleLightMode && closeButtonHoverActive)
          ImGui::PushStyleColor (ImGuiCol_Text, ImGui::GetStyleColorVec4 (ImGuiCol_WindowBg)); //ImVec4 (0.9F, 0.9F, 0.9F, 1.0f));

        if (ImGui::Button (ICON_FA_XMARK, ImVec2 ( 30.0f * SKIF_ImGui_GlobalDPIScale, 0.0f ) )) // HotkeyEsc is situational
          hotkeyCtrlQ = true;

        if (_registry._StyleLightMode)
        {
          if (closeButtonHoverActive)
            ImGui::PopStyleColor ( );

          closeButtonHoverActive = (ImGui::IsItemHovered () || ImGui::IsItemActivated ());
        }

        ImGui::PopStyleColor (2);

        ImGui::PopStyleVar ();

        // Tooltip for close button (the window of a plug-in always closes)
        if (! _Signal.PlugInPackage)
        {
          if (_registry.bCloseToTray)
            SKIF_ImGui_SetHoverTip (_("This app will close to the notification area."));
          else if (_inject.bCurrentState && _registry.bAllowBackgroundService)
            SKIF_ImGui_SetHoverTip (_("Service continues running after this app is closed."));
        }
      }

      ImGui::EndChild ( );

      // A plug-in: the title of its window, in line with the window buttons (where SKIF has its tabs)
      float fPlugInTitleRightEdge = 0.0f; // In window-local coordinates, used to keep Shelly the Ghost off the title

      if (_Signal.PlugInPackage)
      {
        ImGui::SetCursorPos (ImVec2 (ImGui::GetStyle ( ).WindowPadding.x + ImGui::GetStyle ( ).FramePadding.x, window_btn_pos.y));

        ImGui::AlignTextToFramePadding ( );
        ImGui::TextColored             (ImGui::GetStyleColorVec4 (ImGuiCol_SKIF_Info), ICON_FA_PUZZLE_PIECE);
        ImGui::SameLine                ( );
        ImGui::PushStyleColor          (ImGuiCol_Text, ImGui::GetStyleColorVec4 (ImGuiCol_SKIF_TextCaption));
        ImGui::TextUnformatted         (_("Special K Plug-In"));
        ImGui::PopStyleColor           ( );

        fPlugInTitleRightEdge = ImGui::GetItemRectMax ( ).x - ImGui::GetWindowPos ( ).x;
      }

      ImGui::SetCursorPos (prevCursorPos);

      ImGui::Dummy (ImVec2 (0, 0)); // Dummy required here to solve ImGui::ErrorCheckUsingSetCursorPosToExtendParentBoundaries()

#pragma endregion

#pragma region CaptionArea

      // The empty space between the last tab (About) and the first window button (the area Shelly moves around within)
      //   acts as a title bar. Not while a popup is opened.
      //     - Double-click: maximizes the window, or restores it if it is already maximized (mini mode: switches to the regular mode)
      //     - Right-click:  opens a menu with the window actions
      SKIF_ImGui_CaptionArea = ImRect ( );

      if (! SKIF_ImGui_IsAnyPopupOpen ( ))
      {
        const ImVec2 vMainWindowPos = ImGui::GetWindowPos ( );
        const ImRect captionArea (
          vMainWindowPos + ImVec2 (fTabBarRightEdge, 0.0f),
          vMainWindowPos + ImVec2 (window_btn_pos.x, ImMax (fTabBarBottomEdge, window_btn_pos.y + window_btn_size.y))
        );

        if (captionArea.GetWidth ( ) > 0.0f && captionArea.GetHeight ( ) > 0.0f)
          SKIF_ImGui_CaptionArea = captionArea;
      }

      // When the OS handles drag-moving the window (SKIF_ImGui_CanMouseDragMove), the area is HTCAPTION and the double-click arrives
      //   as WM_NCLBUTTONDBLCLK, which sets SKIF_ImGui_CaptionDoubleClicked (see ImGui_ImplWin32_WndProcHandler_PlatformWindow).
      //     Otherwise (e.g. touch input) ImGui sees the clicks itself. Right-clicks always reach ImGui (WM_NCRBUTTONDOWN/UP).
      bool captionDoubleClicked = SKIF_ImGui_CaptionDoubleClicked;
      SKIF_ImGui_CaptionDoubleClicked = false;

      if (SKIF_ImGui_CaptionArea.GetWidth ( ) > 0.0f &&
          ImGui::IsMouseHoveringRect  (SKIF_ImGui_CaptionArea.Min, SKIF_ImGui_CaptionArea.Max, false) &&
          ImGui::IsWindowHovered      ( ) &&
        ! ImGui::IsAnyItemHovered     ( ))
      {
        if (ImGui::IsMouseDoubleClicked (ImGuiMouseButton_Left))
          captionDoubleClicked = true;

        if (ImGui::IsMouseReleased (ImGuiMouseButton_Right))
          ImGui::OpenPopup ("###CaptionMenu");
      }

      // (The window of a plug-in has no other mode to switch to, and cannot be maximized)
      if (captionDoubleClicked && SKIF_ImGui_CaptionArea.GetWidth ( ) > 0.0f && ! _Signal.PlugInPackage)
      {
        if (_registry.bMiniMode)
          hotkeyCtrlT    = true;
        else
          toggleMaximize = true;
      }

      if (ImGui::BeginPopup ("###CaptionMenu", ImGuiWindowFlags_NoMove))
      {
        ImGui::PushStyleColor (ImGuiCol_NavCursor, ImVec4(0,0,0,0));

        if (showBtnMaximize)
        {
          if (IsZoomed (SKIF_ImGui_hWnd))
          {
            if (ImGui::Selectable (LI_(ICON_FA_WINDOW_RESTORE,  "Restore###CaptionMenuMaximize")))
              toggleMaximize = true;
          }

          else if (ImGui::Selectable (LI_(ICON_FA_WINDOW_MAXIMIZE, "Maximize###CaptionMenuMaximize")))
            toggleMaximize = true;
        }

        if (ImGui::Selectable (LI_(ICON_FA_WINDOW_MINIMIZE, "Minimize###CaptionMenuMinimize")))
          minimizeWindow = true;

        ImGui::Separator ( );

        if (showBtnHorizon && ImGui::Selectable (LI_((_registry.bHorizonMode ? ICON_FA_CHEVRON_DOWN : ICON_FA_CHEVRON_UP), "Toggle horizontal mode###CaptionMenuHorizon")))
        {
          newHorizonMode = ! _registry.bHorizonMode;

          // Changes the app window to the proper size
          SKIF_vecCurrentModeNext = (newHorizonMode) ? SKIF_vecHorizonMode : SKIF_vecRegularMode;
        }

        // (The window of a plug-in has no other mode to switch to)
        if (! _Signal.PlugInPackage && ImGui::Selectable (LI_(((_registry.bMiniMode) ? ICON_FA_EXPAND : ICON_FA_COMPRESS), "Toggle mini mode###CaptionMenuMiniMode")))
          hotkeyCtrlT = true;

        ImGui::Separator ( );

        if (ImGui::Selectable (LI_(ICON_FA_XMARK, "Close###CaptionMenuClose")))
          hotkeyCtrlQ = true;

        ImGui::PopStyleColor ( );
        ImGui::EndPopup ( );
      }

#pragma endregion

#pragma region Shelly the Ghost

      if (_registry.iGhostVisibility == 1 ||
         (_registry.iGhostVisibility == 2 && _inject.bCurrentState))
      {
        const ImVec2 vGhostSize = ImGui::CalcTextSize (ICON_FA_GHOST);
        const float  fSpacing   = ImGui::GetStyle ( ).ItemSpacing.x * 2.0f;

        // Shelly may only move in the space between the right side of the last tab (About)
        //   and the left side of the first window button (Horizon or Mini mode toggle)
        //   (the window of a plug-in: from the right side of its title)
        float fShellyMinX = ImMax (fTabBarRightEdge, fPlugInTitleRightEdge) + fSpacing;
        float fShellyMaxX = window_btn_pos.x - fSpacing;

        ImVec2 shelly_movable_area = ImVec2 (
            ImFloor (fShellyMaxX - fShellyMinX),
            vGhostSize.y + 4.0f * SKIF_ImGui_GlobalDPIScale
        );

        // Only draw Shelly if there is enough room for her to actually move around
        //   (this also prevents a width <= 0, which BeginChild () treats as "fill remaining space")
        if (shelly_movable_area.x >= vGhostSize.x * 3.0f)
        {
          ImVec2 preShellyPos =
            ImGui::GetCursorPos ();

          ImGui::SetCursorPos (ImVec2 (
                ImFloor (fShellyMinX),
                10.0f * SKIF_ImGui_GlobalDPIScale
          ));

          ImGui::PushStyleVar (ImGuiStyleVar_WindowPadding, ImVec2());
          ImGui::PushStyleVar (ImGuiStyleVar_FramePadding,  ImVec2());
          bool shelly_show = ImGui::BeginChild ("###GHOST_SHELLY", shelly_movable_area, ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoMouseInputs);
          ImGui::PopStyleVar  (2);

          if (shelly_show)
            SKIF_UI_DrawShellyTheGhost ( );

          ImGui::EndChild ( );

          ImGui::SetCursorPos (preShellyPos);

          ImGui::Dummy (ImVec2 (0, 0)); // Dummy required here to solve ImGui::ErrorCheckUsingSetCursorPosToExtendParentBoundaries()
        }
      }

#pragma endregion

#pragma region CaptionActions

      if (hotkeyCtrlT || hotkeyF11)
      {
        newServiceMode = ! _registry.bMiniMode;

        // Changes the app window to the proper size
        SKIF_vecCurrentModeNext = (newServiceMode) ? SKIF_vecServiceMode :
                          (_registry.bHorizonMode) ? SKIF_vecHorizonMode :
                                                     SKIF_vecRegularMode ;
      }

      if (minimizeWindow)
        ShowWindow (SKIF_ImGui_hWnd, SW_MINIMIZE);

      // Same as a double-click on the title bar of a regular window (WM_NCLBUTTONDBLCLK on HTCAPTION)
      if (toggleMaximize)
        PostMessage (SKIF_ImGui_hWnd, WM_SYSCOMMAND, (IsZoomed (SKIF_ImGui_hWnd)) ? SC_RESTORE : SC_MAXIMIZE, 0);

      if (hotkeyCtrlQ || hotkeyCtrlW || bKeepWindowAlive == false)
      {
        // Not the window of a plug-in: it has no notification icon to come back from, so it closes (declining)
        if (_registry.bCloseToTray && bKeepWindowAlive && ! SKIF_isTrayed && ! _Signal.PlugInPackage)
        {
          bKeepWindowAlive = true;
          ShowWindow       (SKIF_ImGui_hWnd, SW_MINIMIZE);
          ShowWindow       (SKIF_ImGui_hWnd, SW_HIDE);
          UpdateWindow     (SKIF_ImGui_hWnd);
          SKIF_isTrayed    = true;
        }

        else
        {
          if (_inject.bCurrentState && ! _registry.bAllowBackgroundService )
            _inject._StartStopInject (true);

          bKeepProcessAlive = false;
        }
      }

#pragma endregion

#pragma region ServiceMenu

      SKIF_ImGui_ServiceMenu ( );

#pragma endregion

      // Open INI Editor
      if (hotkeyCtrlShiftN)
      {
        extern void
          SKIF_UI_IniEditor_NewWindow (void);
          SKIF_UI_IniEditor_NewWindow (    );
      }

      // Open Local Manager
      if (hotkeyCtrlShiftM)
      {
        static SKIF_LocalManager& _local  = SKIF_LocalManager::GetInstance ( );
        _local.Show ( );
      }

      // Uses a Directory Watch signal, so this is cheap; do it once every frame.
      svcTransitionFromPendingState = _inject._TestServletRunlevel (false);

      // Another Directory Watch signal to check if DLL files should be refreshed.
      static SKIF_DirectoryWatch root_folder;
      static DWORD               root_folder_signaled = 0;
      const  DWORD               root_folder_auto_refresh = 1000;
      if (SKIF_Notify_hWnd != NULL && SKIF_ImGui_hWnd != NULL && root_folder.isSignaled (_path_cache.specialk_install, UITab_ALL, FALSE, FILE_NOTIFY_CHANGE_FILE_NAME))
      {
        root_folder_signaled = SKIF_Util_timeGetTime ( );

        // Create a timer to trigger a refresh after the time has expired
        SetTimer (SKIF_Notify_hWnd, IDT_REFRESH_DIR_ROOT, root_folder_auto_refresh + 50, NULL);
      }

      // if we were signaled more than 5 seconds ago, do the usual refesh
      //   ... or if we are refreshing the view!
      if ((root_folder_signaled > 0 && root_folder_signaled + root_folder_auto_refresh < SKIF_Util_timeGetTime ( )) || hotkeyCtrlR || hotkeyF5)
      {   root_folder_signaled = 0;

        // Destroy the timer
        KillTimer (SKIF_Notify_hWnd, IDT_REFRESH_DIR_ROOT);

        _inject._DanceOfTheDLLFiles     ();
        _inject._RefreshSKDLLVersions   ();

        // Trigger a refresh of the DLL file for the Monitor child thread as well
        SKIF_Monitor_bReloadDLL.store (true);

        // Special K Image Viewer was added or removed: its entry in the library follows
        if (SKIF_SKIV_HasChanged ( ))
          RepopulateGames = true;
      }

      // Process any existing message popups
      extern void
        SKIF_ImGui_InfoMessage_Process (void);
      SKIF_ImGui_InfoMessage_Process ( );

      // April Fools' gag: fake "nominal flow" activation theater (purely cosmetic)
      if (! _registry.bMiniMode && SKIF_ImGui_AprilFools_Process (    ))
        HiddenFramesContinueProcessing = true;

      // Only open the update prompt after the library has appeared
      if (PopulatedGames && UpdatePromptPopup == PopupState_Open && ! _registry.bMiniMode && ! HiddenFramesContinueProcessing && ! ImGui::IsMouseDragging (ImGuiMouseButton_Left))
        _updater.Show (SKIF_Updater::WindowType::Updater);

      // Ensure the taskbar overlay icon always shows the correct state
      if (_inject.bTaskbarOverlayIcon != _inject.bCurrentState)
        _inject._SetTaskbarOverlay      (_inject.bCurrentState);

      monitor_extent =
        ImGui::GetPopupAllowedExtentRect ( // ImGui::GetWindowAllowedExtentRect
          ImGui::GetCurrentWindowRead   ()
        );
      windowPos      = ImGui::GetWindowPos ( );
      windowRect.Min = ImGui::GetWindowPos ( );
      windowRect.Max = ImGui::GetWindowPos ( ) + ImGui::GetWindowSize ( );

      // This allows us to ensure the window gets set within the workspace on the second frame after launch
      SK_RunOnce (
        RespectMonBoundaries = true
      );

      // Main rendering function
      ImGui::RenderNotifications ( );

      SKIF_vecCurrentMode     = ImGui::GetWindowSize ( );
      SKIF_vecCurrentPosition = ImGui::GetWindowPos  ( );

      // Remember the size and position of the window while it is neither maximized nor minimized, as that is
      //   what is stored to the registry on exit (also when exiting while maximized, so restoring it works after a relaunch)
      //     Not during the first few frames, as the remembered size and position have not been applied yet
      if (SKIF_ImGui_hWnd != NULL && ImGui::GetFrameCount ( ) > 2 &&
          ! IsZoomed (SKIF_ImGui_hWnd) && ! IsIconic (SKIF_ImGui_hWnd))
      {
        if (! _registry.bMiniMode)
          SKIF_vecRestoredModeDPIUnaware = ImFloor (SKIF_vecCurrentMode / SKIF_ImGui_MainDPIScale);

        SKIF_vecRestoredPosition = SKIF_vecCurrentPosition;
      }

      // End the main ImGui window
      ImGui::End ( );

      // Process any INI editor windows
      extern void
        SKIF_UI_IniEditor_Process (void);
        SKIF_UI_IniEditor_Process (    );

      // Process any Updater windows
      _updater.ProcessWindows ( );

      // Local Manager
      static SKIF_LocalManager&
        _local  = SKIF_LocalManager::GetInstance ( );
        _local.Process ( );

      // Properties of a game (library_properties.cpp)
      extern void
        SKIF_Properties_Draw (void);
        SKIF_Properties_Draw (    );

      // Hotkeys: App (acted on next frame, see "Hotkeys" at the top of the loop)
      //   From any SKIF window, unless the focused window handles the same hotkey itself with Shortcut ( ), which takes
      //     priority over a global route (e.g. Ctrl+Q in an INI editor or Properties, to ask about unsaved changes first,
      //       and Ctrl+Shift+N in an INI editor). Not while a keybinding is being recorded (Settings)
      if (! g_activeKeybindPopup)
      {
        constexpr ImGuiInputFlags fApp = ImGuiInputFlags_RouteGlobal;

        s_hotkeysPressed.CtrlQ      = ImGui::Shortcut (SKIF_Hotkey_Quit,             fApp);
        s_hotkeysPressed.F6         = ImGui::Shortcut (SKIF_Hotkey_ToggleDPIScaling, fApp);
        s_hotkeysPressed.F7         = ImGui::Shortcut (SKIF_Hotkey_CycleTheme,       fApp);
        s_hotkeysPressed.F8         = ImGui::Shortcut (SKIF_Hotkey_ToggleBorders,    fApp);
        s_hotkeysPressed.F9         = ImGui::Shortcut (SKIF_Hotkey_CycleColorDepth,  fApp);
        s_hotkeysPressed.CtrlShiftN = ImGui::Shortcut (SKIF_Hotkey_OpenIniEditor,    fApp);
        s_hotkeysPressed.CtrlShiftM = ImGui::Shortcut (SKIF_Hotkey_OpenLocalManager, fApp);
        s_hotkeysPressed.CtrlShiftD = ImGui::Shortcut (SKIF_Hotkey_ToggleDebug,      fApp);
      }

      // Needs to be processed after all ImGui windows have run
      if (! HoverTipActive)
        HoverTipDuration = 0;

      // A keybinding dialog of the Settings tab that was not shown this frame is cancelled, so its hotkey is not left
      //   unregistered (also after all ImGui windows have run)
      SKIF_UI_Settings_CancelHiddenKeybindDialogs ( );

    } // ImGui::NewFrame

#pragma endregion

    // Do stuff when focus is changed
    static int
        AppHasFocus  = -1;
    if (_registry.bControllers &&
        AppHasFocus != (int)SKIF_ImGui_IsFocused())
    {   AppHasFocus  = (int)SKIF_ImGui_IsFocused();

      // If focus was received
      if (AppHasFocus)
      {
        PLOG_VERBOSE << "Waking...";
        _gamepad.WakeThread  ( );
      }

      // If focus was lost
      else
      {
        PLOG_VERBOSE << "Sleeping...";
        _gamepad.SleepThread ( );
      }
    }

    // If there is any popups opened when SKIF is unfocused and not hovered, close them.
    // 2024-01-28: This can probably mistakenly bug out, seeing how the focus state isn't tracked reliable at times
    // 2026-10-11: This shouldn't misfire any longer after the move to WM_KILLFOCUS/WM_SETFOCUS and making SKIF_ImGui_IsFocused() atomic.
    if (! SKIF_ImGui_IsFocused ( ) && ! ImGui::IsAnyItemHovered ( ) && SKIF_ImGui_IsAnyPopupOpen (false)) // Only ImGui popups can be closed here
    {
      // But don't close the category prompt (the other prompts are SKIF popups or windows, which this does not close)
      if (PopupCategoryModify != PopupState_Open   &&
          PopupCategoryModify != PopupState_Opened)
      {
        PLOG_DEBUG << "Closing unwanted opened popups because SKIF lost focus...";
        ImGui::ClosePopupsOverWindow (ImGui::GetCurrentWindowRead ( ), false); // CurrentWindow == Debug##Default at this point
      }
    }

    if (hotkeyCtrlShiftD)
      showImGuiDebugDemo = ! showImGuiDebugDemo;

    if (showImGuiDebugDemo)
    {
      ImGui::SetNextWindowSizeConstraints (ImVec2 (900.0f, 400.0f) * SKIF_ImGui_GetDPIScaleForWindow ("Dear ImGui Debug Log"), ImVec2 (FLT_MAX, FLT_MAX));
      ImGui::ShowDebugLogWindow ( );

      ImGui::SetNextWindowSizeConstraints (ImVec2 (800.0f, 600.0f) * SKIF_ImGui_GetDPIScaleForWindow ("Dear ImGui Demo"),      ImVec2 (FLT_MAX, FLT_MAX));
      ImGui::ShowDemoWindow     ( );
    }

    if (startupTiming)
      startupRender = SKIF_Util_timeGetTime1 ( );

    // Actual rendering is conditional, this just processes input and ends the ImGui frame.
    ImGui::Render (); // also calls ImGui::EndFrame ();

    // What the grid view's animated covers take in video memory, logged once that changes (on any tab)
    SKIF_LibraryArtwork::Get ( ).LogVideoMemory (SKIF_Util_timeGetTime ( ));

    // The last window of the frame may have been on another monitor, so return to the main window's DPI scale
    //   for everything that runs between frames
    SKIF_ImGui_RestoreMainDPIScale ( );

    if (startupTiming)
      startupRendered = SKIF_Util_timeGetTime1 ( );

    // The jump list takes ~30 ms of COM / shell work, so it's created on a thread of its own once the window has
    //   been presented (it used to be created on this thread before the first present)
    if (SKIF_ImGui_hWnd != NULL && SKIF_FirstPresentDone)
    {
      SK_RunOnce (
        SKIF_Shell_CreateJumpListAsync ( )
      );
    }

    // Disable navigation highlight on first frames
    SK_RunOnce(
      ImGuiContext& g = *ImGui::GetCurrentContext();
      g.NavCursorVisible = false;
    );


    // Conditional rendering, but only if a viewport is actually visible
    extern bool SKIF_ImGui_ImplWin32_IsAnyViewportVisible (void);
    bool bRefresh = (SKIF_ImGui_ImplWin32_IsAnyViewportVisible ( )) ? true : false;

    if (invalidatedDevice > 0 && SKIF_Tab_Selected == UITab_Library)
      bRefresh = false;

    // If the library tab is selected and an animated cover is playing, force a refresh every frame
    if (bRefresh && SKIF_Tab_Selected == UITab_Library && SKIF_LibraryArtwork::Get ( ).IsAnimatedCoverPlaying ( ))
      bRefresh = true;

    // Conditional refreshing of the ImGui viewports, to avoid unnecessary rendering when nothing has changed
    else if (bRefresh)
    {
      bRefresh = false;
      // Two persistent buffers that are swapped every frame, so the comparison
      //   no longer allocates (and zero-fills) a fresh buffer on every frame
      static std::vector<uint8_t>
                    snapVtxBufferData;
      static std::vector<uint8_t>
                     newVtxBufferData;
      static size_t snapVtxBufferSize = 0;
             size_t  newVtxBufferSize = 0;

      // Pass 1: Calculate total size
      for (ImGuiViewport* viewport : ImGui::GetPlatformIO().Viewports)
      {
        if (! viewport || ! viewport->DrawData)
          continue;

        for (int i = 0; i < viewport->DrawData->CmdLists.Size; ++i)
          newVtxBufferSize += viewport->DrawData->CmdLists[i]->VtxBuffer.Size * sizeof (ImDrawVert);
      }

      // Immediate refresh conditions
      if (newVtxBufferSize != snapVtxBufferSize)
        bRefresh = true;

      newVtxBufferData.resize (newVtxBufferSize); // Keeps its capacity across frames

      // Always pack (even when the size changed), so the stored snapshot is the real vertex data;
      //   previously a zero-filled snapshot was stored on a size change, forcing an extra refresh next frame
      if (newVtxBufferSize > 0)
      {
        size_t offset = 0;

        // Pass 2: Pack vertex buffers
        for (ImGuiViewport* viewport : ImGui::GetPlatformIO().Viewports)
        {
          if (! viewport || ! viewport->DrawData)
            continue;

          for (int i = 0; i < viewport->DrawData->CmdLists.Size; ++i)
          {
            if (viewport->DrawData->CmdLists[i]->VtxBuffer.Size <= 0)
              continue;

            const size_t bytes = static_cast<size_t> (viewport->DrawData->CmdLists[i]->VtxBuffer.Size) * sizeof (ImDrawVert);
            std::memcpy (newVtxBufferData.data() + offset, viewport->DrawData->CmdLists[i]->VtxBuffer.Data, bytes);
            offset += bytes;
          }
        }

        // Compare snapshot with new buffer
        if (! bRefresh)
          bRefresh = std::memcmp (snapVtxBufferData.data(), newVtxBufferData.data(), newVtxBufferSize) != 0;
      }

      // Store snapshot
      snapVtxBufferData.swap (newVtxBufferData);
      snapVtxBufferSize = newVtxBufferSize;
    }

    // Update, Render and Present the main and any additional Platform Windows
    if (io.ConfigFlags & ImGuiConfigFlags_ViewportsEnable)
    {
      // This recreates any additional viewports (index 1+)
      if (RecreateWin32Windows)
      {   RecreateWin32Windows = false;

        // If the Win32 windows should be recreated, we set the LastFrameActive to 0 here to
        //   force ImGui::UpdatePlatformWindows() below to recreate them.
        for (int i = 1; i < ImGui::GetCurrentContext()->Viewports.Size; i++)
        {
          ImGuiViewportP* viewport = ImGui::GetCurrentContext()->Viewports[i];
          viewport->LastFrameActive = 0;
        }
      }
    }

    const DWORD framePlatform = SKIF_Util_timeGetTime1 ( );

    ImGui::UpdatePlatformWindows ( ); // This creates all ImGui related windows, including the main application window, and also updates the window and swapchain sizes etc

    const DWORD frameRender   = SKIF_Util_timeGetTime1 ( );

    if (bRefresh)
    {
      // This renders the main viewport (index 0)
      ImGui_ImplDX11_RenderDrawData (ImGui::GetDrawData ());

      // This renders any additional viewports (index 1+)
      ImGui::RenderPlatformWindowsDefault (); // Also eventually calls ImGui_ImplDX11_SwapBuffers ( ) which Presents ( )

      // This runs only once, after the ImGui window has been created
      if (SKIF_ImGui_hWnd != NULL)
        SK_RunOnce (
          SKIF_Util_GetMonitorHzPeriod (SKIF_ImGui_hWnd, MONITOR_DEFAULTTOPRIMARY, dwDwmPeriod);
        )
    }

    if (startupTiming)
    {
      const DWORD frameEnd = SKIF_Util_timeGetTime1 ( );

      startupFrame++;

      PLOG_VERBOSE << "[Startup] Frame " << startupFrame << " ended " << (frameEnd - SKIF_startupTime) << " ms after init: "
                   << (framePlatform - frameStart)  << " ms building it ("
                   <<  (startupNewFrame - frameStart)                       << " ms before NewFrame, "
                   <<  (startupUI       - startupNewFrame)                  << " ms NewFrame, "
                   <<   startupLibrary                                      << " ms library tab, "
                   << ((startupRender   - startupUI) - startupLibrary)      << " ms rest of the UI, "
                   <<  (startupRendered - startupRender)                    << " ms ImGui::Render, "
                   <<  (framePlatform   - startupRendered)                  << " ms after it), "
                   << (frameRender   - framePlatform) << " ms updating the windows, "
                   << (frameEnd      - frameRender)   << " ms rendering and presenting"
                   << ((! bRefresh)               ? " (not rendered)"   : "")
                   << ((SKIF_ImGui_hWnd == NULL)  ? " (no window yet)"  : "")
                   << ((SKIF_FirstPresentDone)    ? " (first present)"  : "") << ".";

      startupFrameEnd = frameEnd;

      if (SKIF_FirstPresentDone || startupFrame >= 100)
        startupTiming = false;
    }

    // SKIF has started (see SKIF_OnStartupFinished)
    if (SKIF_FirstPresentDone)
      SKIF_OnStartupFinished ( );

    if ( startedMinimized && SKIF_ImGui_IsFocused ( ) )
    {
      startedMinimized = false;
      if ( _registry.bOpenAtCursorPosition )
        RepositionSKIF = true;
    }

    // Release any leftover resources from last frame
    IUnknown* pResource = nullptr;
    bool      released  = false;
    size_t    releases  = 0;
    IUnknown* pFirst    = nullptr;
    while (! SKIF_ResourcesToFree.empty ())
    {
      if (SKIF_ResourcesToFree.try_pop (pResource))
      {
        CComPtr <IUnknown> ptr = pResource;

        if (releases++ == 0)
          pFirst = ptr.p;

        ptr.p->Release();
        released = true;
      }

      if (invalidatedDevice == 2)
        invalidatedDevice = 0;
    }

    PLOG_VERBOSE_IF (releases == 1) << "SKIF_ResourcesToFree: Released " << pFirst;
    PLOG_VERBOSE_IF (releases >  1) << "SKIF_ResourcesToFree: Released " << releases << " resources";

    // Flushed before SKIF goes to sleep (see SKIF_D3D11_FlushPending)
    if (released)
      SKIF_D3D11_FlushPending.store (true);

    // If process should stop, post WM_QUIT
    if ((! bKeepProcessAlive))// && SKIF_ImGui_hWnd != 0)
      PostQuitMessage (0);
      //PostMessage (hWnd, WM_QUIT, 0x0, 0x0);

    // Handle dynamic pausing
    bool pause = false;
    static int
      processAdditionalFrames = 0;

    bool input = SKIF_ImGui_IsAnyInputDown ( ) || uiLastMsg == WM_SKIF_GAMEPAD ||
                   (uiLastMsg >= WM_MOUSEFIRST && uiLastMsg <= WM_MOUSELAST)   ||
                   (uiLastMsg >= WM_KEYFIRST   && uiLastMsg <= WM_KEYLAST  );

    // We want SKIF to continue rendering in some specific scenarios
    if (KeyboardHint != PopupState_Closed)
      processAdditionalFrames = ImGui::GetFrameCount ( ) + 3; // If the keyboard hint/search is active
    else if (uiLastMsg == WM_SETCURSOR  || uiLastMsg == WM_TIMER   ||
             uiLastMsg == WM_SETFOCUS   || uiLastMsg == WM_KILLFOCUS)
      processAdditionalFrames = ImGui::GetFrameCount ( ) + 3; // If we received some event changes
    else if (input)
      processAdditionalFrames = ImGui::GetFrameCount ( ) + 3; // If we received any gamepad input or an input is held down
    else if (svcTransitionFromPendingState)
      processAdditionalFrames = ImGui::GetFrameCount ( ) + 3; // If we transitioned away from a pending service state
    else if (1.0f > ImGui::GetCurrentContext()->DimBgRatio && ImGui::GetCurrentContext()->DimBgRatio > 0.0f)
      processAdditionalFrames = ImGui::GetFrameCount ( ) + 3; // If the background is currently currently undergoing a fade effect
    else if (SKIF_Tab_Selected == UITab_Library && coverFadeActive)
      processAdditionalFrames = ImGui::GetFrameCount ( ) + 3; // If the cover is currently undergoing a fade effect
    //else if (SKIF_Tab_Selected == UITab_Library && SKIF_LibraryArtwork::Get ( ).IsAnimatedCoverPlaying ( ))
    //  processAdditionalFrames = ImGui::GetFrameCount ( ) + 3; // If an animated cover is playing (hovered)
    else if (ImGui::notifications.size() > 0)
      processAdditionalFrames = ImGui::GetFrameCount ( ) + 3; // If we have any visible notifications
    else if (addAdditionalFrames > 0)
      processAdditionalFrames = ImGui::GetFrameCount ( ) + addAdditionalFrames; // Used when the cover is currently loading in, or the update check just completed
    else if (ImGui::GetFrameCount ( ) > processAdditionalFrames)
      processAdditionalFrames = 0;

    addAdditionalFrames = 0;

    //OutputDebugString((L"Framerate: " + std::to_wstring(ImGui::GetIO().Framerate) + L"\n").c_str());

    // Clear gamepad/nav input for the next frame as we're done with it
    //memset (ImGui::GetIO ( ).NavInputs, 0, sizeof(ImGui::GetIO ( ).NavInputs));

    //if (uiLastMsg == WM_SKIF_GAMEPAD)
    //  OutputDebugString(L"[doWhile] Message spotted: WM_SKIF_GAMEPAD\n");
    //else if (uiLastMsg == WM_SKIF_COVER)
    //  OutputDebugString(L"[doWhile] Message spotted: WM_SKIF_COVER\n");
    //else if (uiLastMsg != 0x0)
    //  OutputDebugString((L"[doWhile] Message spotted: " + std::to_wstring(uiLastMsg) + L"\n").c_str());

    // Pause if we don't need to render any additional frames
    if (processAdditionalFrames == 0)
      pause = true;

    // Don't pause if there's hidden frames that needs rendering
    if (HiddenFramesContinueProcessing)
      pause = false;

    // Follow up on our attempt to restart the Steam client
    if (SteamProcessHandle != NULL &&
        SteamProcessHandle != INVALID_HANDLE_VALUE)
    {
      // When Steam has closed, restart it again
      if (WaitForSingleObject (SteamProcessHandle, 0) != WAIT_TIMEOUT)
      {
        // Stop waiting for it on all tabs
        SKIF_Util_RemoveWatchHandle (SteamProcessHandle, UITab_ALL);

        PLOG_INFO << "Starting up the Steam client...";
        SKIF_Util_OpenURI (L"steam://open/main");

        CloseHandle (SteamProcessHandle);
        SteamProcessHandle = NULL;
      }
    }

    SK_RunOnce (PLOG_INFO << "Processed first frame! Start -> End took " << (SKIF_Util_timeGetTime1() - SKIF_firstFrameTime) << " ms.");

    do
    {
      DWORD msSleep = 1000000 / dwDwmPeriod; // Assume 60 Hz (16 ms) by default

      // Pause rendering
      if (pause)
      {
        static bool bWaitTimeoutMsgInputFallback = false;

        // Empty working set before we pause
        // - Bad idea because it will immediately hitch when that stuff has to be moved back from the pagefile
        //   There's no predicting how long it will take to move those pages back into memory
        SK_RunOnce (SKIF_Util_CompactWorkingSet ( ));

        // Resources were released since the last flush (see SKIF_D3D11_FlushPending): flush now, as SKIF goes to sleep and
        //   there is no Present ( ) to do it. While rendering, each Present ( ) flushes anyway.
        _FlushReleasedResources ( );

        // Create/update the timer when we are pausing
        if (_registry.bEfficiencyMode && ! _registry._EfficiencyMode && SKIF_Notify_hWnd != NULL && ! msgDontRedraw && ! SKIF_ImGui_IsFocused ( ))
          SetTimer (SKIF_Notify_hWnd, cIDT_TIMER_EFFICIENCY, 1000, (TIMERPROC) &SKIF_EfficiencyModeTimerProc);

        // Sleep until a message is in the queue or a change notification occurs
        DWORD res =
          MsgWaitForMultipleObjects (static_cast<DWORD>(std::min (vWatchHandles[SKIF_Tab_Selected].size(), SKIF_MaxWatchHandles)), vWatchHandles[SKIF_Tab_Selected].data(), false, bWaitTimeoutMsgInputFallback ? msSleep : INFINITE, QS_ALLINPUT); // Never more than the 63 handles it accepts

        // The below is required as a fallback if V-Sync OFF is forced on SKIF and e.g. analog stick drift is causing constant input.
        // Throttle to monitors refresh rate unless a new event is triggered, or user input is posted, but only if the frame rate is detected as being unlocked
        if (res == WAIT_FAILED)
        {
          SK_RunOnce (
          {
            PLOG_ERROR << "Waiting on a new message or change notification failed with error message: " << SKIF_Util_GetErrorAsWStr ( );
            PLOG_ERROR << "Timeout has permanently been set to the monitors refresh rate period (" << static_cast<float> (dwDwmPeriod / 1000) << ", " << msSleep << "ms) !";
            bWaitTimeoutMsgInputFallback = true;
          });
        }

        // Always process 3 additional frames after we wake up
        processAdditionalFrames = ImGui::GetFrameCount() + 3;
      }

      if (bRefresh && ! msgDontRedraw && SKIF_ImGui_hWnd != NULL)
      {
        static bool frameRateUnlocked = false;
        static int  unlockedCount     = 0;

        // If the frame rate was ever detected as being unlocked, use sleep as a limiter instead
        if (frameRateUnlocked)
        {
          timeBeginPeriod (1);
          Sleep           (msSleep);
          timeEndPeriod   (1);
        }

        else
        {
          //auto timePre = SKIF_Util_timeGetTime1 ( );

          extern bool SKIF_ImGui_ImplWin32_IsViewportVisible (ImGuiViewport* viewport);
          extern HANDLE SKIF_ImplDX11_ViewPort_GetWaitHandle (ImGuiViewport* viewport);
          static std::vector<HANDLE> vActiveSwapchainWaitHandles; // Reused every frame (keeps its capacity)
          vActiveSwapchainWaitHandles.clear ( );

          for (int i = 1; i < ImGui::GetCurrentContext()->Viewports.Size; i++)
          {
            ImGuiViewportP* viewport = ImGui::GetCurrentContext()->Viewports[i];

            if (SKIF_ImGui_ImplWin32_IsViewportVisible (viewport))
            {
              if (HANDLE h = SKIF_ImplDX11_ViewPort_GetWaitHandle (viewport))
                vActiveSwapchainWaitHandles.push_back(h);
            }
          }


          // Waitable Swapchains (used for Flip)
          if (! vActiveSwapchainWaitHandles.empty())
          {
            static bool bWaitTimeoutSwapChainsFallback = false;

            //PLOG_VERBOSE << "Waiting on " << vActiveSwapchainWaitHandles.size() << " swapchain wait objects...";

            DWORD res =
              WaitForMultipleObjectsEx (static_cast<DWORD>(vActiveSwapchainWaitHandles.size()), vActiveSwapchainWaitHandles.data(), true, bWaitTimeoutSwapChainsFallback ? msSleep : 1000, true);

            //OutputDebugString((L"[" + SKIF_Util_timeGetTimeAsWStr() + L"][#" + std::to_wstring(ImGui::GetFrameCount()) + L"] Maybe we'll be waiting? (handles: " + std::to_wstring(vActiveSwapchainWaitHandles.size()) + L")\n").c_str());
            if (res == WAIT_TIMEOUT)
            {
              // This is only expected to occur when an issue arises
              // e.g. the display driver resets and invalidates the
              // swapchain in the middle of a frame.
              PLOG_ERROR << "Timed out while waiting on the swapchain wait objects!";
            }

            // Only reason we use a timeout here is in case a swapchain gets destroyed on the same frame we try waiting on its handle
            else if (res == WAIT_FAILED)
            {
              SK_RunOnce (
              {
                PLOG_ERROR << "Waiting on the swapchain wait objects failed with error message: " << SKIF_Util_GetErrorAsWStr ( );
                PLOG_ERROR << "Timeout has permanently been set to the monitors refresh rate period (" << static_cast<float> (dwDwmPeriod / 1000) << ", " << msSleep << "ms !";
                bWaitTimeoutSwapChainsFallback = true;
              });
            }
          }

          // BitBlt relies on regular V-Sync (or the fallback ""framerate limiter"")
          else { }

#if 0
          auto timePost = SKIF_Util_timeGetTime1 ( );
          auto timeDiff = timePost - timePre;
          //PLOG_VERBOSE << "Waited: " << timeDiff << " ms (handles : " << vActiveSwapchainWaitHandles.size() << ")";

          // Fallback ""framerate limiter""
          static DWORD lastInput = timePre;

          if (SKIF_ImGui_IsAnyInputDown ( ))
            lastInput = timePost;

          if (! frameRateUnlocked && ! HiddenFramesContinueProcessing && lastInput != timePost && timeDiff <= 1 && ImGui::GetFrameCount() > 1000)
          {
            float maxFPS = static_cast<float> (dwDwmPeriod) / 400; // 400 == 2.5x FPS

            // If ImGui's detected frame rate is above the max FPS...
            if (ImGui::GetIO().Framerate > maxFPS)
            {
              // If we haven't received an input in the last 250ms...
              if (timePost > (lastInput + 250))
              {
                PLOG_WARNING << "Detected an unexpectedly high frame rate! Expected max " << maxFPS << " FPS (2.5x refresh rate), received: " << ImGui::GetIO().Framerate << " FPS...";
                unlockedCount++;
              }
            }
          }

          if (unlockedCount > 10)
          {
            frameRateUnlocked = true;
            PLOG_ERROR << "Framerate was detected as being unlocked, and an additional limiter has been enforced to the monitors refresh rate period (" << static_cast<float> (dwDwmPeriod / 1000) << ", " << msSleep << "ms) !";
          }
#endif
        }
      }

      // Frames whose content did not change are not presented, which also means there is no swapchain to wait on.
      //   Without a wait here the loop spins at tens of thousands of iterations per second for as long as something
      //     keeps it awake (e.g. while a notification is shown). New input or a change notification still wakes it at
      //       once, and the timeout is kept short as the fade effects of the viewer advance on a 15 ms tick.
      if (! bRefresh && ! pause && ! msgDontRedraw && ! HiddenFramesContinueProcessing && SKIF_ImGui_hWnd != NULL)
      {
        timeBeginPeriod (1);
        MsgWaitForMultipleObjects (static_cast<DWORD>(vWatchHandles[SKIF_Tab_Selected].size()), vWatchHandles[SKIF_Tab_Selected].data(), false, 4, QS_ALLINPUT);
        timeEndPeriod   (1);
      }

      // Reset stuff that's set as part of pumping the message queue
      msgDontRedraw = false;
      uiLastMsg     = 0x0;

      // Pump the message queue, and break if we receive a false (WM_QUIT or WM_QUERYENDSESSION)
      if (! _TranslateAndDispatch ( ))
        break;

      // If we added more frames, ensure we exit the loop
      if (addAdditionalFrames > 0)
        msgDontRedraw = false;

      // Disable Efficiency Mode when we are being interacted with
      if (_registry._EfficiencyMode && SKIF_Notify_hWnd != NULL && ! msgDontRedraw && SKIF_ImGui_IsFocused ( ))
      {
        // Wake up and disable idle priority + ECO QoS (let the system take over)
        SetPriorityClass (SKIF_Util_GetCurrentProcess(), NORMAL_PRIORITY_CLASS);
        SKIF_Util_SetProcessPowerThrottling (SKIF_Util_GetCurrentProcess(), -1);

        PLOG_DEBUG << "Disengaged efficiency mode";

        _registry._EfficiencyMode = false;
      }

      // Break if SKIF is no longer a window
      //if (! IsWindow (hWnd))
      //  break;

    } while (! SKIF_Shutdown.load() && msgDontRedraw); // For messages we don't want to redraw on, we set msgDontRedraw to true.
  }

  PLOG_INFO << "Exited main loop...";

  // Handle the service before we exit
  if (_inject.bCurrentState && ! _registry.bAllowBackgroundService )
  {
    PLOG_INFO << "Shutting down the service...";
    _inject._StartStopInject (true);
  }

  if (! _registry._LastSelectedWritten)
  {
    _registry.regKVLastSelectedGame.putData  (_registry.uiLastSelectedGame);
    _registry.regKVLastSelectedStore.putData (_registry.uiLastSelectedStore);
    _registry._LastSelectedWritten = true;
    PLOG_INFO << "Wrote the last selected game to registry: " << _registry.uiLastSelectedGame << " (" << _registry.uiLastSelectedStore << ")";
  }

  // The window of a plug-in has nothing of SKIF's own to keep, and must not overwrite what SKIF (perhaps running
  //   meanwhile) keeps: its categories, and the size and position of its window
  if (_Signal.PlugInPackage)
    PLOG_INFO << "Not writing the window and library state to the registry, as this instance installed a plug-in.";

  else
  {
    // Update the registry
    std::vector<std::wstring> _inNames, _inBools;
    _inNames.reserve (_registry.vecCategories.size ( ));
    _inBools.reserve (_registry.vecCategories.size ( ));
    for (auto& category : _registry.vecCategories)
    {
      _inNames.push_back (SK_UTF8ToWideChar (category.name));
      _inBools.push_back (std::to_wstring   (category.expanded));
    }

    _registry.regKVCategories.     putDataMultiSZ (_inNames);
    _registry.regKVCategoriesState.putDataMultiSZ (_inBools);
    PLOG_INFO << "Wrote the collapsible category state to the registry.";

    // Remember whether the window was maximized (also if it was minimized, or closed to the notification area, while maximized)
    //   so it can be shown maximized on the next launch. Mini mode is never restored as maximized.
    WINDOWPLACEMENT wndPlacement = { };
    wndPlacement.length = sizeof (WINDOWPLACEMENT);

    _registry.bUIMaximized = (! _registry.bMiniMode && SKIF_ImGui_hWnd != NULL &&
                               (IsZoomed (SKIF_ImGui_hWnd) ||
                               (IsIconic (SKIF_ImGui_hWnd) && GetWindowPlacement (SKIF_ImGui_hWnd, &wndPlacement) &&
                                                              (wndPlacement.flags & WPF_RESTORETOMAXIMIZED))));
    _registry.regKVUIMaximized.putData (_registry.bUIMaximized);

    PLOG_INFO << "Wrote the maximized state to the registry: " << _registry.bUIMaximized;

    // Store the size and position the window had when it was last neither maximized nor minimized
    {
      // Only store the window size if we are not in service mode
      if (! _registry.bMiniMode  &&
          SKIF_vecRestoredModeDPIUnaware.x > 0 &&
          SKIF_vecRestoredModeDPIUnaware.y > 0)
      {
        // Store a DPI-unaware size, so SKIF can automatically adjust it to the proper DPI on launch
        _registry.iUIWidth  = static_cast<int> (SKIF_vecRestoredModeDPIUnaware.x);
        _registry.iUIHeight = static_cast<int> (SKIF_vecRestoredModeDPIUnaware.y);

        _registry.regKVUIWidth .putData (_registry.iUIWidth);
        _registry.regKVUIHeight.putData (_registry.iUIHeight);

        PLOG_INFO << "Wrote the window size to the registry: " << _registry.iUIWidth << "x" << _registry.iUIHeight;
      }

      // Note that negative window positions are valid!
      if (SKIF_vecRestoredPosition.x != -1.0f &&
          SKIF_vecRestoredPosition.y != -1.0f)
      {
        // Doesn't seem to be needed
        //RECT dwmBorder = { };
        //if (S_OK == DwmGetWindowAttribute (SKIF_ImGui_hWnd, DWMWA_EXTENDED_FRAME_BOUNDS, &dwmBorder, sizeof(dwmBorder)))
        //{ }

        _registry.iUIPositionX = static_cast<int> (SKIF_vecRestoredPosition.x);
        _registry.iUIPositionY = static_cast<int> (SKIF_vecRestoredPosition.y);

        _registry.regKVUIPositionX.putData (_registry.iUIPositionX);
        _registry.regKVUIPositionY.putData (_registry.iUIPositionY);

        PLOG_INFO << "Wrote the window position to the registry: " << _registry.iUIPositionX << ", " << _registry.iUIPositionY;
      }
    }
  }

  // Closing the window while a plug-in is handled answers no to what it asks; let its threads finish
  SKIF_PlugIn_Shutdown ( );

  SKIF_Util_UnregisterNetworkEvents   ( );
  SKIF_Util_UnregisterHotKeySVCTemp   ( );
  SKIF_Util_UnregisterHotKeyHDRToggle ( );
  //SKIF_Util_SetEffectivePowerModeNotifications (false); // (this serves no purpose yet)

  PLOG_INFO << "Killing timers...";
  KillTimer (SKIF_Notify_hWnd, _inject.IDT_REFRESH_INJECTACK);
  KillTimer (SKIF_Notify_hWnd, _inject.IDT_REFRESH_PENDING);
  KillTimer (SKIF_Notify_hWnd, IDT_REFRESH_TOOLTIP);
  KillTimer (SKIF_Notify_hWnd, IDT_REFRESH_UPDATER);
  KillTimer (SKIF_Notify_hWnd, cIDT_TIMER_EFFICIENCY);

  PLOG_INFO << "Shutting down ImGui...";
  ImGui_ImplDX11_Shutdown     ( );
  ImGui_ImplWin32_Shutdown    ( );

  CleanupDeviceD3D            ( );
  CleanupPendingDeviceD3D     ( );

  PLOG_INFO << "Destroying notification icon...";
  _gamepad.UnregisterDevNotification ( );
  SKIF_Shell_DeleteNotifyIcon ( );
  if (hDisplayPowerNotify != NULL)
    UnregisterPowerSettingNotification (hDisplayPowerNotify);
  DestroyWindow             (SKIF_Notify_hWnd);

  PLOG_INFO << "Destroying ImGui context...";
  ImGui::DestroyContext       ( );

  SKIF_ImGui_hWnd  = NULL;
  SKIF_Notify_hWnd = NULL;

  PLOG_INFO << "Exiting process with code " << SKIF_ExitCode;
  return SKIF_ExitCode;
}


// Helper functions

// D3D9 test stuff
//#define SKIF_D3D9_TEST

#ifdef SKIF_D3D9_TEST
#define D3D_DEBUG_INFO
#pragma comment (lib, "d3d9.lib")
#include <D3D9.h>
#endif

bool CreateDeviceD3D (HWND hWnd)
{
  static SKIF_RegistrySettings& _registry = SKIF_RegistrySettings::GetInstance ( );

#ifdef SKIF_D3D9_TEST
  /* Test D3D9 debugging */
  IDirect3D9* d3d = Direct3DCreate9(D3D_SDK_VERSION);

  if (d3d != nullptr)
  {
    D3DPRESENT_PARAMETERS pp = {};
    pp.BackBufferWidth = 800;
    pp.BackBufferHeight = 600;
    pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.BackBufferCount = 1;
    pp.MultiSampleType = D3DMULTISAMPLE_NONE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.hDeviceWindow = NULL;
    pp.Windowed = TRUE;
    pp.EnableAutoDepthStencil = TRUE;
    pp.AutoDepthStencilFormat = D3DFMT_D16;

    IDirect3DDevice9* device = nullptr;
    // Intentionally passing an invalid parameter to CreateDevice to cause an exception to be thrown by the D3D9 debug layer
    //HRESULT hr = d3d->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, NULL, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &device);
    HRESULT hr = d3d->CreateDevice(D3DADAPTER_DEFAULT, (D3DDEVTYPE)100, NULL, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &device);

    if (FAILED(hr))
    {
      //OutputDebugString(L"d3d->CreateDevice() failed!\n");
    }
  }

  else {
    OutputDebugString(L"Direct3DCreate9() failed!\n");
  }
#endif

  CComPtr <IDXGIFactory2> pFactory2;

  // The first time: take over the DXGI factory created alongside the init (see SKIF_D3DDllPreloadDone), waiting for it
  //   if it isn't done yet (it does the same work as creating one here would)
  static bool firstFactory = true;
  if (firstFactory)
  {   firstFactory = false;

    const auto waitStart = std::chrono::steady_clock::now ( );
    const bool wasDone   = SKIF_D3DDllPreloadDone.load (std::memory_order_acquire);

    SKIF_D3DDllPreloadDone.wait (false, std::memory_order_acquire);

    pFactory2.Attach (SKIF_D3DDllPreloadFactory); // Takes its reference
    SKIF_D3DDllPreloadFactory = nullptr;

    const double waitedMs = SKIF_StartupMs (waitStart);

    PLOG_VERBOSE << "[Startup] The Direct3D DLLs and the DXGI factory were preloaded in " << SKIF_D3DDllPreloadMs << " ms (the factory "
                 << SKIF_D3DDllPreloadFactoryMs << " ms), finished " << static_cast <int> (SKIF_D3DDllPreloadEndTime - SKIF_startupTime) << " ms after init"
                 << "; waited " << ((wasDone) ? 0.0 : waitedMs) << " ms for it"
                 << ((pFactory2 == nullptr) ? "; it failed, so the factory is created here." : ".");
  }

  if (pFactory2 == nullptr && FAILED (SKIF_DXGI_CreateDXGIFactory1 (__uuidof (IDXGIFactory2), (void **)&pFactory2.p)))
    return false;

  // Windows 7 (2013 Platform Update), or Windows 8+
  // SKIF_bCanFlip            =         true; // Should never be set to false here

  // Windows 8.1+
  _registry._RendererCanWaitSwapchain      =
    SKIF_Util_IsWindows8Point1OrGreater ( );

  // Windows 10 1709+ (Build 16299)
  // Querying the displays takes ~10 ms (the first time), so it runs alongside the device creation below. It's needed
  //   for the dummy swapchain at the end (std::jthread: also joined on the early returns)
  std::jthread hdrQuery ([&]
  {
    _registry._RendererCanHDR              =
      SKIF_Util_IsHDRActive (NULL);
  });

  CComQIPtr <IDXGIFactory5>
                  pFactory5 (pFactory2.p);

  // Windows 10+
  if (pFactory5 != nullptr)
  {
    BOOL supportsTearing = FALSE;
    pFactory5->CheckFeatureSupport (
                          DXGI_FEATURE_PRESENT_ALLOW_TEARING,
                                        &supportsTearing,
                                sizeof  (supportsTearing)
                                              );
    _registry._RendererCanAllowTearing = (supportsTearing != FALSE);

    pFactory5.Release();
  }

  // Overrides
  //_registry._RendererCanWaitSwapchain = false; // Waitable Swapchain
  //_registry._RendererCanHDR           = false; // HDR
  //_registry._RendererCanAllowTearing  = false; // Allow Tearing

  // D3D11Device
  D3D_FEATURE_LEVEL featureLevel;
  const D3D_FEATURE_LEVEL
                    featureLevelArray [4] = {
    D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
    D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0
  };

  D3D_DRIVER_TYPE driverType =
    (_registry.bHardwareAcceleration)
    ? D3D_DRIVER_TYPE_HARDWARE
    : D3D_DRIVER_TYPE_WARP;

  UINT createDeviceFlags = 0;
  // This MUST be disabled before public release! Otherwise systems without the Windows SDK installed will crash on launch.
  //createDeviceFlags |= D3D11_CREATE_DEVICE_DEBUG; // Enable debug layer of D3D11

  // At launch: start on WARP and create the hardware device on another thread (see SKIF_DeviceSwitchPending). Later
  //   calls (the device was removed, or the settings changed) create the device directly.
  //   The WARP device is created first and the hardware device only after it: creating the hardware device loads the
  //   display driver's DLLs, which holds the Windows loader lock for 100+ ms, and creating the WARP device at the same
  //   time (it loads d3d10warp.dll) then waits for that -- it took ~20 ms or ~130 ms depending on which came first.
  static bool firstDevice = true;
  const  bool startOnWARP = (firstDevice && driverType == D3D_DRIVER_TYPE_HARDWARE);
  firstDevice = false;

  if (startOnWARP)
    driverType = D3D_DRIVER_TYPE_WARP;

  PLOG_VERBOSE << "Creating D3D11 device with driver type: " << (driverType == D3D_DRIVER_TYPE_HARDWARE ? "Hardware" : "WARP")
               << ((startOnWARP) ? " (the hardware device is created in the background afterwards)" : "");

  // [Startup] diagnostics: the device creation time, and whether its DLL had to be loaded
  const DWORD dwCreateStart = SKIF_Util_timeGetTime1 ( );
  const bool  bWARPLoaded   = (GetModuleHandleW (L"d3d10warp.dll") != NULL);

  HRESULT hr = SKIF_DXGI_D3D11CreateDevice ( nullptr, driverType, nullptr,
                                          createDeviceFlags, featureLevelArray,
                                                      sizeof (featureLevelArray) / sizeof featureLevel,
                                            D3D11_SDK_VERSION,
                                                    &SKIF_pd3dDevice,
                                                            &featureLevel,
                                                    &SKIF_pd3dDeviceContext);

  if (driverType == D3D_DRIVER_TYPE_WARP)
    PLOG_DEBUG << "[Startup] Creating the WARP device took " << (SKIF_Util_timeGetTime1 ( ) - dwCreateStart) << " ms ("
               << (SKIF_Util_timeGetTime1 ( ) - SKIF_startupTime) << " ms after init; d3d10warp.dll "
               << ((bWARPLoaded) ? "was already loaded" : "had to be loaded") << ").";

  // Running on WARP: the hardware device is created once SKIF has started (see SKIF_D3D11_StartHardwareDevice)
  if (startOnWARP && SUCCEEDED (hr))
  {
    SKIF_MainThreadId        = GetCurrentThreadId ( );
    SKIF_HardwareDeviceFlags = createDeviceFlags;
    SKIF_DeviceSwitchPending.store (true);
  }

  else if (startOnWARP) // Starting on WARP failed: create the hardware device here instead
  {
    PLOG_WARNING << "D3D11CreateDevice failed when using WARP. Creating the hardware device instead...";

    driverType = D3D_DRIVER_TYPE_HARDWARE;

    hr = SKIF_DXGI_D3D11CreateDevice ( nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                          createDeviceFlags, featureLevelArray,
                                                      sizeof (featureLevelArray) / sizeof featureLevel,
                                            D3D11_SDK_VERSION,
                                                    &SKIF_pd3dDevice,
                                                            &featureLevel,
                                                    &SKIF_pd3dDeviceContext);
  }

  if (FAILED (hr) && driverType != D3D_DRIVER_TYPE_WARP)
  {
    PLOG_WARNING << "D3D11CreateDevice failed when using hardware. Attempting with WARP...";
    hr = SKIF_DXGI_D3D11CreateDevice ( nullptr, D3D_DRIVER_TYPE_WARP, nullptr,
                                          createDeviceFlags, featureLevelArray,
                                                      sizeof (featureLevelArray) / sizeof featureLevel,
                                            D3D11_SDK_VERSION,
                                                    &SKIF_pd3dDevice,
                                                            &featureLevel,
                                                    &SKIF_pd3dDeviceContext);
  }

  if (FAILED (hr))
  {
    PLOG_FATAL << "D3D11CreateDevice failed!";
    return false;
  }

  // What adapter do we find ourselves on?
  CComPtr<IDXGIDevice> dxgiDevice;
  if (SUCCEEDED (SKIF_pd3dDevice->QueryInterface(IID_PPV_ARGS(&dxgiDevice))))
  {
    CComPtr<IDXGIAdapter> adapter;
    if (SUCCEEDED (dxgiDevice->GetAdapter(&adapter)))
    {
      DXGI_ADAPTER_DESC desc;
      if (SUCCEEDED (adapter->GetDesc(&desc)))
      {
        PLOG_INFO << "D3D11 device created on adapter: " << desc.Description;
      }
    }
  }

  // The display query started above
  hdrQuery.join ( );

  // We need to try creating a dummy swapchain before we actually start creating
  //   viewport windows. This is to ensure a compatible format is used from the
  //   get go, as e.g. using WS_EX_NOREDIRECTIONBITMAP on a BitBlt window will
  //   cause it to be hidden entirely.

  if (pFactory2 != nullptr)
  {
    CComQIPtr <IDXGISwapChain1>
                   pSwapChain1;

    DXGI_FORMAT dxgi_format;

    // HDR formats
    if (_registry._RendererCanHDR && _registry.iHDRMode > 0)
    {
      // Disable support for HDR10, it looks terrible and I want it gone.
      if (_registry.iHDRMode == 1)
          _registry.iHDRMode = 2;

      if (_registry.iHDRMode == 2)
        dxgi_format = DXGI_FORMAT_R16G16B16A16_FLOAT; // scRGB (16 bpc)
      else
        dxgi_format = DXGI_FORMAT_R10G10B10A2_UNORM;  // HDR10 (10 bpc)
    }

    // SDR formats
    else {
      if      (_registry.iSDRMode == 2)
        dxgi_format = DXGI_FORMAT_R16G16B16A16_FLOAT; // 16 bpc
      else if (_registry.iSDRMode == 1 && SKIF_Util_IsWindowsVersionOrGreater (10, 0, 16299))
        dxgi_format = DXGI_FORMAT_R10G10B10A2_UNORM;  // 10 bpc (apparently only supported for flip on Win10 1709+
      else
        dxgi_format = DXGI_FORMAT_R8G8B8A8_UNORM;     // 8 bpc;
    }

    // Create a dummy swapchain for the dummy viewport
    DXGI_SWAP_CHAIN_DESC1
      swap_desc                  = { };
      swap_desc.Width              = 8;
      swap_desc.Height             = 8;
      swap_desc.Format             = dxgi_format;
      swap_desc.BufferUsage        = DXGI_USAGE_RENDER_TARGET_OUTPUT;
      swap_desc.Flags              = 0x0;
      swap_desc.SampleDesc.Count   = 1;
      swap_desc.SampleDesc.Quality = 0;

    // Assume flip by default
    swap_desc.BufferCount  = 3; // Must be 2-16 for flip model

    if (_registry._RendererCanWaitSwapchain)
      swap_desc.Flags     |= DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

    if (_registry._RendererCanAllowTearing)
      swap_desc.Flags     |= DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;

    for (auto  _swapEffect : {DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL, DXGI_SWAP_EFFECT_DISCARD}) // DXGI_SWAP_EFFECT_FLIP_DISCARD
    {
      swap_desc.SwapEffect = _swapEffect;

      // In case flip failed, fall back to using BitBlt
      if (_swapEffect == DXGI_SWAP_EFFECT_DISCARD)
      {
        swap_desc.Format       = DXGI_FORMAT_R8G8B8A8_UNORM;
        swap_desc.BufferCount  = 1;
        swap_desc.Flags        = 0x0;
        _registry._RendererCanHDR           = false;
        _registry._RendererCanWaitSwapchain = false;
        _registry._RendererCanAllowTearing = false;
        _registry.iUIMode      = 0;
      }

      if (SUCCEEDED (pFactory2->CreateSwapChainForHwnd (SKIF_pd3dDevice, hWnd, &swap_desc, NULL, NULL,
                                &pSwapChain1 )))
      {
        pSwapChain1.Release();
        break;
      }
    }

    pFactory2.Release();

    return true;
  }

  //CreateRenderTarget ();

  return false;
}

void CleanupDeviceD3D (void)
{
  //CleanupRenderTarget ();

  //IUnknown_AtomicRelease ((void **)&g_pSwapChain);
  IUnknown_AtomicRelease ((void **)&SKIF_pd3dDeviceContext);
  IUnknown_AtomicRelease ((void **)&SKIF_pd3dDevice);
}

// At exit: a hardware device that was never switched to (see SKIF_DeviceSwitchPending). Not part of CleanupDeviceD3D ( ),
//   which also runs when switching to it and when the device is recreated
static void CleanupPendingDeviceD3D (void)
{
  if (SKIF_PendingDeviceReady.exchange (false))
  {
    IUnknown_AtomicRelease ((void **)&SKIF_pd3dPendingDeviceContext);
    IUnknown_AtomicRelease ((void **)&SKIF_pd3dPendingDevice);
  }
}

// Started on WARP: the hardware device is ready to be switched to (by ImGui_ImplDX11_NewFrame)
bool SKIF_D3D11_IsPendingDeviceReady (void)
{
  return SKIF_PendingDeviceReady.load ( );
}

// Replaces the WARP device with the hardware device. Called by ImGui_ImplDX11_NewFrame ( ) on the main thread, once
//   everything created on the WARP device by the ImGui backend (swapchains, device objects) has been released
bool SKIF_D3D11_AdoptPendingDevice (void)
{
  extern DWORD invalidatedDevice;

  if (! SKIF_PendingDeviceReady.load ( ))
    return false;

  // Release the WARP device (not with CleanupDeviceD3D ( ): see CleanupPendingDeviceD3D)
  IUnknown_AtomicRelease ((void **)&SKIF_pd3dDeviceContext);
  IUnknown_AtomicRelease ((void **)&SKIF_pd3dDevice);

  SKIF_pd3dDevice               = SKIF_pd3dPendingDevice;
  SKIF_pd3dDeviceContext        = SKIF_pd3dPendingDeviceContext;
  SKIF_pd3dPendingDevice        = nullptr;
  SKIF_pd3dPendingDeviceContext = nullptr;
  SKIF_PendingDeviceReady.store (false);

  // Textures the main thread created on WARP are reloaded by the library tab (other threads waited for the switch)
  if (SKIF_TexturesOnWARP.load ( ))
    invalidatedDevice = 1;

  // Threads waiting in SKIF_D3D11_GetDevice ( ) continue, on the hardware device
  SKIF_DeviceSwitchPending.store (false);

  CComPtr <IDXGIDevice> dxgiDevice;
  if (SUCCEEDED (SKIF_pd3dDevice->QueryInterface (IID_PPV_ARGS (&dxgiDevice))))
  {
    CComPtr <IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC      desc;

    if (SUCCEEDED (dxgiDevice->GetAdapter (&adapter)) && SUCCEEDED (adapter->GetDesc (&desc)))
      PLOG_INFO << "Switched from WARP to the D3D11 device on adapter: " << desc.Description << " (" << (SKIF_Util_timeGetTime1 ( ) - SKIF_startupTime) << " ms after init).";
  }

  return true;
}

// Prevent race conditions between asset loading and device init
//
void SKIF_WaitForDeviceInitD3D (void)
{
  while (SKIF_pd3dDevice        == nullptr    ||
         SKIF_pd3dDeviceContext == nullptr /* ||
         SKIF_g_pSwapChain        == nullptr  */ )
  {
    Sleep (10UL);
  }
}

CComPtr <ID3D11Device>
SKIF_D3D11_GetDevice (bool bWait)
{
  if (bWait)
    SKIF_WaitForDeviceInitD3D ();

  // Started on WARP: resources are created on the hardware device, so other threads wait for the switch (done on the
  //   main thread, which therefore doesn't wait). Anything created on WARP is reloaded after it (see AdoptPendingDevice).
  if (SKIF_DeviceSwitchPending.load ( ))
  {
    if (bWait && GetCurrentThreadId ( ) != SKIF_MainThreadId)
    {
      while (SKIF_DeviceSwitchPending.load ( ))
        Sleep (5);
    }

    else
      SKIF_TexturesOnWARP.store (true);
  }

  return
    SKIF_pd3dDevice;
}

bool SKIF_D3D11_IsDevicePtr (void)
{
  return (SKIF_pd3dDevice != nullptr)
                     ? true : false;
}

/*
void CreateRenderTarget (void)
{
  ID3D11Texture2D*                           pBackBuffer = nullptr;
  g_pSwapChain->GetBuffer (0, IID_PPV_ARGS (&pBackBuffer));

  if (pBackBuffer != nullptr)
  {
    g_pd3dDevice->CreateRenderTargetView   ( pBackBuffer, nullptr, &SKIF_g_mainRenderTargetView);
                                             pBackBuffer->Release ();
  }
}

void CleanupRenderTarget (void)
{
  IUnknown_AtomicRelease ((void **)&SKIF_g_mainRenderTargetView);
}
*/

// Win32 message handler
LRESULT
WINAPI
SKIF_WndProc (HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
  UNREFERENCED_PARAMETER (hWnd);
  UNREFERENCED_PARAMETER (lParam);

  // This is the message procedure that handles all custom SKIF window messages and actions

  UpdateFlags uFlags = UpdateFlags_Unknown;

  static SKIF_CommonPathsCache&   _path_cache = SKIF_CommonPathsCache  ::GetInstance ( );
  static SKIF_RegistrySettings&   _registry   = SKIF_RegistrySettings  ::GetInstance ( );
  static SKIF_InjectionContext&   _inject     = SKIF_InjectionContext  ::GetInstance ( );
  static SKIF_GamePadInputHelper& _gamepad    = SKIF_GamePadInputHelper::GetInstance ( );
  // We don't define this here to ensure it doesn't get created before we are ready to handle it
//static SKIF_Updater&          _updater    = SKIF_Updater         ::GetInstance ( );

  switch (msg)
  {
    case WM_DEVICECHANGE:
      switch (wParam)
      {
        case DBT_DEVICEARRIVAL:
        case DBT_DEVICEREMOVECOMPLETE:
        {
          // A network drive was connected (broadcast to all top-level windows): watches on network folders that
          //   could not be set up are tried again (see SKIF_Util_RetryNetworkPaths)
          if (wParam == DBT_DEVICEARRIVAL && lParam != 0 &&
              ((DEV_BROADCAST_HDR *)lParam)->dbch_devicetype == DBT_DEVTYP_VOLUME &&
              ((DEV_BROADCAST_VOLUME *)lParam)->dbcv_flags & DBTF_NET)
          {
            PLOG_VERBOSE << "A network drive was connected; network folders that could not be reached are tried again.";
            SKIF_Util_RetryNetworkPaths ( );
          }

          // Only process these if controller support is enabled
          if (_registry.bControllers)
          {
            DEV_BROADCAST_HDR* pDevHdr =
              (DEV_BROADCAST_HDR *)lParam;
            if (pDevHdr->dbch_devicetype == DBT_DEVTYP_DEVICEINTERFACE)
            {
              DEV_BROADCAST_DEVICEINTERFACE_W *pDev =
                (DEV_BROADCAST_DEVICEINTERFACE_W *)pDevHdr;

              static constexpr GUID GUID_DEVINTERFACE_HID =
                { 0x4D1E55B2L, 0xF16F, 0x11CF, { 0x88, 0xCB, 0x00, 0x11, 0x11, 0x00, 0x00, 0x30 } };

              if (IsEqualGUID (pDev->dbcc_classguid, GUID_DEVINTERFACE_HID))
              {
                // Check for changes in case any device has arrived
                if (wParam == DBT_DEVICEARRIVAL)
                {
                  PLOG_VERBOSE << "A HID device has arrived, and we need to refresh gamepad connectivity...";
                  _gamepad.InvalidateGamePads( );
                  _gamepad.WakeThread ( );
                }

                // Only check for changes if a device was removed if we actually had a connected gamepad
                else if (wParam == DBT_DEVICEREMOVECOMPLETE && _gamepad.HasGamePad ( ))
                {
                  PLOG_VERBOSE << "A HID device was removed, and we need to refresh gamepad connectivity...";
                  _gamepad.InvalidateGamePads( );
                  _gamepad.WakeThread ( );
                }
              }
            }
          }
        }
      }
      break;

    // A launcher instance hands the jump list update of its launch over to this instance (see SKIF_Startup_PromoteJumpListItem)
    case WM_COPYDATA:
    {
      const COPYDATASTRUCT* pcds =
        reinterpret_cast <const COPYDATASTRUCT*> (lParam);

      if (pcds          != nullptr                           &&
          pcds->dwData  == SKIF_CopyData_PromoteJumpListItem &&
          pcds->lpData  != nullptr                           &&
          pcds->cbData  >= sizeof (wchar_t)                  &&
          pcds->cbData  <= 64 * 1024                         &&
          pcds->cbData  %  sizeof (wchar_t) == 0)
      {
        std::wstring arguments (static_cast <const wchar_t*> (pcds->lpData), pcds->cbData / sizeof (wchar_t));
        arguments.resize (wcsnlen (arguments.c_str ( ), arguments.length ( ))); // Up to the terminating null

        // The data is only valid during the call, so the copy is used by the worker thread
        SKIF_Shell_PromoteJumpListItemAsync (arguments);

        msgDontRedraw = true;
        return TRUE;
      }
    }
    break;

    case WM_HOTKEY:
      if (wParam == SKIF_HotKey_HDR)
        SKIF_Util_EnableHDROutput ( );

      // Whitelists the process of the foreground window (unless it is SKIF, Windows or a store client), and starts the service
      //   for it. Nothing happens if Special K is already active in that process.
      else if (wParam == SKIF_HotKey_SVC)
        _inject.StartServiceForForeground ( );

    break;

    // System wants to shut down and is asking if we can allow it
    case WM_QUERYENDSESSION:
      PLOG_INFO << "System in querying if we can shut down!";
      return true;
      break;

    case WM_ENDSESSION:
      // Session is shutting down -- perform any last minute changes!
      if (wParam == 1)
      {
        PLOG_INFO << "Received system shutdown signal!";

        if (! _registry._LastSelectedWritten)
        {
          _registry.regKVLastSelectedGame.putData  (_registry.uiLastSelectedGame);
          _registry.regKVLastSelectedStore.putData (_registry.uiLastSelectedStore);
          _registry._LastSelectedWritten = true;
          PLOG_INFO << "Wrote the last selected game to registry: " << _registry.uiLastSelectedGame << " (" << _registry.uiLastSelectedStore << ")";
        }

        SKIF_Shutdown.store(true);
      }
      //return 0;
      break;

    case WM_QUIT:
      SKIF_Shutdown.store(true);
      break;

    case WM_SETTINGCHANGE:
      // ImmersiveColorSet is sent when either SystemUsesLightTheme (OS) or AppsUseLightTheme (apps) changes
      // If both are changed by the OS at the same time, two messages are sent to all apps
      if (lParam != NULL && _registry.iStyle == 0 && _wcsicmp (L"ImmersiveColorSet", reinterpret_cast<wchar_t*> (lParam)) == 0)
      {
        bool oldMode = _registry._StyleLightMode;

        ImGuiStyle            newStyle;
        SKIF_ImGui_SetStyle (&newStyle);

        // Only log and change the DWM borders if the color mode was actually changed
        if (oldMode != _registry._StyleLightMode)
        {
          PLOG_VERBOSE << "Detected a color change through a ImmersiveColorSet broadcast.";

          extern void
            SKIF_ImGui_ImplWin32_UpdateDWMBorders (void);
            SKIF_ImGui_ImplWin32_UpdateDWMBorders (    );
        }
      }

      break;

    case WM_POWERBROADCAST:
      if (wParam == PBT_POWERSETTINGCHANGE && lParam != 0)
      {
        auto setting = reinterpret_cast<const POWERBROADCAST_SETTING*> (lParam);

        // 0 = off, 1 = on, 2 = dimmed
        if (IsEqualGUID (setting->PowerSetting, GUID_CONSOLE_DISPLAY_STATE) && setting->DataLength >= sizeof (DWORD))
        {
          DWORD state = 1;
          memcpy (&state, setting->Data, sizeof (state));
          SKIF_DisplaysOff = (state == 0);
        }
      }

      if (wParam == PBT_APMSUSPEND)
      {
        // The system allows approximately two seconds for an application to handle this notification.
        // If an application is still performing operations after its time allotment has expired, the system may interrupt the application.
        PLOG_INFO << "System is suspending operation.";
        if (! _registry._LastSelectedWritten)
        {
          _registry.regKVLastSelectedGame.putData  (_registry.uiLastSelectedGame);
          _registry.regKVLastSelectedStore.putData (_registry.uiLastSelectedStore);
          _registry._LastSelectedWritten = true;
          PLOG_INFO << "Wrote the last selected game to registry: " << _registry.uiLastSelectedGame << " (" << _registry.uiLastSelectedStore << ")";
        }
      }

      // If the system wakes due to an external wake signal (remote wake), the system broadcasts only the PBT_APMRESUMEAUTOMATIC event.
      // The PBT_APMRESUMESUSPEND event is not sent.
      if (wParam == PBT_APMRESUMEAUTOMATIC)
      {
        PLOG_DEBUG << "Operation is resuming automatically from a low-power state.";
      }

      // If the system wakes due to user activity (such as pressing the power button) or if the system detects user interaction at the physical
      // console (such as mouse or keyboard input) after waking unattended, the system first broadcasts the PBT_APMRESUMEAUTOMATIC event, then
      // it broadcasts the PBT_APMRESUMESUSPEND event. In addition, the system turns on the display.
      // Your application should reopen files that it closed when the system entered sleep and prepare for user input.
      if (wParam == PBT_APMRESUMESUSPEND)
      {
        PLOG_INFO << "Operation is resuming from a low-power state due to user activity.";
        if (_registry.iCheckForUpdates == 2)
          SKIF_Updater::GetInstance ( ).CheckForUpdates ( );
      }

      break;

    case WM_GETICON: // Work around bug in Task Manager sending this message every time it refreshes its process list
      msgDontRedraw = true;
      return true;
      break;

    case WM_DISPLAYCHANGE:
      SKIF_Util_UpdateMonitors     ( );
      SKIF_Util_GetMonitorHzPeriod (SKIF_ImGui_hWnd, MONITOR_DEFAULTTONEAREST, dwDwmPeriod);

      if (SKIF_Tab_Selected == UITab_Hardware)
        RefreshHardwareTab = true; // Only set this if the Hardware tab is actually selected

      if (SKIF_Tab_Selected == UITab_Settings)
        RefreshSettingsTab = true; // Only set this if the Settings tab is actually selected
      break;

    case WM_SKIF_MINIMIZE:
      if (SKIF_ImGui_hWnd != NULL)
      {
        // The window of a plug-in has no notification icon to come back from, so it is only minimized
        if (_registry.bCloseToTray && ! SKIF_isTrayed && ! _Signal.PlugInPackage)
        {
          ShowWindow       (SKIF_ImGui_hWnd, SW_MINIMIZE);
          ShowWindow       (SKIF_ImGui_hWnd, SW_HIDE);
          UpdateWindow     (SKIF_ImGui_hWnd);
          SKIF_isTrayed    = true;
        }

        else if (! _registry.bCloseToTray || _Signal.PlugInPackage) {
          ShowWindowAsync (SKIF_ImGui_hWnd, SW_MINIMIZE);
        }
      }
      break;

    case WM_SKIF_START:
      if (_inject.runState != SKIF_InjectionContext::RunningState::Started)
        _inject._StartStopInject (false);
      else if (_inject.runState == SKIF_InjectionContext::RunningState::Started)
        _inject.SetStopOnInjectionEx (false);
      break;

    case WM_SKIF_TEMPSTART:
    case WM_SKIF_TEMPSTARTEXIT:
      if (_inject.runState != SKIF_InjectionContext::RunningState::Started)
        _inject._StartStopInject (false, true);
      else if (_inject.runState == SKIF_InjectionContext::RunningState::Started)
        _inject.SetStopOnInjectionEx (true);

      if (msg == WM_SKIF_TEMPSTARTEXIT)
        _registry._ExitOnInjection = true;
      break;

    case WM_SKIF_STOP:
      _inject._StartStopInject   (true);
      break;

    // The library tab starts the refresh on the frames this message adds (see the end of this function), and the
    //   library worker posts WM_SKIF_ICON once it is done, so that its results are swapped in
    case WM_SKIF_REFRESHGAMES:
      RepopulateGames = true;
      SelectNewSKIFGame = (uint32_t)wParam;
      break;

    case WM_SKIF_REFRESHFOCUS:
      // Ensure the gamepad input thread knows what state we are actually in
      if (SKIF_ImGui_IsFocused ( ))
        _gamepad.WakeThread  ( );
      else
        _gamepad.SleepThread ( );
      break;

    case WM_SKIF_LAUNCHER:
      if (_inject.runState != SKIF_InjectionContext::RunningState::Started)
      {
        PLOG_INFO << "Suppressing the initial 'Please launch a game to continue' notification...";
        _registry._SuppressServiceNotification = true;
        _inject._StartStopInject (false, true, wParam, static_cast <int> (lParam)); // wParam = elevated, lParam = auto-stop behavior
      }

      // Reload the whitelist as it might have been changed
      _inject.LoadWhitelist      ( );
      break;

    case WM_SKIF_COVER:
      // A cover worker finished: the next frames swap its result in (SKIF_LibraryArtwork::ApplyWorkerResults)
      addAdditionalFrames += 3;
      break;

    case WM_SKIF_DRAGOVER:
      // Something is dragged over SKIF (or no longer is): the next frames show the grid view's drop highlight (or hide it)
      addAdditionalFrames += 3;
      break;

    case WM_SKIF_REFRESHCOVER:
    {
      addAdditionalFrames += 3;

      // A custom cover has been saved: reload it if it is the one shown. SaveGameCover: wParam = app ID, lParam = store and flags
      //   How it went is shown by the library tab (a notification needs an ImGui frame, which the window procedure is not in)
      SKIF_LibraryArtwork::Get ( ).OnCoverSaved ({ (app_record_s::Store)(lParam & 0xFFFF), (uint32_t)wParam },
                                                  (lParam & SKIF_RefreshCover_Notify)  != 0,
                                                  (lParam & SKIF_RefreshCover_Success) != 0);

      break;
    }

    case WM_SKIF_ICON:
      addAdditionalFrames += 3;
      break;

    case WM_SKIF_FILEDETECTION:
      // A file detection scan finished: the next frames show its result (e.g. in Properties)
      addAdditionalFrames += 3;
      break;

    case WM_SKIF_RUN_UPDATER:
      SKIF_Updater::GetInstance ( ).CheckForUpdates ( );
      break;

    case WM_SKIF_UPDATER:
      SKIF_Updater::GetInstance ( ).RefreshResults ( ); // Swap in the new results

      uFlags = (UpdateFlags)wParam;

      if (uFlags != UpdateFlags_Unknown)
      {
        // Only show the update prompt if we have a file downloaded and we either
        // forced it (switched channel) or it is not ignored nor an older version
        if ( (uFlags & UpdateFlags_Downloaded) == UpdateFlags_Downloaded &&
            ((uFlags & UpdateFlags_Forced)     == UpdateFlags_Forced     ||
            ((uFlags & UpdateFlags_Ignored)    != UpdateFlags_Ignored    &&
             (uFlags & UpdateFlags_Older)      != UpdateFlags_Older     )))
        {
          // If we use auto-update *experimental*
          // But only if we have servlets, so we don't auto-install ourselves in users' Downloads folder :)
          if (_registry.bAutoUpdate && _inject.bHasServlet)
          {
            SKIF_Shell_CreateNotifyToast (SKIF_NTOAST_UPDATE,
              W_("Blink and you'll miss it ;)"),
              // TRANSLATORS: Title of a notification (at most 63 characters)
              W_("An update is being installed..."));

            PLOG_INFO << "The app is performing an automatic update...";

            _registry.regKVAutoUpdateVersion.putData (SK_UTF8ToWideChar (SKIF_Updater::GetInstance ( ).GetResults ( ).version));

            bool startService   = (_Signal.Start         && NULL == SKIF_ImGui_hWnd) ||
                                  ((_inject.bCurrentState || _inject.runState == SKIF_InjectionContext::RunningState::Starting) && ! _inject.bAckInj);
            bool startMinimized = _Signal.Minimize && (                   // If we started minimized, and
                                               NULL == SKIF_ImGui_hWnd || // if ImGui window haven't been created yet, or
                           (SKIF_isTrayed || IsIconic (SKIF_ImGui_hWnd))  // we are currently minimized or trayed
            );

            std::wstring update = SK_FormatStringW (LR"(%ws\Version\%ws)", _path_cache.specialk_userdata, SKIF_Updater::GetInstance ( ).GetResults ( ).filename.c_str());
            std::wstring args   = SK_FormatStringW (LR"(/VerySilent /NoRestart /Shortcuts=false /StartService=%d /StartMinimized=%d /DIR="%ws")",
                                                                                                 startService,    startMinimized, _path_cache.specialk_install);

            if (_inject.bCurrentState)
              _inject._StartStopInject (true);

            SKIF_Updater::GetInstance ( ).RecordPendingInstall ( );

            SKIF_Util_OpenURI (update, SW_SHOWNORMAL, L"OPEN", args.c_str());
          }

          // Classic update procedure
          else {
            SKIF_Shell_CreateNotifyToast (SKIF_NTOAST_UPDATE,
              W_("Open the app to continue."),
              // TRANSLATORS: Title of a notification (at most 63 characters)
              W_("An update to Special K is available!"));

            PLOG_INFO << "An update is available!";

            UpdatePromptPopup = PopupState_Open;
          }
          addAdditionalFrames += 3;
        }

        else if ((uFlags & UpdateFlags_Failed) == UpdateFlags_Failed)
        {
          SKIF_Shell_CreateNotifyToast (SKIF_NTOAST_UPDATE,
            W_("The update will be retried later."),
            // TRANSLATORS: Title of a notification (at most 63 characters)
            W_("Update failed :("));
        }
      }
      break;

    case WM_SKIF_RESTORE:
      _inject.bTaskbarOverlayIcon = false;

      if (SKIF_ImGui_hWnd != NULL)
      {
        if (! SKIF_isTrayed && ! IsIconic (SKIF_ImGui_hWnd))
          RepositionSKIF            = true;

        if (SKIF_isTrayed)
        {   SKIF_isTrayed           = false;
          ShowWindow   (SKIF_ImGui_hWnd, SW_SHOW); // ShowWindowAsync
        }

        ShowWindow     (SKIF_ImGui_hWnd, SW_RESTORE); // ShowWindowAsync

        if (! UpdateWindow        (SKIF_ImGui_hWnd))
          PLOG_DEBUG << "UpdateWindow ( ) failed!";

        if (! SetForegroundWindow (SKIF_ImGui_hWnd))
          PLOG_DEBUG << "SetForegroundWindow ( ) failed!";

        if (! SetActiveWindow     (SKIF_ImGui_hWnd))
          PLOG_DEBUG << "SetActiveWindow ( ) failed: "  << SKIF_Util_GetErrorAsWStr ( );

        if (! BringWindowToTop    (SKIF_ImGui_hWnd))
          PLOG_DEBUG << "BringWindowToTop ( ) failed: " << SKIF_Util_GetErrorAsWStr ( );
      }
      break;

    // Custom refresh window messages
    case WM_SKIF_POWERMODE:
      break;
    case WM_SKIF_EVENT_SIGNAL:
        addAdditionalFrames += 3;

        if ((HWND)wParam != nullptr)
          hWndForegroundFocusOnExit = (HWND)wParam;
      break;

    case WM_TIMER:
      addAdditionalFrames += 3;
      switch (wParam)
      {
        case IDT_REFRESH_NOTIFY:
          KillTimer (SKIF_Notify_hWnd, IDT_REFRESH_NOTIFY);
          break;
        case IDT_REFRESH_TOOLTIP:
          // Do not redraw if SKIF is not being hovered by the mouse or a hover tip is not longer "active" any longer
          if (! SKIF_ImGui_IsMouseHovered ( ) || ! HoverTipActive)
          {
            msgDontRedraw = true;
            addAdditionalFrames -= 3; // Undo the 3 frames we added just above
          }

          KillTimer (SKIF_Notify_hWnd, IDT_REFRESH_TOOLTIP);
          break;
        // These are just dummy events to get SKIF to refresh for a couple of frames more periodically
        case cIDT_REFRESH_INJECTACK:
          //OutputDebugString(L"cIDT_REFRESH_INJECTACK\n");
          break;
        case cIDT_REFRESH_PENDING:
          //OutputDebugString(L"cIDT_REFRESH_PENDING\n");
          break;
        case  IDT_REFRESH_UPDATER:
          //OutputDebugString(L"IDT_REFRESH_UPDATER\n");
          break;
        // Unloads the grid view's thumbnails that went out of view. Frames only if any was (they release the textures)
        case cIDT_TIMER_THUMBNAILS:
          if (! SKIF_LibraryArtwork::Get ( ).OnThumbnailTimer ( ))
          {
            msgDontRedraw = true;
            addAdditionalFrames -= 3; // Undo the 3 frames we added just above
          }
          break;
        // The next frame of the hovered animated cover is due: the frames this gives draw it (and re-arm the timer)
        case cIDT_TIMER_COVERANIM:
          SKIF_LibraryArtwork::Get ( ).OnAnimatedCoverTimer ( );
          break;
      }
      break;

    case WM_SYSCOMMAND:

      /*
      if ((wParam & 0xfff0) == SC_KEYMENU)
      {
        // Disable ALT application menu
        if ( lParam == 0x00 ||
             lParam == 0x20 )
        {
          return true;
        }
      }

      else if ((wParam & 0xfff0) == SC_MOVE)
      {
        // Disables the native move modal loop of Windows and
        // use the RepositionSKIF approach to move the window
        // to the center of the display the cursor is on.
        PostMessage (hWnd, WM_SKIF_RESTORE, 0x0, 0x0);
      }
      */
      break;

    case WM_DESTROY:
      ::PostQuitMessage (0);
      break;
  }

  // Tell the main thread to render at least three more frames after we have processed the message
  if (SKIF_ImGui_hWnd != NULL && ! msgDontRedraw)
  {
    addAdditionalFrames += 3;
    //PostMessage (SKIF_ImGui_hWnd, WM_NULL, 0, 0);
  }

  return 0;

  //return
  //  ::DefWindowProc (hWnd, msg, wParam, lParam);
}

LRESULT
WINAPI
SKIF_Notify_WndProc (HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
  // This is the message procedure for the notification icon window that also handles custom SKIF messages

  static SKIF_RegistrySettings&   _registry  = SKIF_RegistrySettings  ::GetInstance ( );

  PLOG_VERBOSE_IF(_registry.isDevLogging()) << std::format("[0x{:<4x}] [{:5d}] [{:20s}]{:s}[0x{:x}, {:d}{:s}] [0x{:x}, {:d}]",
                  msg, // Hexadecimal
                  msg, // Decimal
                  SKIF_Util_GetWindowMessageAsStr (msg), // String
                    (hWnd == SKIF_Notify_hWnd ?  " [SKIF_Notify_hWnd] " : " "), // Is the message meant SKIF_Notify_hWnd ?
                  wParam, wParam,
            ((HWND)wParam == SKIF_Notify_hWnd ?  ", SKIF_Notify_hWnd"   : ""),  // Does wParam point to SKIF_Notify_hWnd ?
                  lParam, lParam);

  if (SKIF_WndProc (hWnd, msg, wParam, lParam))
    return true;

  switch (msg)
  {
    case WM_SKIF_NOTIFY_ICON:
      msgDontRedraw = true; // Don't redraw the main window when we're interacting with the notification icon
      switch (lParam)
      {
        case WM_LBUTTONDBLCLK:
        case WM_LBUTTONUP:
          PostMessage (SKIF_Notify_hWnd, WM_SKIF_RESTORE, 0x0, 0x0);
          return 0;
        case WM_RBUTTONUP:
        case WM_CONTEXTMENU:
          // Get current mouse position.
          POINT curPoint;
          GetCursorPos (&curPoint);

          // To display a context menu for a notification icon, the current window must be the foreground window
          // before the application calls TrackPopupMenu or TrackPopupMenuEx. Otherwise, the menu will not disappear
          // when the user clicks outside of the menu or the window that created the menu (if it is visible).
          SetForegroundWindow (hWnd);

          // TrackPopupMenu blocks the app until TrackPopupMenu returns
          TrackPopupMenu (
            hMenu,
            TPM_RIGHTBUTTON,
            curPoint.x,
            curPoint.y,
            0,
            hWnd,
            NULL
          );

          // However, when the current window is the foreground window, the second time this menu is displayed,
          // it appears and then immediately disappears. To correct this, you must force a task switch to the
          // application that called TrackPopupMenu. This is done by posting a benign message to the window or
          // thread, as shown in the following code sample:
          PostMessage (hWnd, WM_NULL, 0, 0);
          return 0;
        case NIN_BALLOONHIDE:
        case NIN_BALLOONSHOW:
        case NIN_BALLOONTIMEOUT:
        case NIN_BALLOONUSERCLICK:
        case NIN_POPUPCLOSE:
        case NIN_POPUPOPEN:
          break;
      }
      break;

    case WM_COMMAND:
      switch (LOWORD(wParam))
      {
        case SKIF_NOTIFY_START:
          //PostMessage (SKIF_hWnd, (_registry.bStopOnInjection) ? WM_SKIF_TEMPSTART : WM_SKIF_START, 0, 0);
          PostMessage (SKIF_Notify_hWnd, WM_SKIF_START, 0, 0);
          break;
        case SKIF_NOTIFY_STARTWITHSTOP:
          PostMessage (SKIF_Notify_hWnd, WM_SKIF_TEMPSTART, 0, 0);
          break;
        case SKIF_NOTIFY_STOP:
          PostMessage (SKIF_Notify_hWnd, WM_SKIF_STOP, 0, 0);
          break;
        case SKIF_NOTIFY_RUN_UPDATER:
          PostMessage (SKIF_Notify_hWnd, WM_SKIF_RUN_UPDATER, 0, 0);
          break;
        case SKIF_NOTIFY_EXIT:
          if (SKIF_ImGui_hWnd != NULL)
            PostMessage (SKIF_ImGui_hWnd, WM_CLOSE, 0, 0);
          break;
      }
      break;

    case WM_CREATE:
      SK_RunOnce (
        SHELL_TASKBAR_RESTART        = RegisterWindowMessage (TEXT ("TaskbarCreated"));
        SHELL_TASKBAR_BUTTON_CREATED = RegisterWindowMessage (TEXT ("TaskbarButtonCreated"));
      );
      break;

    default:
      // Taskbar was recreated (explorer.exe restarted),
      //   so we need to recreate the notification icon
      if (msg == SHELL_TASKBAR_RESTART && ! _Signal.PlugInPackage)
      {
        SKIF_Shell_DeleteNotifyIcon ( );
        SKIF_Shell_CreateNotifyIcon ( );
      }
      break;
  }
  return
    ::DefWindowProc (hWnd, msg, wParam, lParam);
}
