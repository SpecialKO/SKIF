#include <utility/registry.h>
#include <algorithm>
#include <utility/sk_utility.h>
#include <utility/utility.h>

extern bool SKIF_Util_IsWindows10OrGreater      (void);
extern bool SKIF_Util_IsWindows10v1709OrGreater (void);

template<class _Tp>
bool
SKIF_RegistrySettings::KeyValue<_Tp>::hasData (HKEY* hKey)
{
  _Tp   out = _Tp ( );
  DWORD dwOutLen;

  auto type_idx =
    std::type_index (typeid (_Tp));;

  if ( type_idx == std::type_index (typeid (std::wstring)) )
  {
    _desc.dwFlags  = RRF_RT_REG_SZ;
    _desc.dwType   = REG_SZ;

    // Two null terminators are stored at the end of REG_SZ, so account for those
    return (_SizeOfData (hKey) > 4);
  }

  if ( type_idx == std::type_index (typeid (bool)) )
  {
    _desc.dwType   = REG_BINARY;
          dwOutLen = sizeof (bool);
  }

  if ( type_idx == std::type_index (typeid (int)) )
  {
    _desc.dwType   = REG_DWORD;
          dwOutLen = sizeof (int);
  }

  if ( type_idx == std::type_index (typeid (float)) )
  {
    _desc.dwFlags  = RRF_RT_REG_BINARY;
    _desc.dwType   = REG_BINARY;
          dwOutLen = sizeof (float);
  }

  if ( ERROR_SUCCESS == _GetValue (&out, &dwOutLen, hKey) )
    return true;

  return false;
}

std::vector <std::wstring>
SKIF_RegistrySettings::KeyValue<std::vector <std::wstring>>::getData (HKEY* hKey)
{
  _desc.dwFlags  = RRF_RT_REG_MULTI_SZ;
  _desc.dwType   = REG_MULTI_SZ;
  DWORD dwOutLen = _SizeOfData (hKey);

  std::wstring out(dwOutLen, '\0');

  if ( ERROR_SUCCESS !=
    RegGetValueW ( (hKey != nullptr) ? *hKey : _desc.hKey,
                   (hKey != nullptr) ?  NULL : _desc.wszSubKey,
                        _desc.wszKeyValue,
                        _desc.dwFlags,
                          &_desc.dwType,
                            out.data(), &dwOutLen)) return std::vector <std::wstring>();

  std::vector <std::wstring> vector;

  const wchar_t* currentItem = (const wchar_t*)out.data();

  // Parse the given wstring into a vector
  while (*currentItem)
  {
    vector.push_back (currentItem);
    currentItem = currentItem + _tcslen(currentItem) + 1;
  }

  /*
  // Strip null terminators
  for (auto& item : vector)
  {
    item.erase (std::find (item.begin(), item.end(), '\0'), item.end());
    OutputDebugStringW (L"Found: ");
    OutputDebugStringW (item.c_str());
    OutputDebugStringW (L"\n");
  }
  */

  return vector;
}

std::wstring
SKIF_RegistrySettings::KeyValue<std::wstring>::getData (HKEY* hKey)
{
  _desc.dwFlags  = RRF_RT_REG_SZ;
  _desc.dwType   = REG_SZ;
  DWORD dwOutLen = _SizeOfData (hKey);

  std::wstring out(dwOutLen, '\0');

  if ( ERROR_SUCCESS !=
    RegGetValueW ( (hKey != nullptr) ? *hKey : _desc.hKey,
                   (hKey != nullptr) ?  NULL : _desc.wszSubKey,
                        _desc.wszKeyValue,
                        _desc.dwFlags,
                          &_desc.dwType,
                            out.data(), &dwOutLen)) return std::wstring();

  // Strip null terminators
  out.erase (std::find (out.begin(), out.end(), '\0'), out.end());

  return out;
}

bool
SKIF_RegistrySettings::KeyValue<std::vector <std::wstring>>::putDataMultiSZ (std::vector<std::wstring> _in)
{
  LSTATUS lStat         = STATUS_INVALID_DISPOSITION;
  HKEY    hKeyToSet     = 0;
  DWORD   dwDisposition = 0;
  size_t  stDataSize    = 0;

  lStat =
    RegCreateKeyExW (
      _desc.hKey,
        _desc.wszSubKey,
          0x00, nullptr,
            REG_OPTION_NON_VOLATILE,
            KEY_ALL_ACCESS, nullptr,
              &hKeyToSet, &dwDisposition );

  _desc.dwType     = REG_MULTI_SZ;

  std::wstring wzData;

  // Serialize into std::wstring
  for (const auto& item : _in)
  {
    wzData     += item + L'\0';
    stDataSize += item.length ( ) + 1;
  }

  wzData    += L'\0';
  stDataSize++;

  lStat =
    RegSetKeyValueW ( hKeyToSet,
                        nullptr,
                        _desc.wszKeyValue,
                        _desc.dwType,
                  (LPBYTE) wzData.data ( ), (DWORD) stDataSize * sizeof(wchar_t));

  RegCloseKey (hKeyToSet);

  return (ERROR_SUCCESS == lStat);
}

template<class _Tp>
_Tp
SKIF_RegistrySettings::KeyValue<_Tp>::getData (HKEY* hKey)
{
  _Tp   out = _Tp ( );
  DWORD dwOutLen;

  auto type_idx =
    std::type_index (typeid (_Tp));

  if ( type_idx == std::type_index (typeid (bool)) )
  {
    _desc.dwType   = REG_BINARY;
          dwOutLen = sizeof (bool);
  }

  if ( type_idx == std::type_index (typeid (int)) )
  {
    _desc.dwType   = REG_DWORD;
          dwOutLen = sizeof (int);
  }

  if ( type_idx == std::type_index (typeid (float)) )
  {
    _desc.dwFlags  = RRF_RT_REG_BINARY;
    _desc.dwType   = REG_BINARY;
          dwOutLen = sizeof (float);
  }

  if ( ERROR_SUCCESS !=
          _GetValue (&out, &dwOutLen, hKey) ) out = _Tp ();

  return out;
}

template<class _Tp>
SKIF_RegistrySettings::KeyValue<_Tp>
SKIF_RegistrySettings::KeyValue<_Tp>::MakeKeyValue (const wchar_t* wszSubKey, const wchar_t* wszKeyValue, HKEY hKey, LPDWORD pdwType, DWORD dwFlags)
{
  KeyValue <_Tp> kv;

  wcsncpy_s ( kv._desc.wszSubKey,   MAX_PATH,
                        wszSubKey, _TRUNCATE );

  wcsncpy_s ( kv._desc.wszKeyValue,   MAX_PATH,
                        wszKeyValue, _TRUNCATE );

  kv._desc.hKey    = hKey;
  kv._desc.dwType  = ( pdwType != nullptr ) ?
                                    *pdwType : REG_NONE;
  kv._desc.dwFlags = dwFlags;

  return kv;
}


std::vector <SKIF_RegistrySettings::category_s>
SKIF_RegistrySettings::SortCategories (std::vector <SKIF_RegistrySettings::category_s>& categories)
{
  category_s favorites = { "Favorites", false },
                 games = { "Games",     false };
  std::vector <category_s> _new;

  // Move all exiting items over to a new vector
  for (auto& category : categories)
  {
    if (! category.name.empty())
    {
      if (category.name == "Favorites")
        favorites = category;
      else if (category.name == "Games")
        games     = category;
      else
        _new.push_back (category);
    }
  }

  // Sort the new vector in alphabetical order (without Favorites or Games added to it)
  std::stable_sort (_new.begin (),
                    _new.end   (),
    []( const SKIF_RegistrySettings::category_s& a,
        const SKIF_RegistrySettings::category_s& b ) -> int
    {
      return a.name.compare(b.name) < 0;
    }
  );

  // Add the favorites and games categories
  _new.insert    (_new.begin(), favorites);
  _new.push_back (games);

  // Return the new reordered vector
  return _new;
}

bool
SKIF_RegistrySettings::isDevLogging (void) const
{
  return (bLoggingDeveloper && bDeveloperMode && iLogging >= 6);
}

SKIF_RegistrySettings::SKIF_RegistrySettings (void)
{
  // iSDRMode defaults to 0, meaning 8 bpc (DXGI_FORMAT_R8G8B8A8_UNORM)
  // but it seems that Windows 10 1709+ (Build 16299) also supports
  // 10 bpc (DXGI_FORMAT_R10G10B10A2_UNORM) for flip model.
  if (SKIF_Util_IsWindows10v1709OrGreater ( ))
    iSDRMode               =   1; // Default to 10 bpc on Win10 1709+

  // iUIMode defaults to 1 on Win7 and 8.1, but 2 on 10+
  if (SKIF_Util_IsWindows10OrGreater ( ))
    iUIMode                =   2;

  HKEY hKey        = nullptr;
  HKEY hKeySKInput = nullptr;

  LSTATUS lsKey = RegCreateKeyW (HKEY_CURRENT_USER, LR"(SOFTWARE\Kaldaien\Special K\)", &hKey);

  if (lsKey != ERROR_SUCCESS)
    hKey = nullptr;

  RegCreateKeyW (HKEY_CURRENT_USER, LR"(SOFTWARE\Kaldaien\Special K\Input\)", &hKeySKInput);

  if (regKVUIPositionX.hasData(&hKey))
    iUIPositionX           =   regKVUIPositionX            .getData (&hKey);
  if (regKVUIPositionY.hasData(&hKey))
    iUIPositionY           =   regKVUIPositionY            .getData (&hKey);

  // Registry keys that don't exist defaults to 0/false, so variables that has those values
  //   as their default value don't need to be checked before we attempt to read them.

  // Remembered app window size and position
  iUIWidth                 =   regKVUIWidth                .getData (&hKey);
  iUIHeight                =   regKVUIHeight               .getData (&hKey);
  bUIMaximized             =   regKVUIMaximized            .getData (&hKey);

  iCoverScaling            =   regKVCoverScaling           .getData (&hKey);

  iProcessSort             =   regKVProcessSort            .getData (&hKey);
  if (regKVProcessIncludeAll   .hasData(&hKey))
    bProcessIncludeAll     =   regKVProcessIncludeAll      .getData (&hKey);
  if (regKVProcessSortAscending.hasData(&hKey))
    bProcessSortAscending  =   regKVProcessSortAscending   .getData (&hKey);
  if (regKVProcessRefreshInterval.hasData(&hKey))
    iProcessRefreshInterval=   regKVProcessRefreshInterval .getData (&hKey);

  bLibraryIgnoreArticles   =   regKVLibraryIgnoreArticles  .getData (&hKey);

  bLowBandwidthMode        =   regKVLowBandwidthMode       .getData (&hKey);
  if (regKVUseSystemProxy.hasData(&hKey))
    bUseSystemProxy        =   regKVUseSystemProxy         .getData (&hKey);
  bInstantPlayEA           =   regKVInstantPlayEA          .getData (&hKey);
  bInstantPlayGOG          =   regKVInstantPlayGOG         .getData (&hKey);
  bInstantPlayitch         =   regKVInstantPlayitch        .getData (&hKey);
  bInstantPlaySteam        =   regKVInstantPlaySteam       .getData (&hKey);
  bInstantPlayUbisoft      =   regKVInstantPlayUbisoft     .getData (&hKey);
  bInstantPlayXbox         =   regKVInstantPlayXbox        .getData (&hKey);

  // UI elements that can be toggled

  if (regKVUIBorders.hasData(&hKey))
    bUIBorders             =   regKVUIBorders              .getData (&hKey);
  if (regKVUITooltips.hasData(&hKey))
    bUITooltips            =   regKVUITooltips             .getData (&hKey);
  if (regKVUIStatusBar.hasData(&hKey))
    bUIStatusBar           =   regKVUIStatusBar            .getData (&hKey);
  if (regKVDPIScaling.hasData(&hKey))
    bDPIScaling            =   regKVDPIScaling             .getData (&hKey);
  if (regKVWin11Corners.hasData(&hKey))
    bWin11Corners          =   regKVWin11Corners           .getData (&hKey);
  if (regKVUILargeIcons.hasData(&hKey))
    bUILargeIcons          =   regKVUILargeIcons           .getData (&hKey);
  if (regKVLibraryShowIcons.hasData(&hKey))
    bLibraryShowIcons      =   regKVLibraryShowIcons       .getData (&hKey);
  if (regKVLibraryView.hasData(&hKey))
  {
    iLibraryView           =   regKVLibraryView            .getData (&hKey);
    bLibraryViewChosen     =   true; // Already picked through the Filter menu: no onboarding popup
  }
  else
    bLibraryViewChosen     =   regKVLibraryViewChosen      .getData (&hKey);
  if (regKVLibraryGridTitles.hasData(&hKey))
    bLibraryGridTitles     =   regKVLibraryGridTitles      .getData (&hKey);
  if (regKVLibraryGridPlatform.hasData(&hKey))
    bLibraryGridPlatform   =   regKVLibraryGridPlatform    .getData (&hKey);
  if (regKVLibraryGridSize.hasData(&hKey))
    iLibraryGridSize       =   std::clamp (regKVLibraryGridSize.getData (&hKey), 80, 480);
  if (regKVLibraryAnimatedCovers.hasData(&hKey))
    iLibraryAnimatedCovers =   std::clamp (regKVLibraryAnimatedCovers.getData (&hKey), 0, 3);
  if (regKVLibraryGridAnimationMemory.hasData(&hKey))
    iLibraryGridAnimMemory =   std::clamp (regKVLibraryGridAnimationMemory.getData (&hKey), 0, 1024);
  if (regKVTouchInput.hasData(&hKey))
    bTouchInput            =   regKVTouchInput             .getData (&hKey);

  // Store libraries

  iLibrarySort             =   regKVLibrarySort            .getData (&hKey);

  if (regKVLibrarySteam.hasData(&hKey))
    bLibrarySteam          =   regKVLibrarySteam           .getData (&hKey);

  if (regKVLibraryEA.hasData(&hKey))
    bLibraryEA             =   regKVLibraryEA              .getData (&hKey);

  if (regKVLibraryEpic.hasData(&hKey))
    bLibraryEpic           =   regKVLibraryEpic            .getData (&hKey);

  if (regKVLibraryitch.hasData(&hKey))
    bLibraryitch           =   regKVLibraryitch            .getData (&hKey);

  if (regKVLibraryGOG.hasData(&hKey))
    bLibraryGOG            =   regKVLibraryGOG             .getData (&hKey);

  if (regKVLibraryUbisoft.hasData(&hKey))
    bLibraryUbisoft        =   regKVLibraryUbisoft         .getData (&hKey);

  if (regKVLibraryXbox.hasData(&hKey))
    bLibraryXbox           =   regKVLibraryXbox            .getData (&hKey);

  if (regKVLibraryCustom.hasData(&hKey))
    bLibraryCustom         =   regKVLibraryCustom          .getData (&hKey);

  uiSteamUser              =   regKVSteamUser              .getData (&hKey);

//bMiniMode             =   regKVServiceMode            .getData (&hKey);
//bHorizonMode             =   regKVHorizonMode            .getData (&hKey);
  bHorizonMode = false;

#if 0
  if (regKVHorizonModeAuto.hasData (&hKey))
    bHorizonModeAuto       =   regKVHorizonModeAuto        .getData (&hKey);
#endif

  bMiniMode = bOpenInMiniMode = regKVOpenInMiniMode        .getData(&hKey);
  bFirstLaunch             =   regKVFirstLaunch            .getData (&hKey);
  bAllowMultipleInstances  =   regKVAllowMultipleInstances .getData (&hKey);
  bAllowBackgroundService  =   regKVAllowBackgroundService .getData (&hKey);
  bAutoUpdate              =   regKVAutoUpdate             .getData (&hKey);

  if (regKVSDRMode.hasData(&hKey))
    iSDRMode               =   regKVSDRMode                .getData (&hKey);

  if (regKVHDRMode.hasData(&hKey))
    iHDRMode               =   regKVHDRMode                .getData (&hKey);
  if (regKVHDRBrightness.hasData(&hKey))
  {
    iHDRBrightness         =   regKVHDRBrightness          .getData (&hKey);

    // Reset to 203 nits (the default) if outside of the acceptable range of 80-400 nits
    if (iHDRBrightness < 80 || 400 < iHDRBrightness)
      iHDRBrightness       =   203;
  }

  if (regKVUIMode.hasData(&hKey))
    iUIMode                =   regKVUIMode                 .getData (&hKey);

  if (regKVDiagnostics.hasData(&hKey))
    iDiagnostics           =   regKVDiagnostics            .getData (&hKey);

  bDisableCFAWarning       =   regKVDisableCFAWarning      .getData (&hKey);
  bOpenAtCursorPosition    =   regKVOpenAtCursorPosition   .getData (&hKey);
  bStopOnInjection         = ! regKVDisableStopOnInjection .getData (&hKey);

  /*
  bMaximizeOnDoubleClick   =
    SKIF_Util_GetDragFromMaximized ( )         // IF the OS prerequisites are enabled
    ? regKVMaximizeOnDoubleClick.hasData (&hKey)   // AND we have data in the registry
      ? regKVMaximizeOnDoubleClick.getData (&hKey) // THEN use the data,
      : false                                  // otherwise default to false,
    : false;                                   // and false if OS prerequisites are disabled
  */

  bMinimizeOnGameLaunch    =   regKVMinimizeOnGameLaunch   .getData (&hKey);
  bRestoreOnGameExit       =   regKVRestoreOnGameExit      .getData (&hKey);
  bCloseToTray             =   regKVCloseToTray            .getData (&hKey);

  // Do not allow AllowMultipleInstances and CloseToTray at the same time
  if (  bAllowMultipleInstances && bCloseToTray)
  {     bAllowMultipleInstances = false;
    regKVAllowMultipleInstances .putData (bAllowMultipleInstances);
  }

  if (regKVAutoStopBehavior.hasData(&hKey))
    iAutoStopBehavior      =   regKVAutoStopBehavior       .getData (&hKey);

  if (regKVNotifications.hasData(&hKey))
    iNotifications         =   regKVNotifications          .getData (&hKey);

  if (regKVGhostVisibility.hasData(&hKey))
    iGhostVisibility       =   regKVGhostVisibility        .getData (&hKey);

  if (regKVStyle.hasData(&hKey))
    iStyle  =  iStyleTemp  =   regKVStyle                  .getData (&hKey);

  if (regKVLogging.hasData(&hKey))
    iLogging               =   regKVLogging                .getData (&hKey);

  if (regKVDimCovers.hasData(&hKey))
    iDimCovers             =   regKVDimCovers              .getData (&hKey);

  if (regKVCheckForUpdates.hasData(&hKey))
    iCheckForUpdates       =   regKVCheckForUpdates        .getData (&hKey);

  if (regKVIgnoreUpdate.hasData(&hKey))
    wsIgnoreUpdate         =   regKVIgnoreUpdate           .getData (&hKey);

  if (regKVUpdateChannel.hasData(&hKey))
    wsUpdateChannel        =   regKVUpdateChannel          .getData (&hKey);

  if (regKVLanguage.hasData(&hKey))
    wsLanguage             =   regKVLanguage               .getData (&hKey);

  wsInstallGUID            =   regKVInstallGUID            .getData (&hKey);

  // Remember Last Selected Game
  const int STEAM_APPID    =   1157970;
  uiLastSelectedGame       =   STEAM_APPID; // Default selected game
  uiLastSelectedStore      =   0;

  if (regKVRememberLastSelected.hasData(&hKey))
    bRememberLastSelected  =   regKVRememberLastSelected   .getData (&hKey);

  if (regKVRememberCategoryState.hasData(&hKey))
    bRememberCategoryState =   regKVRememberCategoryState  .getData (&hKey);

  if (bRememberLastSelected)
  {
    if (regKVLastSelectedGame.hasData(&hKey))
      uiLastSelectedGame   =   regKVLastSelectedGame       .getData (&hKey);

    if (regKVLastSelectedStore.hasData(&hKey))
      uiLastSelectedStore  =   regKVLastSelectedStore      .getData (&hKey);
  }

  if (regKVPath.hasData(&hKey))
    wsPath                 =   regKVPath                   .getData (&hKey);

  if (regKVAutoUpdateVersion.hasData(&hKey))
    wsAutoUpdateVersion    =   regKVAutoUpdateVersion      .getData (&hKey);

  if (regKVInstalledCommit.hasData(&hKey))
    wsInstalledCommit      =   regKVInstalledCommit        .getData (&hKey);

  if (regKVInstalledFingerprint.hasData(&hKey))
    wsInstalledFingerprint =   regKVInstalledFingerprint   .getData (&hKey);

  if (regKVPendingVersion.hasData(&hKey))
    wsPendingVersion       =   regKVPendingVersion         .getData (&hKey);

  if (regKVPendingCommit.hasData(&hKey))
    wsPendingCommit        =   regKVPendingCommit          .getData (&hKey);

  if (regKVPendingFingerprint.hasData(&hKey))
    wsPendingFingerprint   =   regKVPendingFingerprint     .getData (&hKey);

  std::vector <std::wstring>
    mwzCategories          = regKVCategories               .getData (&hKey);

  std::vector <std::wstring>
    mwzCategoriesState     = regKVCategoriesState          .getData (&hKey);

  for (size_t i = 0; i < mwzCategories.size(); i++)
  {
    auto& wzCategory      = mwzCategories     [i];

    if (! wzCategory.empty() && wzCategory[0] != L'\0')
    {
      category_s category;
      category.name     = SK_WideCharToUTF8 (wzCategory);

      if (bRememberCategoryState && i < mwzCategoriesState.size())
        category.expanded = (std::wcstol (mwzCategoriesState[i].c_str ( ), nullptr, 10) != 0); // Not std::stoi ( ), which throws on an empty or edited value

      vecCategories.push_back (category);
    }
  }

  // Sort categories in alphabetical order + add Favorites and Games
  vecCategories            =   SortCategories (vecCategories);

  for (auto& wzFilter : regKVIniEditorFilterHistory.getData (&hKey))
  {
    if (! wzFilter.empty() && wzFilter[0] != L'\0')
      vecIniEditorFilterHistory.push_back (SK_WideCharToUTF8 (wzFilter));
  }

  for (auto& wzFilter : regKVLibraryFilterHistory.getData (&hKey))
  {
    if (! wzFilter.empty() && wzFilter[0] != L'\0')
      vecLibraryFilterHistory.push_back (SK_WideCharToUTF8 (wzFilter));
  }

  bDeveloperMode           =   regKVDeveloperMode          .getData (&hKey);

  if (regKVEfficiencyMode.hasData(&hKey))
    bEfficiencyMode        =   regKVEfficiencyMode         .getData (&hKey);
  else
    bEfficiencyMode        =   SKIF_Util_IsWindows11orGreater ( ); // Win10 and below: false, Win11 and above: true

  if (regKVHardwareAcceleration.hasData(&hKey))
    bHardwareAcceleration  =   regKVHardwareAcceleration   .getData (&hKey);

  if (regKVFadeCovers.hasData(&hKey))
    bFadeCovers            =   regKVFadeCovers             .getData (&hKey);

  if (regKVPCGWCovers.hasData(&hKey))
    iPCGWCovers            =   regKVPCGWCovers             .getData (&hKey);

  // Migrate the per-platform values of earlier versions, and remove them once the new value is saved
  else if (regKVPCGWCoversGOG.hasData(&hKey) || regKVPCGWCoversSteam.hasData(&hKey))
  {
    bool gog               =  (regKVPCGWCoversGOG  .hasData(&hKey)) ? regKVPCGWCoversGOG  .getData (&hKey) :  true; // Their defaults
    bool steam             =  (regKVPCGWCoversSteam.hasData(&hKey)) ? regKVPCGWCoversSteam.getData (&hKey) : false;

    iPCGWCovers            =  (gog   ? StoreFlag_GOG   : 0) |
                              (steam ? StoreFlag_Steam : 0);

    if (regKVPCGWCovers.putData (iPCGWCovers))
    {
      regKVPCGWCoversGOG  .deleteData ( );
      regKVPCGWCoversSteam.deleteData ( );
    }
  }

  if (regKVIGDBCovers.hasData(&hKey))
    iIGDBCovers            =   regKVIGDBCovers             .getData (&hKey);

  bLoggingDeveloper        =   regKVLoggingDeveloper       .getData (&hKey);

  bLinearFontAlpha         =   regKVLinearFontAlpha        .getData (&hKey);

  if (regKVPatreon.hasData(&hKey))
    bPatreon               =   regKVPatreon                .getData (&hKey);

  if (regKV99thPercentileMaxCLL.hasData(&hKey))
    b99thPercentileMaxCLL  =   regKV99thPercentileMaxCLL   .getData (&hKey);

  // Warnings
  bWarningRTSS             =   regKVWarningRTSS            .getData (&hKey);

  if (regKVControllers.hasData(&hKeySKInput))
    bControllers                = regKVControllers                  .getData (&hKeySKInput) != 0;

  if (regKVControllerIdlePowerOffTimeOut.hasData(&hKeySKInput))
    skinput.dwIdleTimeoutInSecs = regKVControllerIdlePowerOffTimeOut.getData (&hKeySKInput);

  if (regKVControllerScreenSaverChord.hasData(&hKeySKInput))
    skinput.dwScreenSaverChord  = regKVControllerScreenSaverChord   .getData (&hKeySKInput) != 0;

  if (regKVControllerPowerOffChord.hasData(&hKeySKInput))
    skinput.dwPowerOffChord     = regKVControllerPowerOffChord      .getData (&hKeySKInput) != 0;

  if (regKVControllerGamepadsDeactivateScreenSaver.hasData(&hKeySKInput))
    skinput.dwGamepadsDeactivateScreenSaver
                                = regKVControllerGamepadsDeactivateScreenSaver
                                                                    .getData (&hKeySKInput) != 0;

  // Keybindings
  // All keybindings must first read the data from the registry,
  //   then parse the human_readable data through .parse()

  if (regKVHotkeyToggleHDRDisplay.hasData(&hKey))
    kbToggleHDRDisplay.pending.human_readable = regKVHotkeyToggleHDRDisplay.getData (&hKey);

  if (regKVHotkeyStartService.hasData(&hKey))
    kbStartService.pending.human_readable     = regKVHotkeyStartService.getData (&hKey);

  // Parse registry/default keybinding
  kbToggleHDRDisplay.pending.parse();
  kbStartService    .pending.parse();

  // Apply changes
  kbToggleHDRDisplay.applyChanges ();
  kbStartService    .applyChanges ();

  if (hKey != nullptr)
    RegCloseKey (hKey);

  // Windows stuff

  // SKIFdrv install location
  if (regKVSKIFdrvLocation.hasData())
    wsSKIFdrvLocation      =   regKVSKIFdrvLocation        .getData ( );

  // App registration
  if (regKVAppRegistration.hasData())
    wsAppRegistration      =   regKVAppRegistration        .getData ( );

  // Notification duration
  if (regKVNotificationsDuration.hasData())
    iNotificationsDuration =   regKVNotificationsDuration  .getData ( );
  iNotificationsDuration *= 1000; // Convert from seconds to milliseconds

  // Are we currently using a dark or light theme?
  switch (iStyle)
  {
  case 4: // UIStyle_ImGui_Dark
  case 3: // UIStyle_ImGui_Classic
  case 1: // UIStyle_SKIF_Dark
    break;
  case 2: // UIStyle_SKIF_Light
    _StyleLightMode = true;
    break;
  case 0: // UIStyle_Dynamic
  default:
    if (regKVWindowUseLightTheme.hasData())
      _StyleLightMode      =   regKVWindowUseLightTheme    .getData ( ) != 0;
  }
}