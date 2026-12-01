
#include <stores/SKIF/skiv_library.h>
#include <utility/fsutil.h>
#include <utility/registry.h>
#include <utility/utility.h>

// When the library was populated last (library worker): -1 = not yet
static std::atomic <int> s_available = -1;

static std::wstring
SKIF_SKIV_GetPath (void)
{
  static SKIF_CommonPathsCache& _path_cache = SKIF_CommonPathsCache::GetInstance ( );

  return SK_FormatStringW (LR"(%ws\SKIV.exe)", _path_cache.specialk_install);
}

bool
SKIF_SKIV_IsAvailable (void)
{
  return (PathFileExistsW (SKIF_SKIV_GetPath ( ).c_str ( )) != FALSE);
}

bool
SKIF_SKIV_HasChanged (void)
{
  const int last = s_available.load ( );

  return (last != -1 && (last == 1) != SKIF_SKIV_IsAvailable ( ));
}

std::wstring
SKIF_SKIV_GetScreenshotsFolder (void)
{
  static SKIF_RegistrySettings& _registry = SKIF_RegistrySettings::GetInstance ( );

  // Only set if the folder was changed in SKIV's settings. Read each time, as SKIV can change it at any time.
  if (_registry.regKVSKIVScreenshots.hasData ( ))
    return _registry.regKVSKIVScreenshots.getData ( );

  // The default
  std::wstring path;
  PWSTR        pwszPictures = nullptr;

  if (SUCCEEDED (SHGetKnownFolderPath (FOLDERID_Pictures, KF_FLAG_DONT_VERIFY, nullptr, &pwszPictures)))
    path = SKIF_Util_NormalizeFullPath (std::wstring (pwszPictures) + LR"(\Special K\SKIV\)");

  CoTaskMemFree (pwszPictures);

  return path;
}

void
SKIF_SKIV_AddTo (app_list_t& apps)
{
  static SKIF_CommonPathsCache& _path_cache = SKIF_CommonPathsCache::GetInstance ( );

  const bool available = SKIF_SKIV_IsAvailable ( );

  s_available.store (available ? 1 : 0);

  if (! available)
    return;

  app_record_skiv_s record (SKIF_SKIV_APPID);

  record.id                = SKIF_SKIV_APPID;
  record.store             = app_record_s::Store::Custom;
  record.store_utf8        = "Custom";
  record.names.normal      = SKIF_SKIV_NAME;
  record.names.clean       = SKIF_SKIV_NAME;
  record.names.original    = SKIF_SKIV_NAME;
  record.names.alias       = SKIF_SKIV_ALIAS;
  record.install_dir       = _path_cache.specialk_install;
  record._status.installed = true;

  app_record_s::launch_config_s lc;
  lc.id              = 0;
  lc.valid           = 1;
  lc.executable      = L"SKIV.exe";
  lc.executable_path = SKIF_SKIV_GetPath ( );
  lc.install_dir     = record.install_dir;
  lc.working_dir     = record.install_dir;

  record.launch_configs.emplace (0, lc);

  const std::wstring version = SKIF_Util_GetFileVersion (lc.executable_path.c_str ( ));

  if (! version.empty ( ))
    record.ui.label_version = "v " + SK_WideCharToUTF8 (version);

  record.ui.pcgw      = record.GetPCGamingWikiURL ( );
  record.ui.sgdbGrids = record.GetSteamGridDBURL  (false);
  record.ui.sgdbIcons = record.GetSteamGridDBURL  (true);

  apps.emplace_back (SKIF_SKIV_NAME, std::make_unique <app_record_skiv_s> (std::move (record)));
}

void
app_record_skiv_s::Launch (const launch_context_s& ctx)
{
  SKIF_Util_CreateProcess (ctx.config->getExecutableFullPath ( ), L"", ctx.config->getWorkOrExeDirectory ( ));
}

std::wstring
app_record_skiv_s::GetStoreAssetDirectory (void) const
{
  static SKIF_CommonPathsCache& _path_cache = SKIF_CommonPathsCache::GetInstance ( );

  return SK_FormatStringW (LR"(%ws\Assets\Custom\SKIV\)", _path_cache.specialk_userdata);
}
