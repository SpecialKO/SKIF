
#include <tabs/hardware.h>

#include <utility/skif_imgui.h>
#include <fonts/fa_621.h>
#include <fonts/fa_621b.h>
#include <utility/sk_utility.h>
#include <utility/utility.h>
#include <filesystem>
#include <functional>

#include <dxgi.h>
#include <d3d11.h>
#include <d3dkmthk.h>
#include <TlHelp32.h>

#include <utility/fsutil.h>
#include <utility/registry.h>

// Last, as it defines short macros such as _ ( )
#include <utility/l10n.h>

// Global Vulkan layer object (incompatible, layers)
std::pair<bool, std::vector<VkLayer>> g_VkLayers = { false, { } };

void
VkLayer::Toggle (void)
{
  SHELLEXECUTEINFOW
    sexi              = { };
    sexi.cbSize       = sizeof (SHELLEXECUTEINFOW);
    sexi.lpVerb       = L"runas";
    sexi.lpFile       = L"cmd";
    sexi.lpParameters = regCmd.c_str();
    sexi.lpDirectory  = nullptr;
    sexi.nShow        = SW_SHOWNORMAL;
    sexi.fMask        = SEE_MASK_NOCLOSEPROCESS | // We need the PID of the process that gets started
                        SEE_MASK_NOASYNC        | // Never async since our own process needs to wait until the new process is done
                        SEE_MASK_NOZONECHECKS;    // No zone check needs to be performed

  ShellExecuteExW (&sexi);

  // Wait for the process to finish before continuing
  if (sexi.hInstApp  > (HINSTANCE)32 &&
      sexi.hProcess != NULL)
  {
    WaitForSingleObject (sexi.hProcess, INFINITE);
    CloseHandle (sexi.hProcess);
    isEnabled = ! isEnabled;
  }
}


struct Monitor_MPO_Support
{
  std::string                    Name;  // EDID names are limited to 13 characters, which is perfect for us
  UINT                           Index; // cloneGroupId -- doesn't really correspond to anything important for us...
  std::string                    DeviceNameGdi;
  std::string                    DevicePath;
  UINT                           MaxPlanes;
  UINT                           MaxRGBPlanes;
  UINT                           MaxYUVPlanes;
  float                          MaxStretchFactor;
  float                          MaxShrinkFactor;
  D3DKMT_MULTIPLANE_OVERLAY_CAPS OverlayCaps;
  std::string                    OverlayCapsAsString;
  LUID                           AdapterLuid = { }; // Changes when the display driver is restarted
  bool                           Supported = false; // Pure assumption by us based on various discoveries/experiences
};

enum DrvInstallState {
  NotInstalled,
  Installed,
  OtherDriverInstalled,
  ObsoleteInstalled
};

bool                              MPORegistryDisabled = false;
std::vector <Monitor_MPO_Support> Monitors;
DrvInstallState driverStatus        = NotInstalled,
                driverStatusPending = NotInstalled;

// The desktop window manager (DWM) of this session (0 = unknown)
static DWORD
SKIF_Hardware_GetDWMProcessId (void)
{
  DWORD dwSession = 0;
  if (! ProcessIdToSessionId (GetCurrentProcessId ( ), &dwSession))
    return 0;

  SK_AutoHandle hProcessSnap (CreateToolhelp32Snapshot (TH32CS_SNAPPROCESS, 0));
  if ((intptr_t)hProcessSnap.m_h <= 0) // == INVALID_HANDLE_VALUE)
    return 0;

  PROCESSENTRY32W pe32 = { };
  pe32.dwSize = sizeof (PROCESSENTRY32W);

  if (! Process32FirstW (hProcessSnap, &pe32))
    return 0;

  do
  {
    DWORD dwOther = 0;
    if (_wcsicmp (pe32.szExeFile, L"dwm.exe") == 0 && ProcessIdToSessionId (pe32.th32ProcessID, &dwOther) && dwOther == dwSession)
      return pe32.th32ProcessID;
  } while (Process32NextW (hProcessSnap, &pe32));

  return 0;
}

// The registry values that disable MPOs are only read when the display drivers (DisableOverlays) and DWM (OverlayTestMode) start,
//  so keep track of what was running when they were first changed without a restart.
static struct MPO_PendingRestart
{
  bool              active   = false;
  bool              disabled = false; // Before the change
  DWORD             dwmPid   = 0;
  std::vector<LUID> adapters;

  // Called right before a change
  void Start (void)
  {
    // What is running started with the state from before the first change
    if (active)
      return;

    disabled = SKIF_Util_IsMPOsDisabledInRegistry ( );
    dwmPid   = SKIF_Hardware_GetDWMProcessId      ( );
    adapters.clear ( );

    for (auto& monitor : Monitors)
      adapters.push_back (monitor.AdapterLuid);

    active = true;
  }

  // Forgets about changes that have been applied. Called after Monitors was refreshed.
  void Update (void)
  {
    if (! active)
      return;

    if (dwmPid != 0 && dwmPid == SKIF_Hardware_GetDWMProcessId ( ))
      return;

    for (auto& monitor : Monitors)
      for (auto& luid : adapters)
        if (luid.LowPart  == monitor.AdapterLuid.LowPart &&
            luid.HighPart == monitor.AdapterLuid.HighPart)
          return;

    active = false;
  }

  bool IsPending (void) const
  {
    return active && disabled != SKIF_Util_IsMPOsDisabledInRegistry ( );
  }
} MPOPendingRestart;

static bool MPOCheckedWithDisplaysOff = false;

// Check the MPO capabilities of the system
bool
GetMPOSupport (void)
{
  // D3DKMTGetMultiPlaneOverlayCaps (Windows 10+)
  using D3DKMTGetMultiPlaneOverlayCaps_pfn =
    NTSTATUS (WINAPI *)(D3DKMT_GET_MULTIPLANE_OVERLAY_CAPS*);

  static D3DKMTGetMultiPlaneOverlayCaps_pfn
    SKIF_D3DKMTGetMultiPlaneOverlayCaps =
        (D3DKMTGetMultiPlaneOverlayCaps_pfn)GetProcAddress (LoadLibraryEx (L"gdi32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32),
        "D3DKMTGetMultiPlaneOverlayCaps");

  // D3DKMTOpenAdapterFromLuid (Windows 8+)
  using D3DKMTOpenAdapterFromLuid_pfn =
    NTSTATUS (WINAPI *)(D3DKMT_OPENADAPTERFROMLUID*);

  static D3DKMTOpenAdapterFromLuid_pfn
    SKIF_D3DKMTOpenAdapterFromLuid =
        (D3DKMTOpenAdapterFromLuid_pfn)GetProcAddress (LoadLibraryEx (L"gdi32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32),
        "D3DKMTOpenAdapterFromLuid");

  if (SKIF_D3DKMTOpenAdapterFromLuid      == nullptr ||
      SKIF_D3DKMTGetMultiPlaneOverlayCaps == nullptr)
    return false;

  std::vector<DISPLAYCONFIG_PATH_INFO> pathArray;
  std::vector<DISPLAYCONFIG_MODE_INFO> modeArray;
  LONG result = ERROR_SUCCESS;

  Monitors.clear();

  do
  {
    // Determine how many path and mode structures to allocate
    UINT32 pathCount, modeCount;
    result = GetDisplayConfigBufferSizes (QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount);

    if (result != ERROR_SUCCESS)
    {
      PLOG_ERROR << "GetDisplayConfigBufferSizes failed: " << SKIF_Util_GetErrorAsWStr (result);
      return false;
    }

    // Allocate the path and mode arrays
    pathArray.resize(pathCount);
    modeArray.resize(modeCount);

    // Get all active paths and their modes
    result = QueryDisplayConfig ( QDC_ONLY_ACTIVE_PATHS, &pathCount, pathArray.data(),
                                                         &modeCount, modeArray.data(), nullptr);

    // The function may have returned fewer paths/modes than estimated
    pathArray.resize(pathCount);
    modeArray.resize(modeCount);

    // It's possible that between the call to GetDisplayConfigBufferSizes and QueryDisplayConfig
    // that the display state changed, so loop on the case of ERROR_INSUFFICIENT_BUFFER.
  } while (result == ERROR_INSUFFICIENT_BUFFER);

  if (result != ERROR_SUCCESS)
  {
    PLOG_ERROR << "QueryDisplayConfig failed: " << SKIF_Util_GetErrorAsWStr (result);
    return false;
  }

  // For each active path
  for (auto& path : pathArray)
  {
    // Find the target (monitor) friendly name
    DISPLAYCONFIG_TARGET_DEVICE_NAME targetName = {};
    targetName.header.adapterId            = path.targetInfo.adapterId;
    targetName.header.id                   = path.targetInfo.id;
    targetName.header.type                 = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
    targetName.header.size                 = sizeof (targetName);

    result = SKIF_Util_DisplayConfigGetDeviceInfo (&targetName.header);

    std::wstring monitorName = (targetName.flags.friendlyNameFromEdid ? targetName.monitorFriendlyDeviceName
                                                                      : CW_("display", "Unknown"));

    if (result != ERROR_SUCCESS)
    {
      PLOG_ERROR << "DisplayConfigGetDeviceInfo failed: " << SKIF_Util_GetErrorAsWStr (result);
      return false;
    }

    // Find the adapter device name
    DISPLAYCONFIG_ADAPTER_NAME adapterName = {};
    adapterName.header.adapterId           = path.targetInfo.adapterId;
    adapterName.header.type                = DISPLAYCONFIG_DEVICE_INFO_GET_ADAPTER_NAME;
    adapterName.header.size                = sizeof (adapterName);

    result = SKIF_Util_DisplayConfigGetDeviceInfo (&adapterName.header);

    if (result != ERROR_SUCCESS)
    {
      PLOG_ERROR << "DisplayConfigGetDeviceInfo failed: " << SKIF_Util_GetErrorAsWStr (result);
      return false;
    }

    // Find the source device name
    DISPLAYCONFIG_SOURCE_DEVICE_NAME sourceName = {};
    sourceName.header.adapterId            = path.sourceInfo.adapterId;
    sourceName.header.id                   = path.sourceInfo.id;
    sourceName.header.type                 = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
    sourceName.header.size                 = sizeof (sourceName);

    result = SKIF_Util_DisplayConfigGetDeviceInfo (&sourceName.header);

    if (result != ERROR_SUCCESS)
    {
      PLOG_ERROR << "DisplayConfigGetDeviceInfo failed: " << SKIF_Util_GetErrorAsWStr (result);
      return false;
    }

    //PLOG_VERBOSE << "Target: "       << path.targetInfo.id;

    // Open a handle to the adapter using its LUID
    D3DKMT_OPENADAPTERFROMLUID openAdapter = {};
    openAdapter.AdapterLuid = adapterName.header.adapterId;
    if (SKIF_D3DKMTOpenAdapterFromLuid (&openAdapter) == (NTSTATUS)0x00000000L) // STATUS_SUCCESS
    {
      D3DKMT_GET_MULTIPLANE_OVERLAY_CAPS caps = {};
      caps.hAdapter      = openAdapter.hAdapter;
      caps.VidPnSourceId = path.sourceInfo.id;

      if (SKIF_D3DKMTGetMultiPlaneOverlayCaps (&caps) == (NTSTATUS)0x00000000L) // STATUS_SUCCESS
      {
        PLOG_DEBUG << "MPO support detected for this display:"
                   << "\n+------------------+-------------------------------------+"
                   << "\n| Monitor Name     | " << monitorName
                   << "\n| Adapter Path     | " << adapterName.adapterDevicePath
                   << "\n| Source Name      | " <<  sourceName.viewGdiDeviceName
                   << "\n+------------------+-------------------------------------+"
                   << "\n| MPO MaxPlanes    | " << caps.MaxPlanes
                   << "\n| MPO MaxRGBPlanes | " << caps.MaxRGBPlanes // dxdiag only reports MaxPlanes
                   << "\n| MPO MaxYUVPlanes:| " << caps.MaxYUVPlanes
                   << "\n| MPO Stretch:     | " << caps.MaxStretchFactor << "x - " << caps.MaxShrinkFactor << "x"
                   << "\n+------------------+-------------------------------------+";

        Monitor_MPO_Support monitor;
        monitor.Name                = SK_WideCharToUTF8 (monitorName);
        monitor.Index               = path.sourceInfo.cloneGroupId;
        monitor.DevicePath          = SK_WideCharToUTF8 (adapterName.adapterDevicePath);
        monitor.DeviceNameGdi       = SK_WideCharToUTF8 (sourceName.viewGdiDeviceName);
        monitor.MaxPlanes           = caps.MaxPlanes;
        monitor.MaxRGBPlanes        = caps.MaxRGBPlanes;
        monitor.MaxYUVPlanes        = caps.MaxYUVPlanes;
        monitor.MaxStretchFactor    = caps.MaxStretchFactor;
        monitor.MaxShrinkFactor     = caps.MaxShrinkFactor;
        monitor.OverlayCaps         = caps.OverlayCaps;
        monitor.AdapterLuid         = openAdapter.AdapterLuid;
        monitor.OverlayCapsAsString = "";

        // This is pure assumption from us based on discoveries/experiences and this line in the MSFT docs:
        // "At least one plane must support shrinking and stretching, independent from other planes that might be enabled."
        //
        // 2026-09-13 Update: Disabled the stretch requirement as a Discord user had functioning non-stretched MPOs still,
        //  in a scenario where having an Valve Index connected on their AMD card resulted in 3 MPO planes w/o stretching.
        if (//monitor.MaxStretchFactor != monitor.MaxShrinkFactor &&
            monitor.MaxPlanes  > 1) // The RGB/YUV counts can be 1 despite working MPOs, see below
          monitor.Supported = true;

        /*
              UINT Rotation                        : 1;    // Full rotation
              UINT RotationWithoutIndependentFlip  : 1;    // Rotation, but without simultaneous IndependentFlip support
              UINT VerticalFlip                    : 1;    // Can flip the data vertically
              UINT HorizontalFlip                  : 1;    // Can flip the data horizontally
              UINT StretchRGB                      : 1;    // Supports stretching RGB formats
              UINT StretchYUV                      : 1;    // Supports stretching YUV formats
              UINT BilinearFilter                  : 1;    // Bilinear filtering
              UINT HighFilter                      : 1;    // Better than bilinear filtering
              UINT Shared                          : 1;    // MPO resources are shared across VidPnSources
              UINT Immediate                       : 1;    // Immediate flip support
              UINT Plane0ForVirtualModeOnly        : 1;    // Stretching plane 0 will also stretch the HW cursor and should only be used for virtual mode support
              UINT Version3DDISupport              : 1;    // Driver supports the 2.2 MPO DDIs
        */

        // The uppercase titles are those of dxdiag, which uses the same thresholds (from DXGI) for the RGB and YUV capabilities. The counts are not shown,
        //  as NVIDIA reports the overlays of all displays of the GPU combined (without desktop planes) for both, which can exceed the planes of a display.

        // See https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/dxgiddi/ne-dxgiddi-dxgi_ddi_multiplane_overlay_feature_caps

        if (monitor.MaxRGBPlanes > 1)
          // TRANSLATORS: The text in [brackets] is the name of the capability, as reported by dxdiag; keep it as it is
          monitor.OverlayCapsAsString += std::string (_("Supports planes containing RGB data. [RGB]")) + "\n";

        if (monitor.MaxYUVPlanes > 0)
          // TRANSLATORS: The text in [brackets] is the name of the capability, as reported by dxdiag; keep it as it is
          monitor.OverlayCapsAsString += std::string (_("Supports planes containing YUV data. [YUV]")) + "\n";

        // TRANSLATORS: The text in [brackets] is the name of the capability, as reported by dxdiag; keep it as it is
        if (monitor.OverlayCaps.Rotation)
          monitor.OverlayCapsAsString += std::string (_("Supports full rotation of the MPO plane with Independent Flip. [ROTATION]")) + "\n";

        if (monitor.OverlayCaps.RotationWithoutIndependentFlip)
          monitor.OverlayCapsAsString += std::string (_("Supports full rotation of the MPO plane, but without Independent Flip. [ROTATION_WITHOUT_INDEPENDENT_FLIP]")) + "\n";

        if (monitor.OverlayCaps.VerticalFlip)
          monitor.OverlayCapsAsString += std::string (_("Supports flipping the data vertically. [VERTICAL_FLIP]")) + "\n";

        if (monitor.OverlayCaps.HorizontalFlip)
          monitor.OverlayCapsAsString += std::string (_("Supports flipping the data horizontally. [HORIZONTAL_FLIP]")) + "\n";

        if (monitor.OverlayCaps.StretchRGB && monitor.MaxRGBPlanes > 1)
          monitor.OverlayCapsAsString += std::string (_("Supports stretching any plane containing RGB data. [STRETCH_RGB]")) + "\n";

        if (monitor.OverlayCaps.StretchYUV && monitor.MaxYUVPlanes > 0)
          monitor.OverlayCapsAsString += std::string (_("Supports stretching any plane containing YUV data. [STRETCH_YUV]")) + "\n";

        if (monitor.OverlayCaps.BilinearFilter)
          monitor.OverlayCapsAsString += std::string (_("Supports bilinear filtering. [BILINEAR]")) + "\n";

        if (monitor.OverlayCaps.HighFilter)
          monitor.OverlayCapsAsString += std::string (_("Supports better than bilinear filtering. [HIGH_FILTER]")) + "\n";

        if (monitor.OverlayCaps.Shared)
          monitor.OverlayCapsAsString += std::string (_("MPO resources are shared across video present network (VidPN) sources. [SHARED]")) + "\n";

        if (monitor.OverlayCaps.Immediate)
          monitor.OverlayCapsAsString += std::string (_("Supports immediate flips (allows tearing) of the MPO plane. [IMMEDIATE]")) + "\n";
        // When TRUE, the HW supports immediate flips of the MPO plane.
        // If the flip contains changes that cannot be performed as an immediate flip,
        //  the driver can promote the flip to a VSYNC flip using the new HSync completion infrastructure.

        if (monitor.OverlayCaps.Plane0ForVirtualModeOnly)
          monitor.OverlayCapsAsString += std::string (_("Will always apply the stretch factor of plane 0 to the hardware cursor as well as the plane. [PLANE0_FOR_VIRTUAL_MODE_ONLY]")) + "\n";
        // When TRUE, the hardware will always apply the stretch factor of plane 0 to the hardware cursor as well as the plane.
        //  This implies that stretching/shrinking of plane 0 should only occur when plane 0 is the desktop plane and when the
        //   stretching/shrinking is used for virtual mode support.

        // Monitor supports the new DDIs, though we have no idea how to further query that kind of support yet...
        //if (monitor.OverlayCaps.Version3DDISupport)
        //  monitor.OverlayCapsAsString += "Driver supports the WDDM 2.2 MPO (multi-plane overlay) DDIs.";

        Monitors.emplace_back (monitor);
      }
    }
  }

  return true;
}

// Check if the SK_WinRing0 driver service is installed or not
std::wstring
GetDrvInstallState (DrvInstallState& ptrStatus, std::wstring svcName = L"SK_WinRing0")
{
  static SKIF_CommonPathsCache& _path_cache = SKIF_CommonPathsCache::GetInstance ( );

  std::wstring       binaryPath = L"";
  SC_HANDLE        schSCManager = NULL,
                    svcWinRing0 = NULL;
  LPQUERY_SERVICE_CONFIG   lpsc = {  };
  DWORD                    dwBytesNeeded,
                            cbBufSize {};

  // Reset the current status to not installed.
  ptrStatus = NotInstalled;

  // Retrieve the install folder.
  static std::wstring dirNameInstall  = std::filesystem::path (_path_cache.specialk_install ).filename();
  static std::wstring dirNameUserdata = std::filesystem::path (_path_cache.specialk_userdata).filename();

  // Need a try-catch block as this can apparently crash due to some currently unknown reason
  try {
    // Get a handle to the SCM database.
    schSCManager =
      OpenSCManager (
        nullptr,             // local computer
        nullptr,             // servicesActive database
        STANDARD_RIGHTS_READ // enumerate services
      );

    if (nullptr != schSCManager)
    {
      // Get a handle to the service.
      svcWinRing0 =
        OpenService (
          schSCManager,        // SCM database
          svcName.c_str(),     // name of service - Old: WinRing0_1_2_0, New: SK_WinRing0
          SERVICE_QUERY_CONFIG // query config
        );

      if (nullptr != svcWinRing0)
      {
        // Attempt to get the configuration information to get an idea of what buffer size is required.
        if (! QueryServiceConfig (
                svcWinRing0,
                  nullptr, 0,
                    &dwBytesNeeded )
            )
        {
          if (ERROR_INSUFFICIENT_BUFFER == GetLastError ( ))
          {
            cbBufSize = dwBytesNeeded;
            lpsc      = (LPQUERY_SERVICE_CONFIG)LocalAlloc (LMEM_FIXED, cbBufSize);

            // Get the configuration information with the necessary buffer size.
            if (lpsc != nullptr &&
                  QueryServiceConfig (
                    svcWinRing0,
                      lpsc, cbBufSize,
                        &dwBytesNeeded )
                )
            {
              // Store the binary path of the installed driver.
              binaryPath = std::wstring (lpsc->lpBinaryPathName);
              binaryPath = binaryPath.substr(4); // Strip \??\\

              PLOG_VERBOSE << "Driver " << svcName << " supposedly installed at : " << binaryPath;

              if (svcName == L"SK_WinRing0" &&
                  PathFileExists (binaryPath.c_str()))
              {
                ptrStatus = Installed; // File exists, so driver is installed
                PLOG_INFO << "Found driver " << svcName << " installed at : " << binaryPath;
              }

              // Method used to detect the old copy
              else {
                PLOG_VERBOSE << "dirNameInstall:  " << dirNameInstall;
                PLOG_VERBOSE << "dirNameUserdata: " << dirNameUserdata;

                // Check if the installed driver exists, and it's in SK's folder
                if (PathFileExists      (binaryPath.c_str()) &&
                  (std::wstring::npos != binaryPath.find (dirNameInstall ) ||
                   std::wstring::npos != binaryPath.find (dirNameUserdata)))
                {
                  ptrStatus = ObsoleteInstalled; // File exists, so obsolete driver is installed
                  PLOG_INFO << "Found obsolete driver " << svcName << " installed at : " << binaryPath;
                }
              }
            }
            else {
              PLOG_ERROR << "QueryServiceConfig failed with exception: " << SKIF_Util_GetErrorAsWStr ( );
            }

            LocalFree (lpsc);
          }
          else {
            PLOG_WARNING << "Unexpected behaviour occurred: " << SKIF_Util_GetErrorAsWStr ( );
          }
        }
        else {
          PLOG_WARNING << "Unexpected behaviour occurred: " << SKIF_Util_GetErrorAsWStr();
        }

        CloseServiceHandle (svcWinRing0);
      }
      else if (ERROR_SERVICE_DOES_NOT_EXIST == GetLastError ( ))
      {
        //PLOG_INFO << "SK_WinRing0 has not been installed.";

        static bool checkObsoleteOnce = true;
        // Check if WinRing0_1_2_0 have been installed, but only on the very first check
        if (checkObsoleteOnce && svcName == L"SK_WinRing0")
        {
          checkObsoleteOnce = false;
          GetDrvInstallState (ptrStatus, L"WinRing0_1_2_0");
        }
      }
      else {
        PLOG_ERROR << "OpenService failed with exception: " << SKIF_Util_GetErrorAsWStr ( );
      }

      CloseServiceHandle (schSCManager);
    }
    else {
      PLOG_ERROR << "OpenSCManager failed with exception: " << SKIF_Util_GetErrorAsWStr ( );
    }
  }

  catch (const std::exception&)
  {
    PLOG_ERROR << "Unexpected exception was thrown!";
  }

  return binaryPath;
};

// Unwinder on the topic of Vulkan layer compatibility issues:
// Ironically, true reason of 99% of compatibility issues with third-party implicit layers are on LunarG.
// Their sample Vulkan layer code, which virtually everyone used as a template to create own layers,
//   had a bug with Vulkan instance handle leak. So it was and it is echoed in any layer based on that
//     source code. I nailed it down myself in my layer when debugging compatibility issues with DXVK.
//
// Version 7.3.0 (published on 28.02.2021)
// - Fixed Vulkan device and instance handle leak in Vulkan bootstrap layer

void
SKIF_Hardware_RefreshVulkanLayers (void)
{
  static SKIF_RegistrySettings&   _registry = SKIF_RegistrySettings  ::GetInstance ( );

  //   humanFriendlyName,         valuePattern,                knownCompatibilityIssue
  static const std::tuple<std::string, std::wstring, bool> VkLayerKnownDatabase[] = {
    { "Epic Online Services", LR"(EOSOverlayVkLayer)"        , false },
    { "FPS Monitor",          LR"(fpsmonvk)"                 , false },
    { "GOG Galaxy",           LR"(galaxy_overlay_vklayer)"   , false },
    { "Mirillis Action!",     LR"(MirillisActionVulkanLayer)", true  },
    { "OBS Studio",           LR"(obs-vulkan)"               , true  },
    { "ReShade",              LR"(ReShade)"                  , true  },
    { "RTSS",                 LR"(RTSSVkLayer)"              , false }, // The RTSS layer does not seem to do anything when the app is not running, and we cover that elsewhere.
    { "Steam Fossilize",      LR"(SteamFossilizeVulkanLayer)", false },
    { "Steam Overlay",        LR"(SteamOverlayVulkanLayer)"  , false },
  };

  static SKIF_RegistryWatch watchers[] = {
    { HKEY_LOCAL_MACHINE, LR"(SOFTWARE\Khronos\Vulkan)", L"SKIF_HKLM_Vulkan",   TRUE, REG_NOTIFY_CHANGE_LAST_SET, UITab_None, false }
   ,{ HKEY_CURRENT_USER,  LR"(SOFTWARE\Khronos\Vulkan)", L"SKIF_HKCU_Vulkan",   TRUE, REG_NOTIFY_CHANGE_LAST_SET, UITab_None, false }
#ifdef _WIN64
   ,{ HKEY_LOCAL_MACHINE, LR"(SOFTWARE\Khronos\Vulkan)", L"SKIF_HKLM32_Vulkan", TRUE, REG_NOTIFY_CHANGE_LAST_SET, UITab_None, true  }
   ,{ HKEY_CURRENT_USER,  LR"(SOFTWARE\Khronos\Vulkan)", L"SKIF_HKCU32_Vulkan", TRUE, REG_NOTIFY_CHANGE_LAST_SET, UITab_None, true  }
#endif
  };

  static bool update = true; // First run

  // Check if any changes have been made to the registry
  for (auto& watcher : watchers)
    if (watcher.isSignaled())
      update = true;

  if (update)
  {
    update = false;
    g_VkLayers.first = false;

    for (auto& l : g_VkLayers.second)
    {
      l.isEnabled = false;
      l.Matches.clear();
    }

    static const HKEY regHives[] = {
      HKEY_LOCAL_MACHINE,
      HKEY_CURRENT_USER,
    };

    // It is questionable if we even need to check explicit layers...
    static const std::pair<VkLayerType, std::wstring> regKeys[] = {
      { VkLayerType_Implicit, LR"(ImplicitLayers)" }
     ,{ VkLayerType_Explicit, LR"(ExplicitLayers)" }
    };

    // Detect Vulkan layers through the registry
    for (auto& watcher : watchers)
    {
      for (auto& pKey : regKeys)
      {
        HKEY hKey;

        if (RegOpenKeyExW (watcher.getKey ( ), pKey.second.c_str(), 0, KEY_READ, &hKey) == ERROR_SUCCESS) // Worth using KEY_WOW64_64KEY ?
        {
          DWORD dwIndex           = 0, // A variable that receives the number of values that are associated with the key.
                dwResult          = 0,
                dwMaxValueNameLen = 0, // A pointer to a variable that receives the size of the key's longest value name, in Unicode characters. The size does not include the terminating null character.
                dwMaxValueLen     = 0; // A pointer to a variable that receives the size of the longest data component among the key's values, in bytes.

          if (RegQueryInfoKeyW (hKey, NULL, NULL, NULL, NULL, NULL, NULL, &dwIndex, &dwMaxValueNameLen, &dwMaxValueLen, NULL, NULL) == ERROR_SUCCESS)
          {
            while (dwIndex > 0)
            {
              dwIndex--;

              DWORD dwValueNameLen =
                    (dwMaxValueNameLen + 2);

              std::unique_ptr <wchar_t []> pValue =
                std::make_unique <wchar_t []> (sizeof (wchar_t) * dwValueNameLen);

              DWORD dwValueLen =
                    (dwMaxValueLen);

              LPBYTE pData = (LPBYTE)malloc(dwValueLen);
              memcpy(pData, &dwValueLen, sizeof(DWORD));

              DWORD dwType = REG_NONE;

              dwResult = RegEnumValueW (hKey, dwIndex, (wchar_t *) pValue.get(), &dwValueNameLen, NULL, &dwType, pData, &dwValueLen);

              if (dwResult == ERROR_NO_MORE_ITEMS)
                break;

              if (dwResult == ERROR_SUCCESS && dwType == REG_DWORD)
              {
                VkLayer* ptr = nullptr;

                // Do we already have one of the same type (implicit/explicit) ?
                for (auto& l : g_VkLayers.second)
                {
                  if (l.Type == pKey.first && StrStrIW (pValue.get(), l.Pattern.c_str()) != NULL)
                  {
                    ptr = &l;
                  }
                }

                // Create a new entry if we do not
                if (ptr == nullptr)
                {
                  VkLayer new_layer = {
                    .Name = SK_WideCharToUTF8 (pValue.get()),
                    .Type = pKey.first
                  };

                  for (auto& knownLayer : VkLayerKnownDatabase)
                  {
                    if (StrStrIW (pValue.get(), std::get<std::wstring>(knownLayer).c_str()) != NULL)
                    {
                      new_layer.Name           = std::get<std::string>(knownLayer);
                      new_layer.Pattern        = std::get<std::wstring>(knownLayer);
                      new_layer.isIncompatible = std::get<bool>(knownLayer);
                    }
                  }

                  g_VkLayers.second.push_back (std::move(new_layer));
                  ptr = &g_VkLayers.second.back();
                }

                VkLayer::reg item;

                item.Key   = ((watcher.getRootKey ( ) == HKEY_LOCAL_MACHINE) ? LR"(HKLM\)" : LR"(HKCU\)") + watcher.getSubKey ( ) + LR"(\)" + pKey.second;
                item.Value = pValue.get();
                item.Data  = *((DWORD*)pData);
                item.WOW6432Node = watcher.isWOW6432Key ( );

                if (ptr->isIncompatible)
                  g_VkLayers.first = true;

                ptr->Matches.push_back (std::move(item));
              }

              free(pData);
            }
          }

          RegCloseKey (hKey);
        }
      }
    }

    // Prep the UI / command components
    for (auto& l : g_VkLayers.second)
    {
      if (l.Matches.empty())
        continue;

      for (auto& item : l.Matches)
        if (! item.Value.empty() && item.Data == 0)
          l.isEnabled = true;

      l.regCmd      = LR"(/c )";
      l.uiWarnLabel = (" " + l.Name + ((l.isEnabled) ? "  " ICON_FA_TRIANGLE_EXCLAMATION : ""));
      l.uiHoverTip  = "";
      l.uiHoverTxt  = "";

      for (auto& item : l.Matches)
      {
        if (! item.Value.empty())
        {
          l.regCmd += SK_FormatStringW (LR"(%ws add "%ws" /v "%ws" /t REG_DWORD /d %i /f %ws)",
              ((l.regCmd.length() <= 3) ? L"reg" : L" & reg"),
                item.Key.c_str(),
                item.Value.c_str(),
              ((l.isEnabled) ? 1 : 0),
              ((item.WOW6432Node) ? LR"(/reg:32)" : LR"(/reg:64)")
          );

          if (l.uiHoverTip.empty())
            l.uiHoverTip  =         SK_WideCharToUTF8 (item.Value);
          else
            l.uiHoverTip += "\n"  + SK_WideCharToUTF8 (item.Value);

          if (l.uiHoverTxt.empty())
            l.uiHoverTxt = SK_FormatString (R"(cmd /c reg add "%s"...)", SK_WideCharToUTF8 (item.Key).c_str());
        }
      }
    }
  }
}

void
SKIF_UI_Tab_DrawHardware (void)
{
  static SKIF_CommonPathsCache& _path_cache = SKIF_CommonPathsCache::GetInstance ( );
  static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( );

  static std::wstring
            driverBinaryPath    = L"",
            SKIFdrvFolder = (_registry.wsSKIFdrvLocation.length() > 0)
                           ? _registry.wsSKIFdrvLocation
                           : SK_FormatStringW (LR"(%ws\Drivers\WinRing0\)", _path_cache.specialk_install), // fallback
            SKIFdrv       = SKIFdrvFolder + L"\\SKIFdrv.exe",
            SYSdrv        = SKIFdrvFolder + L"\\WinRing0x64.sys";

  static SKIF_DirectoryWatch SKIF_DriverWatch;
  static bool HDRSupported = false;

  static DWORD dwTriggerNewRefresh = 0; // Set when to trigger a new refresh (0 = DISABLED)
  static const std::wstring valvePlugPath = SK_FormatStringW (LR"(%ws\XInput1_4.dll)", _path_cache.steam_install);
  static       bool         valvePlug     = false;

  float columnWidth = 0.5f * ImGui::GetContentRegionAvail().x; // Needs to be before the SKIF_ImGui_Columns() call
  bool enableColums = (ImGui::GetContentRegionAvail().x / SKIF_ImGui_GlobalDPIScale >= 750.f);

  // Driver is supposedly getting a new state -- check if its time for an
  //  update on each frame until driverStatus matches driverStatusPending
  if (driverStatusPending != driverStatus)
  {
    static DWORD dwLastDrvRefresh = 0;

    // Refresh once every 500 ms
    if (dwLastDrvRefresh < SKIF_Util_timeGetTime() && (!ImGui::IsAnyMouseDown() || !SKIF_ImGui_IsFocused()))
    {
      dwLastDrvRefresh = SKIF_Util_timeGetTime() + 500;
      driverBinaryPath = GetDrvInstallState (driverStatus);
    }
  }

  // Windows does not report any support for displays that are turned off, so check again once they are on
  if (MPOCheckedWithDisplaysOff && ! SKIF_DisplaysOff && dwTriggerNewRefresh == 0)
    dwTriggerNewRefresh = SKIF_Util_timeGetTime ( ) + 1000;

  // Check every now and then whether the display drivers and DWM have been restarted
  static DWORD dwLastRestartCheck = 0;
  if (MPOPendingRestart.active && dwLastRestartCheck + 2000 < SKIF_Util_timeGetTime ( ) && dwTriggerNewRefresh == 0)
  {
    dwLastRestartCheck  = SKIF_Util_timeGetTime ( );
    dwTriggerNewRefresh = dwLastRestartCheck;
  }

  // Refresh things when visiting from another tab or when forced
  if (SKIF_Tab_Selected != UITab_Hardware                         ||
      RefreshHardwareTab                                          ||
      SKIF_DriverWatch.isSignaled (SKIFdrvFolder, UITab_Hardware) ||
      dwTriggerNewRefresh != 0 && dwTriggerNewRefresh < SKIF_Util_timeGetTime ( )    )
  {
    MPOCheckedWithDisplaysOff = SKIF_DisplaysOff;
    GetMPOSupport         (    );
    SKIF_Util_IsMPOsDisabledInRegistry (true);
    MPOPendingRestart.Update ( );
    driverBinaryPath    = GetDrvInstallState (driverStatus);
    driverStatusPending =                     driverStatus;
    RefreshHardwareTab  = false;
    dwTriggerNewRefresh = 0;
    valvePlug = (SKIF_Util_GetProductName (valvePlugPath.c_str()).find(L"Valve Plug") != std::wstring::npos);

    if (valvePlug && _registry.regKVValvePlug.hasData())
      _registry.iValvePlug = _registry.regKVValvePlug.getData();
  }

  SKIF_Hardware_RefreshVulkanLayers ( );

  SKIF_Tab_Selected = UITab_Hardware;
  if (SKIF_Tab_ChangeTo == UITab_Hardware)
      SKIF_Tab_ChangeTo  = UITab_None;

#pragma region Section: Top / General
#if 0
  ImGui::PushStyleColor   (
    ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_SKIF_TextBase)
                            );

  SKIF_ImGui_Spacing      ( );

  if (enableColums)
  {
    SKIF_ImGui_Columns    (2, "SKIF_COLUMN_HARDWARE_GENERAL", true);
    ImGui::SetColumnWidth (0, columnWidth); //SKIF_vecCurrentMode.x / 2.0f) // 480.0f * SKIF_ImGui_GlobalDPIScale
  }
  else {
    // This is needed to reproduce the same padding on the left side as when using columns
    ImGui::SetCursorPosX (ImGui::GetCursorPosX ( ) + ImGui::GetStyle().FramePadding.x);
    ImGui::BeginGroup    ( );
  }

  // < Insert stuff here >
  ImGui::Text            ("Special K includes some advanced hardware features which can be...");

  if (enableColums)
  {
    ImGui::NextColumn    ( );
    ImGui::TreePush        ("RightColumnSectionTop");
  }
  else {
    ImGui::Spacing       ( );
    ImGui::Spacing       ( );
  }

  // New column

  // < Insert stuff here >
  ImGui::Text("Use this to manipualte hardware thitaihta...");

  if (enableColums)
  {
    ImGui::TreePop       ( );
    ImGui::Columns       (1);
  }
  else
    ImGui::EndGroup      ( );

  ImGui::PopStyleColor();
#endif
#pragma endregion

  ImGui::Spacing ();
  ImGui::Spacing ();

#pragma region Section: SwapChain Presentation Monitor
  if (ImGui::CollapsingHeader (L_("SwapChain Presentation Monitor###SKIF_HardwareHeader-1"), ImGuiTreeNodeFlags_DefaultOpen))
  {
    ImGui::PushStyleColor (
      ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_SKIF_TextBase)
                            );

    SKIF_ImGui_Spacing      ( );

    // PresentMon prerequisites
    ImGui::BeginGroup  ();

    if (enableColums)
    {
      SKIF_ImGui_Columns    (2, "SKIF_COLUMN_HARDWARE_SWAPCHAIN", true);
      ImGui::SetColumnWidth (0, columnWidth);
    }
    else {
      // This is needed to reproduce the same padding on the left side as when using columns
      ImGui::SetCursorPosX (ImGui::GetCursorPosX ( ) + ImGui::GetStyle().FramePadding.x);
      ImGui::BeginGroup    ( );
    }

    SKIF_ImGui_TextColoredWrapped (
      ImGui::GetStyleColorVec4(ImGuiCol_SKIF_TextCaption),
                        _("Tell at a glance whether:"));

    ImGui::BeginGroup  ();
    ImGui::Spacing     ();
    ImGui::SameLine    ();
    ImGui::TextColored (ImGui::GetStyleColorVec4(ImGuiCol_SKIF_Info), ICON_FA_UP_RIGHT_FROM_SQUARE);
    ImGui::SameLine    ();
    ImGui::TextWrapped ("%s", _("DirectFlip has engaged, bypassing desktop composition (DWM)."));
    ImGui::EndGroup    ();

    // TRANSLATORS: The presentation modes in quotes ('Hardware: Independent Flip', ...) are shown like that by Special K; keep them as they are
    SKIF_ImGui_SetHoverTip        (_("Appears as 'Hardware: Independent Flip' or 'Hardware Composed: Independent Flip'."));

    // TRANSLATORS: The presentation modes in quotes ('Hardware: Independent Flip', ...) are shown like that by Special K; keep them as they are
    SKIF_ImGui_SetHoverTip        (_("DirectFlip appears as 'Hardware: Independent Flip' or 'Hardware Composed: Independent Flip'.\n"
                                   "Lack of it appears as 'Composed: Flip'."));
    SKIF_ImGui_SetMouseCursorHand ();
    SKIF_ImGui_SetHoverText       ("https://wiki.special-k.info/en/SwapChain#fse-fso-independent-flip-etc-sorry-but-what");

    if (ImGui::IsItemClicked      ())
      SKIF_Util_OpenURI           (L"https://wiki.special-k.info/en/SwapChain#fse-fso-independent-flip-etc-sorry-but-what");

    ImGui::BeginGroup  ();
    ImGui::Spacing     ();
    ImGui::SameLine    ();
    ImGui::TextColored (ImGui::GetStyleColorVec4(ImGuiCol_SKIF_Info), ICON_FA_UP_RIGHT_FROM_SQUARE);
    ImGui::SameLine    ();
    ImGui::TextWrapped ("%s", _("Legacy Exclusive Fullscreen (FSE) mode is being used or if Fullscreen Optimizations (FSO) overrides it."));
    ImGui::EndGroup    ();

    // TRANSLATORS: The presentation modes in quotes ('Hardware: Independent Flip', ...) are shown like that by Special K; keep them as they are
    SKIF_ImGui_SetHoverTip        (_("FSE appears as 'Hardware: Legacy Flip' or 'Hardware: Legacy Copy to front buffer'.\n"
                                   "FSO appears as 'Hardware: Independent Flip' or 'Hardware Composed: Independent Flip'."));
    SKIF_ImGui_SetMouseCursorHand ();
    SKIF_ImGui_SetHoverText       ("https://www.pcgamingwiki.com/wiki/Windows#Fullscreen_optimizations");

    if (ImGui::IsItemClicked      ())
      SKIF_Util_OpenURI           (L"https://www.pcgamingwiki.com/wiki/Windows#Fullscreen_optimizations");

    ImGui::BeginGroup  ();
    ImGui::Spacing     ();
    ImGui::SameLine    ();
    ImGui::TextColored (ImGui::GetStyleColorVec4(ImGuiCol_SKIF_Info), ICON_FA_LIGHTBULB);
    ImGui::SameLine    ();
    ImGui::TextWrapped ("%s", _("The game is running in a suboptimal presentation mode."));
    ImGui::EndGroup    ();

    // TRANSLATORS: The presentation modes in quotes ('Hardware: Independent Flip', ...) are shown like that by Special K; keep them as they are
    SKIF_ImGui_SetHoverTip        (_("Appears as 'Composed: Flip', 'Composed: Composition Atlas',\n"
                                   "'Composed: Copy with GPU GDI', or 'Composed: Copy with CPU GDI'."));

    ImGui::Spacing();
    ImGui::Spacing();

    SKIF_ImGui_TextColoredWrapped (
      ImGui::GetStyleColorVec4(ImGuiCol_SKIF_TextCaption),
                        _("Requirement:"));

    static BOOL  pfuAccessToken = FALSE;
    static BYTE  pfuSID[SECURITY_MAX_SID_SIZE];
    static BYTE  intSID[SECURITY_MAX_SID_SIZE];
    static DWORD pfuSize = sizeof(pfuSID);
    static DWORD intSize = sizeof(intSID);

    SK_RunOnce (CreateWellKnownSid   (WELL_KNOWN_SID_TYPE::WinBuiltinPerfLoggingUsersSid, NULL, &pfuSID, &pfuSize));
    SK_RunOnce (CreateWellKnownSid   (WELL_KNOWN_SID_TYPE::WinInteractiveSid,             NULL, &intSID, &intSize));
    SK_RunOnce (CheckTokenMembership (NULL, &pfuSID, &pfuAccessToken));

    enum pfuPermissions {
      Missing,
      Granted,
      Pending
    } static pfuState = (pfuAccessToken) ? Granted : Missing;

    ImGui::BeginGroup  ();
    ImGui::Spacing     ();
    ImGui::SameLine    ();
    ImGui::TextColored (ImGui::GetStyleColorVec4(ImGuiCol_SKIF_Info), (const char *)u8"\u2022 ");
    ImGui::SameLine    ();
    // TRANSLATORS: 'Performance Log Users' is a group in Windows; use its name in the Windows of your language
    ImGui::TextWrapped ("%s", _("Granted 'Performance Log Users' permission?"));
    ImGui::SameLine    ();
    if      (pfuState == Granted)
      ImGui::TextColored (ImGui::GetStyleColorVec4(ImGuiCol_SKIF_Success), "%s", _("Yes"));
    else if (pfuState == Missing)
      ImGui::TextColored (ImGui::GetStyleColorVec4(ImGuiCol_SKIF_Info),    "%s", _("No"));
    else // (pfuState == Pending)
      ImGui::TextColored (ImGui::GetStyleColorVec4(ImGuiCol_SKIF_Info),    "%s", _("Restart required")); //"Yes, but a sign out from Windows is needed to allow the changes to take effect.");
    ImGui::EndGroup    ();

    ImGui::Spacing  ();
    ImGui::Spacing  ();

    // Disable button for granted + pending states
    if (pfuState != Missing)
      SKIF_ImGui_PushDisableState ( );

    const char* btnPfuLabel = (pfuState == Granted) ? LI_(ICON_FA_CHECK,              "Permissions granted!") // Granted
                                                    : (pfuState == Missing) ? LI_(ICON_FA_USER_SHIELD,        "Grant permissions")    // Missing
                                                                            : LI_(ICON_FA_RIGHT_FROM_BRACKET, "Sign out to apply");   // Pending

    // At least as wide as before, wider if the translation needs it
    if ( ImGui::ButtonEx ( btnPfuLabel, ImVec2( std::max (200 * SKIF_ImGui_GlobalDPIScale, ImGui::CalcTextSize (btnPfuLabel, NULL, true).x + 2 * ImGui::GetStyle ( ).FramePadding.x),
                                                         25 * SKIF_ImGui_GlobalDPIScale)))
    {
      std::wstring exeArgs;

      TCHAR pfuName        [MAX_PATH + 2] = { },
            intName        [MAX_PATH + 2] = { };
      DWORD pfuNameLength = MAX_PATH,
            intNameLength = MAX_PATH;

      // Unused variables
      SID_NAME_USE pfuSnu, intSnu;
      TCHAR pfuDomainName        [MAX_PATH + 2] = { },
            intDomainName        [MAX_PATH + 2] = { };
      DWORD pfuDomainNameLength = MAX_PATH,
            intDomainNameLength = MAX_PATH;

      // For Windows 10+ we rely on modern PowerShell cmdlets as this
      //   is the easiest way of handling non-English localizations
      if (SKIF_Util_IsWindows10OrGreater ( ))
      {
        // S-1-5-32-559 == Group : Performance Log Users
        // S-1-5-4      == User  : NT AUTHORITY\INTERACTIVE
        if (ShellExecuteW (nullptr, L"runas", L"powershell.exe", LR"(-NoProfile -NonInteractive -WindowStyle Hidden -Command "Add-LocalGroupMember -SID 'S-1-5-32-559' -Member 'S-1-5-4'")", nullptr, SW_SHOWNORMAL) > (HINSTANCE)32)
          pfuState = Pending;
      }

      // On older versions we need to rely on 'net', but we also need to retrieve the local names first
      //   as non-English languages has localized user and group names...
      else if (LookupAccountSid (NULL, pfuSID, pfuName, &pfuNameLength, pfuDomainName, &pfuDomainNameLength, &pfuSnu) &&
               LookupAccountSid (NULL, intSID, intName, &intNameLength, intDomainName, &intDomainNameLength, &intSnu))
      {
        exeArgs = LR"(localgroup ")" + std::wstring(pfuName) + LR"(" ")" + std::wstring(intName) + LR"(" /add)";

        // Note that this can still fail apparently, as 'net' might be unable to handle some non-Latin characters properly (e.g. Russian localized names)
        if (ShellExecuteW (nullptr, L"runas", L"net", exeArgs.c_str(), nullptr, SW_SHOWNORMAL) > (HINSTANCE)32)
          pfuState = Pending;
      }
    }

    // Disable button for granted + pending states
    else if (pfuState != Missing)
      SKIF_ImGui_PopDisableState  ( );

    else
    {
      SKIF_ImGui_SetHoverTip (_("Administrative privileges are required on the system to toggle this."));
    }

    if (enableColums)
    {
      ImGui::NextColumn ( );
      ImGui::TreePush   ("RightColumnSectionSwapChain");
    }
    else {
      ImGui::Spacing    ( );
      ImGui::Spacing    ( );
    }

    ImGui::TextColored (ImGui::GetStyleColorVec4(ImGuiCol_SKIF_Success), ICON_FA_THUMBS_UP);
    ImGui::SameLine    ( );
    SKIF_ImGui_TextColoredWrapped (ImGui::GetStyleColorVec4(ImGuiCol_SKIF_Success), _("Minimal latency:"));

    ImGui::TreePush    ("LatencyMinimal");
    ImGui::TextColored (ImGui::GetStyleColorVec4(ImGuiCol_SKIF_Info), (const char *)u8"\u2022 ");
    ImGui::SameLine    ();
    ImGui::Text        ("Hardware: Independent Flip");

    ImGui::TextColored (ImGui::GetStyleColorVec4(ImGuiCol_SKIF_Info), (const char *)u8"\u2022 ");
    ImGui::SameLine    ();
    ImGui::Text        ("Hardware Composed: Independent Flip");

    ImGui::TextColored (ImGui::GetStyleColorVec4(ImGuiCol_SKIF_Info), (const char *)u8"\u2022 ");
    ImGui::SameLine    ();
    ImGui::Text        ("Hardware: Legacy Flip");

    /* Extremely uncommon but included in the list anyway */
    ImGui::BeginGroup  ();
    ImGui::TextColored (ImGui::GetStyleColorVec4(ImGuiCol_SKIF_Info), (const char *)u8"\u2022 ");
    ImGui::SameLine    ();
    ImGui::TextColored (ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled), "Hardware: Legacy Copy to front buffer");
    ImGui::EndGroup    ();

    SKIF_ImGui_SetHoverTip (_("Quite uncommon to see compared to the other models listed here."));

    ImGui::TreePop     ();

    SKIF_ImGui_Spacing ();

    ImGui::TextColored (ImColor::HSV (0.11F, 1.F, 1.F), ICON_FA_THUMBS_DOWN);
    ImGui::SameLine    ();
    SKIF_ImGui_TextColoredWrapped (ImColor::HSV (0.11F, 1.F, 1.F), _("Undesirable latency:"));

    ImGui::TreePush    ("LatencyUndesirable");
    ImGui::TextColored (ImGui::GetStyleColorVec4(ImGuiCol_SKIF_Info), (const char *)u8"\u2022 ");
    ImGui::SameLine    ();
    ImGui::Text        ("Composed: Flip");

    ImGui::TextColored (ImGui::GetStyleColorVec4(ImGuiCol_SKIF_Info), (const char *)u8"\u2022 ");
    ImGui::SameLine    ();
    ImGui::Text        ("Composed: Copy with GPU GDI");

    ImGui::TextColored (ImGui::GetStyleColorVec4(ImGuiCol_SKIF_Info), (const char *)u8"\u2022 ");
    ImGui::SameLine    ();
    ImGui::Text        ("Composed: Copy with CPU GDI");
    ImGui::TreePop     ();

    if (enableColums)
    {
      ImGui::TreePop   ( );
      ImGui::Columns   (1);
    }
    else
      ImGui::EndGroup  ( );

    ImGui::EndGroup    ( );

    ImGui::PopStyleColor ();
  }

#pragma endregion

  ImGui::Spacing ();
  ImGui::Spacing ();

#pragma region Section: SwapChain Presentation Monitor
  if (ImGui::CollapsingHeader (L_("Multi-Plane Overlay (MPO) Support###SKIF_HardwareHeader-2"), ImGuiTreeNodeFlags_DefaultOpen))
  {
    ImGui::PushStyleColor (
      ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_SKIF_TextBase)
                            );

    SKIF_ImGui_Spacing      ( );

    // Multi-Plane Overlay (MPO) section
    ImGui::BeginGroup  ();

    ImVec2 mpoTop = ImGui::GetCursorScreenPos ( );

    ImGui::TextWrapped    ("%s",
      _("MPOs are additional dedicated hardware scanout planes"
      " enabling the GPU to partially take over composition from the DWM. This allows"
      " games to bypass the DWM in various mixed scenarios or window modes,"
      " eliminating the presentation latency that would otherwise be incurred."));

    SKIF_ImGui_Spacing ();

    if (enableColums)
    {
      SKIF_ImGui_Columns    (2, "SKIF_COLUMN_HARDWARE_MPO", true);
      //ImGui::SetColumnWidth (0, columnWidth); //SKIF_vecCurrentMode.x / 2.0f) // 480.0f * SKIF_ImGui_GlobalDPIScale
    }
    else {
      // This is needed to reproduce the same padding on the left side as when using columns
      ImGui::SetCursorPosX (ImGui::GetCursorPosX ( ) + ImGui::GetStyle().FramePadding.x);
      ImGui::BeginGroup    ( );
    }

    ImGui::BeginGroup  (); // Support among connected displays

    SKIF_ImGui_TextColoredWrapped (
      ImGui::GetStyleColorVec4(ImGuiCol_SKIF_TextCaption),
                        _("Support among connected displays:"));

    if (SKIF_Util_IsWindows10OrGreater ( ))
    {
      ImGui::BeginChild  ("##MPOChild", ImVec2 (0, (Monitors.size() + 1) * ImGui::GetTextLineHeightWithSpacing() + ImGui::GetStyle().ScrollbarSize), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar); // (Monitors.size() + 1) * ImGui::GetTextLineHeightWithSpacing()

      // The columns are where they always were, but move to the right if a (translated) heading or "No support" needs more room
      const char* headDisplay      = _("Display");
      const char* headPlanes       = _("Planes");
      const char* headStretch      = _("Stretch");
      const char* headCapabilities = _("Capabilities");
      const char* textNoSupport    = _("No support");
      const char* textNoSupportReason =
        (MPOCheckedWithDisplaysOff)               ? _("The displays were turned off to save power when this was checked.") :
        (SKIF_Util_IsMPOsDisabledInRegistry ( ))  ? _("MPOs are disabled through the registry.")
                                                  : _("The display driver does not offer MPOs on this display in the current configuration.");
      const float gap              = ImGui::GetStyle ( ).ItemSpacing.x;
      const float addPlanes        = std::max (0.0f,       ImGui::CalcTextSize (headDisplay).x + gap - 150.0f * SKIF_ImGui_GlobalDPIScale);
      const float addStretch       = std::max (addPlanes,  150.0f * SKIF_ImGui_GlobalDPIScale + addPlanes  + ImGui::CalcTextSize (headPlanes).x + gap - 235.0f * SKIF_ImGui_GlobalDPIScale);
      const float addCapabilities  = std::max (addStretch, 235.0f * SKIF_ImGui_GlobalDPIScale + addStretch + std::max (ImGui::CalcTextSize (headStretch).x, ImGui::CalcTextSize (textNoSupport).x) + gap - 360.0f * SKIF_ImGui_GlobalDPIScale);

      ImGui::TextUnformatted (headDisplay);
      ImGui::SameLine    ( );
      ImGui::ItemSize    (ImVec2 (150.0f * SKIF_ImGui_GlobalDPIScale + addPlanes       - ImGui::GetCursorPos().x, ImGui::GetTextLineHeight()));
      ImGui::SameLine    ( );
      ImGui::TextUnformatted (headPlanes);
      ImGui::SameLine    ( );
      ImGui::ItemSize    (ImVec2 (235.0f * SKIF_ImGui_GlobalDPIScale + addStretch      - ImGui::GetCursorPos().x, ImGui::GetTextLineHeight()));
      ImGui::SameLine    ( );
      ImGui::TextUnformatted (headStretch);
      ImGui::SameLine    ( );
      ImGui::ItemSize    (ImVec2 (360.0f * SKIF_ImGui_GlobalDPIScale + addCapabilities - ImGui::GetCursorPos().x, ImGui::GetTextLineHeight()));
      ImGui::SameLine    ( );
      ImGui::TextUnformatted (headCapabilities);

      // MPO support is a bloody mystery...
      for (auto& monitor : Monitors)
      {
        std::string stretchFormat = (monitor.MaxStretchFactor < 10.0f) ? "  %.1fx - %.1fx" // two added spaces for sub-10.0x to align them vertically with other displays
                                                                       :   "%.1fx - %.1fx";
        ImVec4 colName            = (monitor.Supported) ? ImGui::GetStyleColorVec4 (ImGuiCol_SKIF_Success)
                                                        : ImVec4 (ImColor::HSV (0.11F, 1.F, 1.F));
        ImVec4 colCaps            = (monitor.Supported) ? ImGui::GetStyleColorVec4 (ImGuiCol_SKIF_Info)
                                                        : ImGui::GetStyleColorVec4 (ImGuiCol_SKIF_TextBase);

        ImGui::BeginGroup    ( );
        //ImGui::Text        ("%u", monitor.Index);
        //ImGui::SameLine    ( );
        ImGui::TextColored   (colName, "%s", monitor.Name.c_str());
        SKIF_ImGui_SetHoverTip (monitor.DeviceNameGdi.c_str());
        ImGui::SameLine      ( );
        ImGui::ItemSize      (ImVec2 (170.0f * SKIF_ImGui_GlobalDPIScale + addPlanes  - ImGui::GetCursorPos().x, ImGui::GetTextLineHeight()));
        ImGui::SameLine      ( );
        ImGui::Text          ("%u", (monitor.Supported) ? monitor.MaxPlanes : 1);
        if (! monitor.Supported && monitor.MaxPlanes > 1)
          SKIF_ImGui_SetHoverTip (std::to_string(monitor.MaxPlanes));
        ImGui::SameLine      ( );
        ImGui::ItemSize      (ImVec2 (235.0f * SKIF_ImGui_GlobalDPIScale + addStretch - ImGui::GetCursorPos().x, ImGui::GetTextLineHeight()));
        ImGui::SameLine      ( );
        if (monitor.Supported)
          ImGui::Text        (stretchFormat.c_str(), monitor.MaxStretchFactor, monitor.MaxShrinkFactor);
        else {
          ImGui::TextUnformatted (textNoSupport);
          if (monitor.MaxStretchFactor == monitor.MaxShrinkFactor)
            SKIF_ImGui_SetHoverTip (textNoSupportReason);
        }
        if (! monitor.Supported && monitor.MaxStretchFactor != monitor.MaxShrinkFactor)
          SKIF_ImGui_SetHoverTip (SKIF_Util_FormatStringRaw (stretchFormat.c_str(), monitor.MaxStretchFactor, monitor.MaxShrinkFactor));
        ImGui::SameLine      ( );
        ImGui::ItemSize      (ImVec2 (((monitor.Supported) ? 390.0f : 360.0f) * SKIF_ImGui_GlobalDPIScale + addCapabilities - ImGui::GetCursorPos().x, ImGui::GetTextLineHeight()));
        ImGui::SameLine      ( );
        ImGui::TextColored   (colCaps, "%s", (monitor.Supported) ? ICON_FA_LIGHTBULB : textNoSupport);
        if (monitor.Supported)
          SKIF_ImGui_SetHoverTip (monitor.OverlayCapsAsString.c_str(), true);
        else
          SKIF_ImGui_SetHoverTip (textNoSupportReason);
        ImGui::EndGroup      ( );
      }

      ImGui::EndChild ( ); // ##MPOChild

      if (SKIF_Util_IsMPOsDisabledInRegistry ( ))
      {
        // Move up the line 2 pixels as otherwise a scroll would appear...
        //ImGui::SetCursorPosY    (ImGui::GetCursorPosY ( ) - (2.0f * SKIF_ImGui_GlobalDPIScale));
        ImGui::PushStyleColor     (ImGuiCol_Text, ImColor::HSV (0.11F,   1.F, 1.F).Value);
        if (ImGui::Selectable (LI_(ICON_FA_TRIANGLE_EXCLAMATION, "Disabled through the registry! Click to reset.")))
        {
          std::wstring cmd = L"";

          switch (MessageBox (NULL,
            W_("Restart the display drivers and desktop window manager (DWM) to apply the changes.\n"
               "\n"
               "Some games and applications (e.g. Steam, Discord) may close or crash when the drivers or DWM are restarted.\n"
               "\n"
               "Do you want to restart the display drivers and DWM now?"),
            W_("Restart the display drivers and desktop window manager (DWM)?"), MB_ICONQUESTION | MB_YESNOCANCEL))
          {

          // When YES is used, we reset the registry keys and restart the display drivers and DWM
          case IDYES:
            cmd = L"ResetOverlayMode RestartDisplDrv RestartDWM";
            break;

          // When NO is used, we only reset the registry keys.
          case IDNO:
            cmd = L"ResetOverlayMode";
            break;

          // When CANCEL is used, we do nothing.
          case IDCANCEL:
            break;
          }

          //  ShellExecuteW (nullptr, L"runas", L"cmd", LR"(/c REG DELETE HKLM\SYSTEM\CurrentControlSet\Control\GraphicsDrivers /v DisableOverlays /f && REG DELETE HKLM\SOFTWARE\Microsoft\Windows\Dwm /v OverlayTestMode /f)", nullptr, SW_SHOWNORMAL)
          if (! cmd.empty() && ShellExecuteW (nullptr, L"runas", _path_cache.skif_executable, cmd.c_str(), nullptr, SW_SHOWNORMAL) > (HINSTANCE)32)
          {
            MPOPendingRestart.Start ( );
            dwTriggerNewRefresh = SKIF_Util_timeGetTime ( ) + 5000; // Trigger a refresh in 500ms
          }
        }
        ImGui::PopStyleColor          ( );
        SKIF_ImGui_SetHoverTip        (_("A restart of the display drivers and DWM is required for the changes to be applied."));
        SKIF_ImGui_SetMouseCursorHand ( );
      }

      if (MPOPendingRestart.IsPending ( ))
        SKIF_ImGui_TextColoredWrapped (ImColor::HSV (0.11F,   1.F, 1.F).Value, _("A restart of the display drivers and DWM is required for the changes to be applied."));
    }
    else {
      ImGui::TextWrapped      ("%s", _("Reporting MPO capabilities requires Windows 10 or newer."));
    }

    ImGui::EndGroup     ( ); // Support among connected displays

    if (enableColums)
    {
      ImGui::NextColumn ( );
      ImGui::TreePush   ("MinimumRequirements");
    }
    else {
      ImGui::Spacing    ( );
      ImGui::Spacing    ( );
    }

    ImGui::PushStyleColor (ImGuiCol_Text,
      ImGui::GetStyleColorVec4 (ImGuiCol_TextDisabled));

    SKIF_ImGui_TextColoredWrapped (
      ImGui::GetStyleColorVec4 (ImGuiCol_SKIF_TextCaption),
                        _("Minimum requirement:"));

    ImGui::BeginGroup  ();
    ImGui::Spacing     ();
    ImGui::SameLine    ();
    ImGui::TextColored (ImGui::GetStyleColorVec4 (ImGuiCol_SKIF_Info), (const char *)u8"\u2022 ");
    ImGui::SameLine    ();
    ImGui::TextWrapped        ("%s", _("AMD: Radeon RX Vega + Adrenalin Edition 22.5.2 drivers"));
    ImGui::EndGroup    ();
    // Exact hardware models are unknown, but a bunch of dxdiag.txt files dropped online suggests Radeon RX Vega and newer had MPO support.
    // ID3D13Sylveon on the DirectX Discord mentioned that driver support was added in 22.20, so AMD Software: Adrenalin Edition 22.5.2.

    ImGui::BeginGroup  ();
    ImGui::Spacing     ();
    ImGui::SameLine    ();
    ImGui::TextColored (ImGui::GetStyleColorVec4 (ImGuiCol_SKIF_Info), (const char *)u8"\u2022 ");
    ImGui::SameLine    ();
    ImGui::TextWrapped        ("%s", _("Intel: HD Graphics 510-515 (Core 6th gen)"));
    ImGui::EndGroup    ();
    // From https://www.intel.com/content/www/us/en/developer/articles/training/tutorial-migrating-your-apps-to-directx-12-part-4.html

    ImGui::BeginGroup  ();
    ImGui::Spacing     ();
    ImGui::SameLine    ();
    ImGui::TextColored (ImGui::GetStyleColorVec4 (ImGuiCol_SKIF_Info), (const char *)u8"\u2022 ");
    ImGui::SameLine    ();
    ImGui::TextWrapped        ("%s", _("Nvidia: GTX 16/RTX 20 series (Turing) + R460 drivers"));
    ImGui::EndGroup    ();
    // Official Nvidia requirement from their driver release notes is Volta and later GPUs and the Release 460 driver and later
    // As Volta only had the Titan V and Quadro GV100 models we can just say GTX 16/RTX 20 series

    ImGui::Spacing     ();

    ImGui::TextWrapped ("%s", _("Support depends on the GPU and display configuration. Unusual driver "
                        "or display configurations might disable MPO support, such as by using "
                        "10 bpc in SDR mode or custom GPU scaling (NIS/RSR/integer etc)."));

    ImGui::PopStyleColor ();

    if (enableColums)
    {
      ImGui::TreePop   ( );
      ImGui::Columns   (1);
    }
    else
    {
      ImGui::EndGroup  ( );
    }

    ImRect mpoRect = ImRect (mpoTop, mpoTop + SKIF_ImGui_GetContentRegionMax ( ));

    bool openMenu = false;

    if (ImGui::IsMousePosValid ( ) && ImGui::IsMouseHoveringRect (mpoRect.Min, mpoRect.Max) && ImGui::IsMouseClicked(ImGuiMouseButton_Right, false))
      openMenu = true;

    if (openMenu)
      ImGui::OpenPopup ("DisplayDriverMenu");

    if (ImGui::BeginPopup ("DisplayDriverMenu", ImGuiWindowFlags_NoMove))
    {
      if (ImGui::Selectable (LI_(ICON_FA_ROTATE, "Refresh")))
        RefreshHardwareTab = true;

      ImGui::Separator ( );

      bool disabled = SKIF_Util_IsMPOsDisabledInRegistry ( );

      if (ImGui::Selectable (disabled ? LI_(ICON_FA_USER_SHIELD, "Enable MPOs")
                                      : LI_(ICON_FA_USER_SHIELD, "Disable MPOs")))
      {
        std::wstring cmd = L"";

        switch (MessageBox (NULL,
          W_("Restart the display drivers and desktop window manager (DWM) to apply the changes.\n"
             "\n"
             "Some games and applications (e.g. Steam, Discord) may close or crash when the drivers or DWM are restarted.\n"
             "\n"
             "Do you want to restart the display drivers and DWM now?"),
          W_("Restart the display drivers and desktop window manager (DWM)?"), MB_ICONQUESTION | MB_YESNOCANCEL))
        {

        // When YES is used, we reset the registry keys and restart the display drivers and DWM
        case IDYES:
          cmd = disabled ? L"ResetOverlayMode RestartDisplDrv RestartDWM" :
                           L"DisableOverlayMode RestartDisplDrv RestartDWM";
          break;

        // When NO is used, we only reset the registry keys.
        case IDNO:
          cmd = disabled ? L"ResetOverlayMode" :
                           L"DisableOverlayMode";
          break;

        // When CANCEL is used, we do nothing.
        case IDCANCEL:
          break;
        }

        if (! cmd.empty() && ShellExecuteW (nullptr, L"runas", _path_cache.skif_executable, cmd.c_str(), nullptr, SW_SHOWNORMAL) > (HINSTANCE)32)
        {
          MPOPendingRestart.Start ( );
          dwTriggerNewRefresh = SKIF_Util_timeGetTime ( ) + 5000; // Trigger a refresh in 500ms
        }
      }

      ImGui::Separator ( );

      if (ImGui::Selectable (LI_(ICON_FA_USER_SHIELD, "Restart display driver")))
      {
        PLOG_DEBUG << "Restarting the display driver...";
        ShellExecuteW (nullptr, L"runas", _path_cache.skif_executable, L"RestartDisplDrv", nullptr, SW_SHOWNORMAL);
      }

      if (ImGui::Selectable (LI_(ICON_FA_USER_SHIELD, "Restart DWM")))
      {
        PLOG_DEBUG << "Restarting the Desktop Window Manager (DWM)...";
        ShellExecuteW (nullptr, L"runas", _path_cache.skif_executable, L"RestartDWM", nullptr, SW_SHOWNORMAL);
      }

      ImGui::EndPopup ( );
    }

    ImGui::EndGroup    ();

    ImGui::PopStyleColor ();
  }
#pragma endregion

  ImGui::Spacing ();
  ImGui::Spacing ();

#pragma region Section: Extended CPU Hardware Reporting [64-bit only]
#ifdef _WIN64
  if (ImGui::CollapsingHeader (L_("Extended CPU Hardware Reporting###SKIF_HardwareHeader-3")))
  {
    ImGui::PushStyleColor (
      ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_SKIF_TextBase)
                            );

    SKIF_ImGui_Spacing      ( );

    // WinRing0
    ImGui::BeginGroup  ();

    ImGui::TextWrapped    ("%s",
      _("Special K can make use of an optional kernel driver to provide additional metrics in the CPU widget."));

    ImGui::Spacing     ();
    ImGui::Spacing     ();

    ImGui::BeginGroup  ();
    ImGui::Spacing     ();
    ImGui::SameLine    ();
    ImGui::TextColored (ImGui::GetStyleColorVec4(ImGuiCol_SKIF_Info), (const char *)u8"\u2022 ");
    ImGui::SameLine    ();
    ImGui::TextWrapped        ("%s", _("Extends the CPU widget with thermals, energy, and precise clock rate on modern hardware."));
    ImGui::EndGroup    ();

    ImGui::Spacing();
    ImGui::Spacing();

    SKIF_ImGui_TextColoredWrapped (
      ImGui::GetStyleColorVec4(ImGuiCol_SKIF_TextCaption),
                        _("Requirement:"));

    ImGui::BeginGroup  ();
    ImGui::Spacing     ();
    ImGui::SameLine    ();
    ImGui::TextColored (ImGui::GetStyleColorVec4(ImGuiCol_SKIF_Info), (const char *)u8"\u2022 ");
    ImGui::SameLine    ();
    ImGui::TextWrapped        ("%s", _("Kernel Driver:"));
    ImGui::SameLine    ();

    static std::string btnDriverLabel;
    static std::wstring wszDriverTaskCmd;
    //static LPCSTR szDriverTaskFunc;

    // Status is pending...
    if (driverStatus != driverStatusPending)
    {
      btnDriverLabel = LI_(ICON_FA_SPINNER, "Please Wait...");
      SKIF_ImGui_TextColoredWrapped (ImGui::GetStyleColorVec4(ImGuiCol_SKIF_Info), _("Pending..."));
    }

    // Driver is installed
    else if (driverStatus == Installed)
    {
      btnDriverLabel    = LI_(ICON_FA_USER_SHIELD, "Uninstall Driver");
      SKIF_ImGui_TextColoredWrapped (ImGui::GetStyleColorVec4(ImGuiCol_SKIF_Success), _("Installed"));
      wszDriverTaskCmd = L"Uninstall";
    }

    // Other driver is installed
    else if (driverStatus == OtherDriverInstalled)
    {
      btnDriverLabel    = LI_(ICON_FA_BAN, "Unavailable");
      SKIF_ImGui_TextColoredWrapped (ImGui::GetStyleColorVec4(ImGuiCol_SKIF_Info), _("Unsupported"));
      ImGui::Spacing     ();
      ImGui::SameLine    ();
      ImGui::TextColored (ImGui::GetStyleColorVec4(ImGuiCol_SKIF_Info), (const char *)u8"\u2022 ");
      ImGui::SameLine    ();
      ImGui::TextWrapped        ("%s", _("Conflict With:"));
      ImGui::SameLine    ();
      ImGui::TextColored (ImGui::GetStyleColorVec4(ImGuiCol_SKIF_TextCaption), "%s", SK_WideCharToUTF8 (driverBinaryPath).c_str ());
    }

    // Obsolete driver is installed
    else if (driverStatus == ObsoleteInstalled)
    {
      btnDriverLabel    = LI_(ICON_FA_USER_SHIELD, "Migrate Driver");
      SKIF_ImGui_TextColoredWrapped (ImGui::GetStyleColorVec4(ImGuiCol_SKIF_Info), _("Obsolete driver installed"));
      wszDriverTaskCmd = L"Migrate Install";
    }

    // Driver is not installed
    else {
      btnDriverLabel    = LI_(ICON_FA_USER_SHIELD, "Install Driver");
      SKIF_ImGui_TextColoredWrapped (ImGui::GetStyleColorVec4(ImGuiCol_SKIF_Info), _("Not Installed"));
      wszDriverTaskCmd = L"Install";
    }

    ImGui::EndGroup ();

    ImGui::Spacing  ();
    ImGui::Spacing  ();

    // Disable button if the required files are missing, status is pending, or if another driver is installed
    if (  driverStatusPending  != driverStatus ||
          OtherDriverInstalled == driverStatus )
      SKIF_ImGui_PushDisableState ( );

    // Show button
    bool driverButton =
      ImGui::ButtonEx (btnDriverLabel.c_str(), ImVec2(std::max (200 * SKIF_ImGui_GlobalDPIScale, ImGui::CalcTextSize (btnDriverLabel.c_str(), NULL, true).x + 2 * ImGui::GetStyle ( ).FramePadding.x), // At least as wide as before
                                                       25 * SKIF_ImGui_GlobalDPIScale));
    SKIF_ImGui_SetHoverTip (
      _("Administrative privileges are required on the system to enable this."));

    if ( driverButton )
    {
      if (PathFileExists (SKIFdrv.c_str()) && PathFileExists (SYSdrv.c_str()))
      {
        if (ShellExecuteW (nullptr, L"runas", SKIFdrv.c_str(), wszDriverTaskCmd.c_str(), nullptr, SW_SHOWNORMAL) > (HINSTANCE)32)
          driverStatusPending =
                (driverStatus == Installed) ?
                              NotInstalled  : Installed;
      }
      else {
        SKIF_Util_OpenURI (L"https://wiki.special-k.info/en/SpecialK/Tools#extended-hardware-monitoring-driver");
      }
    }

    // Disabled button
    //   the 'else if' is only to prevent the code from being called on the same frame as the button is pressed
    else if (    driverStatusPending != driverStatus ||
                OtherDriverInstalled == driverStatus )
      SKIF_ImGui_PopDisableState  ( );

    // Show warning about another driver being installed
    if (OtherDriverInstalled == driverStatus)
    {
      ImGui::SameLine   ();
      ImGui::BeginGroup ();
      ImGui::Spacing    ();
      ImGui::SameLine   (); SKIF_ImGui_TextColoredWrapped (ImGui::GetStyleColorVec4(ImGuiCol_SKIF_Warning),
                                                _("Option is unavailable as another application have already installed a copy of the driver."));
      ImGui::EndGroup   ();
    }

    // Show warning about another driver being installed
    else if (ObsoleteInstalled == driverStatus)
    {
      ImGui::SameLine();
      ImGui::BeginGroup();
      ImGui::Spacing();
      ImGui::SameLine(); SKIF_ImGui_TextColoredWrapped(ImGui::GetStyleColorVec4(ImGuiCol_SKIF_Info),
        _("An older version of the driver is installed."));
      ImGui::EndGroup();
    }

    ImGui::EndGroup ();

    ImGui::PopStyleColor ();
  }

  ImGui::Spacing ();
  ImGui::Spacing ();
#endif
#pragma endregion

#pragma region Section: Vulkan Layer Management
  if (ImGui::CollapsingHeader (L_("Vulkan Layer Management###SKIF_HardwareHeader-4")))
  {
    ImGui::PushStyleColor (
      ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_SKIF_TextBase)
                            );

    SKIF_ImGui_Spacing      ( );

    ImGui::BeginGroup  ();

    ImGui::TextWrapped    ("%s",
      _("The Vulkan API includes support for defining third-party layers that can be implicitly or explicitly loaded by applications."
      " These third-party layers has been known to cause compatibility issues with other third-party injectors and tools such as Special K,"
      " and might therefor be of interest to disable. Note that any change made below will affect all apps/games on the system!"));

    SKIF_ImGui_Spacing ( );

    ImGui::Spacing     ();
    ImGui::SameLine    ();
    ImGui::TextColored (ImGui::GetStyleColorVec4(ImGuiCol_SKIF_Info), (const char *)u8"\u2022 ");
    ImGui::SameLine    ();
    ImGui::TextWrapped ("%s", _("Implicit layers are automatically enabled in any running games/apps."));

    ImGui::Spacing     ();
    ImGui::SameLine    ();
    ImGui::TextColored (ImGui::GetStyleColorVec4(ImGuiCol_SKIF_Info), (const char *)u8"\u2022 ");
    ImGui::SameLine    ();
    ImGui::TextWrapped ("%s", _("Explicit layers are only enabled if the game/app requires it."));

    static const std::tuple<VkLayerType, std::string, std::string> types[] = {
      { VkLayerType_Implicit, N_("Implicit Vulkan Layers"), N_("Implicit layers are automatically enabled in any running games/apps.") },
      { VkLayerType_Explicit, N_("Explicit Vulkan Layers"), N_("Explicit layers are only enabled if the game/app requires it.")        }
    };

    for (auto& type : types)
    {
      SKIF_ImGui_Spacing ( );

      SKIF_ImGui_TextColoredWrapped (
        ImGui::GetStyleColorVec4(ImGuiCol_SKIF_TextCaption),
          T_(std::get<1>(type).c_str()));

      ImGui::SameLine    ( );

      ImGui::TextColored (
        ImGui::GetStyleColorVec4(ImGuiCol_SKIF_Info),
          ICON_FA_LIGHTBULB
      );

      SKIF_ImGui_SetHoverTip (T_(std::get<2>(type).c_str()));

      SKIF_ImGui_Spacing ( );

      bool foundAny = false;

      for (auto& l : g_VkLayers.second)
      {
        if (l.Type != std::get<VkLayerType>(type))
          continue;

        if (l.Matches.empty())
          continue;

        foundAny = true;

        ImVec2 posXY = ImGui::GetCursorPos ();

        if (l.isIncompatible && l.isEnabled)
        {
          ImGui::SetCursorPosY (posXY.y + ImGui::GetStyle().FramePadding.y);
          ImGui::TextColored   (ImGui::GetStyleColorVec4 (ImGuiCol_SKIF_Yellow), ICON_FA_TRIANGLE_EXCLAMATION);

          SKIF_ImGui_SetHoverTip (_("This layer has known compatibility issues with Special K and may cause issues."));

          ImGui::SameLine ( );
          ImGui::SetCursorPos (posXY);
        }

        ImGui::TreePush("");
        bool dontCare = l.isEnabled;
        if (SKIF_ImGui_Checkbox     (l.Name.c_str(), &dontCare))
          l.Toggle ( );
        ImGui::TreePop();

        SKIF_ImGui_SetHoverText (l.uiHoverTxt);
        SKIF_ImGui_SetHoverTip  (l.uiHoverTip);
      }

      if (! foundAny)
      {
        ImGui::TreePush("");
        ImGui::TextWrapped             ("%s", _("No layer of this kind was found."));
        ImGui::TreePop();
      }
    }

    ImGui::EndGroup ();

    ImGui::PopStyleColor ();
  }

  ImGui::Spacing ();
  ImGui::Spacing ();
#pragma endregion

}
