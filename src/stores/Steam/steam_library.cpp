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

#include <stores/steam/steam_library.h>
#include <utility/registry.h>
#include <utility/igdb.h>
#include <utility/utility.h>
#include <stores/Steam/apps_ignore.h>
#include <vdf_parser.hpp>
#include <utility/fsutil.h>
#include <stores/Steam/vdf.h>

#include <fstream>
#include <filesystem>
#include <regex>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <condition_variable>
#include <deque>
#include <thread>
#include <chrono>
#include <utility/injection.h>
#include <nlohmann/json.hpp>

#include <utility/games.h>
#include <utility/skif_imgui.h>
#include <SKIF.h>
#include <fonts/fa_621.h>
#include <fonts/fa_621b.h>

// Last, as it defines short macros such as _ ( )
#include <utility/l10n.h>

// Steam client state (declared in steam_library.h)
bool steamRunning  = false;
bool steamFallback = false;

// Steam-store entries in the app list are always app_record_steam_s
static app_record_steam_s*
AsSteamRecord (app_entry_t& app)
{
  return static_cast <app_record_steam_s*> (app.second.get ( ));
}

std::unique_ptr <skValveDataFile> appinfo = nullptr;

SteamId3_t g_SteamUserID      = 0;
DWORD      g_dwSteamProcessID = 0;

// This is used to indicate to the main thread whether appmanifest files have
//   been parsed by the child thread or not yet.
// This is a critical optimization as it ensures the main thread isn't parsing
//   the Steam libraries the first time around.
std::atomic<bool> g_SteamLibrariesParsed = false;

#define MAX_STEAM_LIBRARIES 16

extern std::atomic<int> SKIF_FrameCount;

CRITICAL_SECTION VFSManifestSection;

// Thread safety is backed by the VFSManifestSection critical section
struct {
  int                 frame_last_scanned = 0; // 0 == not initialized nor scanned
  SKIF_DirectoryWatch watch;
  SK_VirtualFS        manifest_vfs;
  DWORD               signaled = 0;
  int                 count    = 0;
  wchar_t             path [MAX_PATH + 2] = { };
  UINT_PTR            timer;

  // A library on a network drive (e.g. a NAS) is listed on a thread of its own (see _ScanNetworkLibraryAsync), as
  //   listing it while its server cannot be reached waits for the connection to time out (~20 seconds)
  bool                network         = false;
  bool                network_fresh   = false; // Listed by that thread, which asked for the library to be refreshed
  std::atomic <bool>  network_scanning = false;
} static steam_libraries[MAX_STEAM_LIBRARIES];

// Helper function used to perform a case insensitive search of tyti::vdf::objects
static std::shared_ptr <tyti::vdf::object>
SKIF_VDF_ciSearch (const std::string value, const std::unordered_map <std::string, std::shared_ptr<tyti::vdf::object>>* map)
{
  for (auto& child : *map)
  {
    if (SKIF_Util_StrEqualsI (child.first, value))
      return child.second;
  }

  return nullptr;
}

int
SK_VFS_ScanTree ( SK_VirtualFS::vfsNode* pVFSRoot,
                                wchar_t* wszDir,
                                wchar_t* wszPattern,
                                    int  max_depth,
                                    int      depth,
                  SK_VirtualFS::vfsNode* pVFSImmutableRoot )
{
  if (pVFSRoot == nullptr)
    return 0;

  if (pVFSImmutableRoot == nullptr)
      pVFSImmutableRoot = pVFSRoot;

  if (depth > max_depth)
    return 0;

  int        found                  = 0;
  wchar_t    wszPath [MAX_PATH + 2] = { };
  _swprintf (wszPath, LR"(%s\%s)", wszDir, wszPattern);

  WIN32_FIND_DATA ffd         = { };
  HANDLE          hFind       =
    FindFirstFileExW (wszPath, FindExInfoBasic, &ffd, FindExSearchNameMatch, NULL, NULL);

  if (hFind == INVALID_HANDLE_VALUE) { return 0; }

  // 2023-12-22: Added the input directory as parent directory for all files
  pVFSRoot = pVFSImmutableRoot->addDirectory (wszDir);

  do
  {
    if ( wcscmp (ffd.cFileName, L".")  == 0 ||
         wcscmp (ffd.cFileName, L"..") == 0 )
    {
      continue;
    }

    if (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
    {
       wchar_t   wszDescend [MAX_PATH + 2] = { };
      _swprintf (wszDescend, LR"(%s\%s)", wszDir, ffd.cFileName);

      if (! pVFSImmutableRoot->containsDirectory (wszDescend))
      {
        auto* child =
          pVFSImmutableRoot->addDirectory (wszDescend);

        found +=
          SK_VFS_ScanTree (child, wszDescend, L"*", max_depth, depth + 1, pVFSImmutableRoot);
      }
    }

    else
    {

#ifdef _DEBUG
      SK_VirtualFS::File* pFile =
#endif

        pVFSRoot->addFile (ffd.cFileName);

#ifdef _DEBUG
      PLOG_VERBOSE << pFile->getFullPath ();
#endif

      ++found;
    }
  } while (FindNextFile (hFind, &ffd));

  FindClose (hFind);

  return found;
}

#pragma region Manifest cache

// Reading a manifest takes a few file system calls: round trips on a network drive (e.g. a NAS), seeks on a mechanical
//   hard drive, which add up with hundreds of games (e.g. downloads that are queued). So the contents of the manifests of
//     all Steam libraries are cached in Assets\Cache\SteamManifests.json, keyed on the manifest's path, size and time of
//       its last change, as listed when the library is scanned (the same listing that finds them, see
//         _ScanManifests): a manifest that is unchanged since is not opened again. Steam rewrites a manifest as a
//           download progresses, which changes its time, so that one is read again.
//
//   { "version": 1, "manifests": { "<path, lowercase>": { "size": n, "time": <FILETIME>, "data": "<contents>" } } }
namespace
{
  struct manifest_stamp_s {
    uint64_t size = 0;
    uint64_t time = 0; // FILETIME of the last write
  };

  struct manifest_cache_entry_s {
    uint64_t    size = 0;
    uint64_t    time = 0;
    std::string data;
  };

  constexpr const wchar_t* MANIFEST_CACHE_FILE    = L"SteamManifests.json";
  constexpr int            MANIFEST_CACHE_VERSION = 1;

  std::mutex                                                s_manifestMutex;
  std::unordered_map <std::wstring, manifest_stamp_s>       s_manifestStamps; // Manifests of the libraries, from their latest listing
  std::unordered_map <std::wstring, manifest_cache_entry_s> s_manifestCache;
  bool                                                      s_manifestCacheLoaded = false;
  bool                                                      s_manifestCacheDirty  = false;
  uint32_t                                                  s_manifestHits        = 0; // Since the last save
  uint32_t                                                  s_manifestReads       = 0;

  // The cache is JSON, which only holds valid UTF-8 (nlohmann::json throws on anything else when writing it)
  bool
  _IsValidUTF8 (std::string_view text)
  {
    size_t i = 0;

    while (i < text.size ( ))
    {
      const unsigned char ch = static_cast <unsigned char> (text [i]);
      size_t extra = 0;

      if      (ch < 0x80)           extra = 0;
      else if ((ch & 0xE0) == 0xC0) extra = 1;
      else if ((ch & 0xF0) == 0xE0) extra = 2;
      else if ((ch & 0xF8) == 0xF0) extra = 3;
      else                          return false;

      // Its continuation bytes must all be there
      if (i + extra >= text.size ( ))
        return false;

      for (size_t j = 1; j <= extra; j++)
        if ((static_cast <unsigned char> (text [i + j]) & 0xC0) != 0x80)
          return false;

      i += extra + 1;
    }

    return true;
  }

  // Under s_manifestMutex
  void
  _LoadManifestCache (void)
  {
    if (s_manifestCacheLoaded)
      return;

    s_manifestCacheLoaded = true;

    nlohmann::json json = SKIF_Library_ReadCache (MANIFEST_CACHE_FILE);

    // value ( ) throws if a key has another type (a damaged cache file): the manifests are then read again
    try {
      if (! json.is_object ( ) || json.value ("version", 0) != MANIFEST_CACHE_VERSION ||
          ! json.contains ("manifests") || ! json ["manifests"].is_object ( ))
        return;

      for (const auto& [key, item] : json ["manifests"].items ( ))
      {
        if (! item.is_object ( ) || ! item.contains ("data") || ! item ["data"].is_string ( ))
          continue;

        manifest_cache_entry_s entry;
        entry.size = item.value ("size", uint64_t (0));
        entry.time = item.value ("time", uint64_t (0));
        entry.data = item ["data"].get <std::string> ( );

        if (! entry.data.empty ( ))
          s_manifestCache.emplace (SK_UTF8ToWideChar (key), std::move (entry));
      }
    }

    catch (const std::exception& e)
    {
      PLOG_WARNING << "Ignoring the damaged Steam manifest cache: " << e.what ( );
      s_manifestCache.clear ( );
      return;
    }

    PLOG_VERBOSE << "Steam manifest cache: loaded " << s_manifestCache.size ( ) << " manifests.";
  }

  // A library (its steamapps folder): its manifests, added to the library's VFS as SK_VFS_ScanTree ( ) does, and the
  //   size and time of each from the same listing (for the cache). Replaces what was listed for the library before.
  //     Returns how many manifests it has.
  // The manifests of a library as listed (only file system calls, so it can run on any thread)
  struct manifest_listing_s {
    std::vector <std::wstring>                          files;   // File names
    std::unordered_map <std::wstring, manifest_stamp_s> stamps;  // Full path (lowercase): size and time
    DWORD                                               error  = ERROR_SUCCESS; // Why the folder could not be listed
  };

  manifest_listing_s
  _ListManifests (const wchar_t* steamapps)
  {
    const std::wstring folder = steamapps;
    const std::wstring prefix = SKIF_Util_ToLowerW (folder) + L"\\";

    manifest_listing_s listing;

    WIN32_FIND_DATAW ffd   = { };
    HANDLE           hFind = FindFirstFileExW ((folder + LR"(\appmanifest_*.acf)").c_str ( ), FindExInfoBasic, &ffd,
                                               FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);

    if (hFind != INVALID_HANDLE_VALUE)
    {
      do
      {
        if (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
          continue;

        listing.files.emplace_back (ffd.cFileName);

        manifest_stamp_s stamp;
        stamp.size = (static_cast <uint64_t> (ffd.nFileSizeHigh)                 << 32) | ffd.nFileSizeLow;
        stamp.time = (static_cast <uint64_t> (ffd.ftLastWriteTime.dwHighDateTime) << 32) | ffd.ftLastWriteTime.dwLowDateTime;

        listing.stamps.emplace (prefix + SKIF_Util_ToLowerW (ffd.cFileName), stamp);
      } while (FindNextFileW (hFind, &ffd));

      FindClose (hFind);
    }

    // No manifests (ERROR_FILE_NOT_FOUND) is not an error
    else if (DWORD error = GetLastError ( ); error != ERROR_FILE_NOT_FOUND)
      listing.error = error;

    return listing;
  }

  // Adds a listing to the library's VFS as SK_VFS_ScanTree ( ) does, and the size and time of each manifest (for the
  //   cache), replacing what was listed for the library before. Returns how many manifests it has.
  int
  _ApplyManifests (SK_VirtualFS::vfsNode* pVFSRoot, const wchar_t* steamapps, manifest_listing_s& listing)
  {
    const std::wstring prefix = SKIF_Util_ToLowerW (std::wstring (steamapps)) + L"\\";

    if (! listing.files.empty ( ))
    {
      // As SK_VFS_ScanTree ( ): the folder (by its full path) under the root, the manifests in it
      SK_VirtualFS::vfsNode* pFolder = pVFSRoot->addDirectory (steamapps);

      for (const auto& file : listing.files)
        pFolder->addFile (file.c_str ( ));
    }

    std::scoped_lock lock (s_manifestMutex);

    for (auto it = s_manifestStamps.begin ( ); it != s_manifestStamps.end ( ); )
      it = (it->first.starts_with (prefix)) ? s_manifestStamps.erase (it) : std::next (it);

    s_manifestStamps.merge (listing.stamps);

    return static_cast <int> (listing.files.size ( ));
  }

  int
  _ScanManifests (SK_VirtualFS::vfsNode* pVFSRoot, const wchar_t* steamapps)
  {
    manifest_listing_s listing = _ListManifests (steamapps);

    return _ApplyManifests (pVFSRoot, steamapps, listing);
  }

  // The cached contents of a manifest, if it is unchanged since it was cached
  bool
  _GetCachedManifest (const std::wstring& path, std::string& data)
  {
    const std::wstring key = SKIF_Util_ToLowerW (path);

    std::scoped_lock lock (s_manifestMutex);

    auto stamp = s_manifestStamps.find (key);

    if (stamp == s_manifestStamps.end ( ))
      return false;

    _LoadManifestCache ( );

    auto entry = s_manifestCache.find (key);

    if (entry == s_manifestCache.end ( ) || entry->second.size != stamp->second.size || entry->second.time != stamp->second.time)
    {
      s_manifestReads++;
      return false;
    }

    s_manifestHits++;
    data = entry->second.data;

    return true;
  }

  // Caches a manifest that was just read (with its size and time as listed)
  void
  _CacheManifest (const std::wstring& path, const std::string& data)
  {
    const std::wstring key = SKIF_Util_ToLowerW (path);

    std::scoped_lock lock (s_manifestMutex);

    auto stamp = s_manifestStamps.find (key);

    if (stamp == s_manifestStamps.end ( ) || data.empty ( ) || ! _IsValidUTF8 (data))
      return;

    _LoadManifestCache ( );

    // Its size and time as listed: had Steam written it after the listing, the next listing differs and it is read again
    s_manifestCache [key] = { stamp->second.size, stamp->second.time, data };
    s_manifestCacheDirty  = true;
  }
}

void
SKIF_Steam_SaveManifestCache (void)
{
  std::scoped_lock lock (s_manifestMutex);

  if (s_manifestHits + s_manifestReads > 0)
    PLOG_DEBUG << "Steam manifest cache: " << s_manifestHits << " of " << (s_manifestHits + s_manifestReads)
               << " Steam manifests came from the cache.";

  s_manifestHits  = 0;
  s_manifestReads = 0;

  // Nothing listed (no Steam libraries, or Steam was not scanned): keep the file as it is
  if (s_manifestStamps.empty ( ) || ! s_manifestCacheLoaded)
    return;

  // The folders that were listed. A library on a network drive that could not be listed (its server could not be
  //   reached, or it is still being listed, see _ScanNetworkLibraryAsync) keeps its manifests for when it can be.
  std::unordered_set <std::wstring_view> listedFolders;

  for (const auto& [key, stamp] : s_manifestStamps)
    listedFolders.insert (std::wstring_view (key).substr (0, key.rfind (L'\\')));

  auto _IsUnlistedNetworkFolder = [&](const std::wstring& key) -> bool
  {
    return (listedFolders.count (std::wstring_view (key).substr (0, key.rfind (L'\\'))) == 0 && SKIF_Util_IsNetworkPath (key));
  };

  // Manifests that are gone (e.g. uninstalled games) are dropped
  for (auto it = s_manifestCache.begin ( ); it != s_manifestCache.end ( ); )
  {
    if (s_manifestStamps.count (it->first) == 0 && ! _IsUnlistedNetworkFolder (it->first))
    {
      it = s_manifestCache.erase (it);
      s_manifestCacheDirty = true;
    }

    else
      ++it;
  }

  if (! s_manifestCacheDirty)
    return;

  nlohmann::json manifests = nlohmann::json::object ( );

  for (const auto& [key, entry] : s_manifestCache)
    manifests [SK_WideCharToUTF8 (key)] = { { "size", entry.size }, { "time", entry.time }, { "data", entry.data } };

  SKIF_Library_WriteCache (MANIFEST_CACHE_FILE, {
    { "version",   MANIFEST_CACHE_VERSION },
    { "manifests", std::move (manifests) }
  });

  s_manifestCacheDirty = false;
}

#pragma endregion

std::string
SK_GetManifestContentsForAppID (app_record_steam_s *app)
{
  //PLOG_VERBOSE << "Steam AppID: " << appid;

  // Per thread: the library worker reads manifests on several threads at once
  static thread_local AppId_t     manifest_id = 0;
  static thread_local std::string manifest;

  if (! app->steam.manifest_data.empty())
    return app->steam.manifest_data;

  if (manifest_id == app->id && (! manifest.empty ()))
    return manifest;

  bool found = false;
  wchar_t    wszManifestFullPath [MAX_PATH + 2] = { };

  // Known from the library scan (SKIF_Steam_GetInstalledAppIDs): open it directly
  if (! app->steam.manifest_path.empty () && app->steam.manifest_path != L"<InvalidPath>")
  {
    wcsncpy_s (wszManifestFullPath,  MAX_PATH,
       app->steam.manifest_path.c_str(), _TRUNCATE
    );

    // Not checked first: opening it (below) fails just the same if it is gone, and on a network drive each check is a
    //   round trip of its own
    found = true;
  }

  // Otherwise look for it in the Steam libraries
  if (! found)
  {
    steam_library_t* steam_lib_paths = nullptr;
    int              steam_libs      = SK_Steam_GetLibraries (&steam_lib_paths);

    if (! steam_lib_paths)
      return "";

    if (steam_libs != 0)
    {
      EnterCriticalSection (&VFSManifestSection);

      for (int i = 0; i < steam_libs; i++)
      {
        auto& library =
          steam_libraries[i];

        SK_VirtualFS::vfsNode* pFolder =
          library.manifest_vfs;

        wchar_t    wszManifest [MAX_PATH + 2] = { };
        swprintf ( wszManifest, MAX_PATH,
                     LR"(appmanifest_%u.acf)",
                              app->id );

        // This will really only iterate once, over [0]...
        for (const auto& folder : pFolder->children)
        {
          if (folder.second->containsFile (wszManifest))
          {
            auto* file =
              folder.second->children[wszManifest];

            wcsncpy_s (wszManifestFullPath,  MAX_PATH,
               file->getFullPath().c_str(), _TRUNCATE
            );

            found = true;
            break;
          }
        }

        if (found)
          break;
      }

      LeaveCriticalSection (&VFSManifestSection);
    }
  }

  // Unchanged since it was cached (see SKIF_Steam_SaveManifestCache)
  if (found)
  {
    if (std::string cached; _GetCachedManifest (wszManifestFullPath, cached))
    {
      manifest    = std::move (cached);
      manifest_id = app->id;

      app->steam.manifest_data = manifest;
      app->steam.manifest_path = wszManifestFullPath;
      return app->steam.manifest_data;
    }
  }

  if (found)
  {
    // When opening an existing file, the CreateFile function performs the following actions:
    // [...] and ignores any file attributes (FILE_ATTRIBUTE_*) specified by dwFlagsAndAttributes.
    CHandle hManifest (
      CreateFileW ( wszManifestFullPath,
                      GENERIC_READ,
                        FILE_SHARE_READ | FILE_SHARE_WRITE,
                          nullptr,        OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL, // GetFileAttributesW (wszManifestFullPath)
                              nullptr ) );

    if (hManifest != INVALID_HANDLE_VALUE)
    {
      //PLOG_VERBOSE << "Reading " << wszManifest;

      DWORD dwSizeHigh = 0,
            dwRead     = 0,
            dwSize     =
        GetFileSize (hManifest, &dwSizeHigh);

      auto szManifestData =
        std::make_unique <char []> (
          std::size_t (dwSize) + std::size_t (1)
        );
      auto manifest_data =
        szManifestData.get ();

      if (! manifest_data)
        return "";

      const bool bRead =
        ReadFile ( hManifest,
                      manifest_data,
                        dwSize,
                      &dwRead,
                          nullptr );

      if (bRead && dwRead)
      {
        manifest =
          std::move (manifest_data);

        manifest_id = app->id;

        app->steam.manifest_data = manifest;
        app->steam.manifest_path = wszManifestFullPath;

        _CacheManifest (wszManifestFullPath, manifest);

        return app->steam.manifest_data;
      }
    }
  }

  app->steam.manifest_data =  "<InvalidData>";
  app->steam.manifest_path = L"<InvalidPath>";

  return "";
}


std::string
SKIF_Steam_GetUserConfigStore (SteamId3_t userid, ConfigStore config)
{
  static SteamId3_t  cachedUser  [ConfigStore_ALL] = { };
  static std::string cachedConfig[ConfigStore_ALL];
  const  wchar_t*    pathFormats [ConfigStore_ALL] = {
     LR"(%s\userdata\%i\config\localconfig.vdf)",   // ConfigStore_UserLocal
     LR"(%s\userdata\%i\7\remote\sharedconfig.vdf)" // ConfigStore_UserRoaming... AppID 7 == Steam Client
  };

  if (cachedUser[config] == userid && (! cachedConfig[config].empty()))
    return cachedConfig[config];

  // AppID: 7 == Steam Client
  wchar_t    wszConfig [MAX_PATH + 2] = { };
  swprintf ( wszConfig, MAX_PATH,
              pathFormats[config],
              SK_GetSteamDir ( ),
                        userid );

  if (wszConfig[0] == L'\0')
    return cachedConfig[config];


  // When opening an existing file, the CreateFile function performs the following actions:
  // [...] and ignores any file attributes (FILE_ATTRIBUTE_*) specified by dwFlagsAndAttributes.
  CHandle hConfig (
    CreateFileW (wszConfig,
                   GENERIC_READ,
                     FILE_SHARE_READ | FILE_SHARE_WRITE,
                       nullptr,        OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL, // GetFileAttributesW (wszConfig)
                           nullptr ) );

  if (hConfig != INVALID_HANDLE_VALUE)
  {
    //PLOG_VERBOSE << "Reading " << wszLocalConfig;

    DWORD dwSizeHigh = 0,
          dwRead     = 0,
          dwSize     =
     GetFileSize (hConfig, &dwSizeHigh);

    auto szConfigData =
      std::make_unique <char []> (
        std::size_t (dwSize) + std::size_t (1)
      );
    auto Config_data =
       szConfigData.get ();

    if (! Config_data)
      return "";

    const bool bRead =
      ReadFile (hConfig,
                  Config_data,
                     dwSize,
                    &dwRead,
                       nullptr );

    if (bRead && dwRead)
    {
      cachedConfig[config] =
        std::move (Config_data);

      cachedUser[config] = userid;

      return
        cachedConfig[config];
    }
  }

  return cachedConfig[config];
}

// Wide, like SKIF_Steam_GetUserConfigStore ( ): std::ifstream reads a narrow path in the system code page (not UTF-8),
//   so a Steam folder with non-ASCII characters could not be opened through a UTF-8 path
std::wstring
SKIF_Steam_GetUserConfigStorePath (SteamId3_t userid, ConfigStore config)
{
  const  wchar_t* pathFormats [ConfigStore_ALL] = {
     LR"(%s\userdata\%i\config\localconfig.vdf)",   // ConfigStore_UserLocal
     LR"(%s\userdata\%i\7\remote\sharedconfig.vdf)" // ConfigStore_UserRoaming... AppID 7 == Steam Client
  };

  wchar_t wszConfig [MAX_PATH + 2] = { };
  swprintf ( wszConfig, MAX_PATH,
                pathFormats[config],
              SK_GetSteamDir ( ),
                        userid );

  return wszConfig;
}

const wchar_t*
SK_GetSteamDir (void)
{
  static wchar_t
       wszSteamPath [MAX_PATH + 2] = { };
  if (*wszSteamPath == L'\0')
  {
    // Don't keep querying the registry if Steam is not installed
    wszSteamPath [0] = L'?';

    DWORD     len    =      MAX_PATH;

    // Rely on HKCU path first and foremost
    LSTATUS   status =
      RegGetValueW ( HKEY_CURRENT_USER,
                       LR"(SOFTWARE\Valve\Steam\)",
                                        L"SteamPath",
                         RRF_RT_REG_SZ,
                           nullptr,
                             wszSteamPath,
                               (LPDWORD)&len );

    // Use the HKCU path if it exists
    if (status == ERROR_SUCCESS && PathFileExists (wszSteamPath))
      return wszSteamPath;

    std::fill (std::begin (wszSteamPath), std::end(wszSteamPath), L'\0');

    // In case of issues with the HKCU path, try the HKLM path
    status =
      RegGetValueW ( HKEY_LOCAL_MACHINE,
                        LR"(SOFTWARE\Valve\Steam\)",
                                        L"InstallPath",
                          RRF_RT_REG_SZ | RRF_SUBKEY_WOW6432KEY, // Steam stores this path in the Wow6432Node key
                            nullptr,
                              wszSteamPath,
                                (LPDWORD)&len );

    if (status == ERROR_SUCCESS)
      return wszSteamPath;

    return L"";
  }

  return wszSteamPath;
}

const char*
SK_GetSteamDirUTF8 (void)
{
  static char
       szSteamPath [MAX_PATH + 2] = { };
  if (*szSteamPath == L'\0')
    strncpy_s (szSteamPath, SK_WideCharToUTF8 (SK_GetSteamDir()).data(), MAX_PATH);

  return szSteamPath;
}

int
SK_Steam_GetLibraries (steam_library_t** ppLibraries)
{
  static bool            scanned_libs = false;
  static int             steam_libs   = 0;
  static steam_library_t steam_lib_paths [MAX_STEAM_LIBRARIES] = { };

  static const wchar_t* wszSteamPath;

  if (! scanned_libs)
  {
    wszSteamPath =
      SK_GetSteamDir ();

    if (wszSteamPath != nullptr)
    {
      PLOG_VERBOSE << "Steam Install Folder : " << std::wstring(wszSteamPath);

      wchar_t wszLibraryFolders [MAX_PATH + 2] = { };

      // Old: \steamapps\libraryfolders.vdf
      // New:    \config\libraryfolders.vdf
      lstrcpyW (wszLibraryFolders, wszSteamPath);
      lstrcatW (wszLibraryFolders, LR"(\config\libraryfolders.vdf)");

      // Some Steam installs still relies on the old file apparently,
      //   so if the new file does not exist we need to use the old one.
      if (! PathFileExists (wszLibraryFolders))
      {
        lstrcpyW (wszLibraryFolders, wszSteamPath);
        lstrcatW (wszLibraryFolders, LR"(\steamapps\libraryfolders.vdf)");
      }

      PLOG_VERBOSE << "Steam Library VDF    : " << std::wstring(wszLibraryFolders);

      // When opening an existing file, the CreateFile function performs the following actions:
      // [...] and ignores any file attributes (FILE_ATTRIBUTE_*) specified by dwFlagsAndAttributes.
      CHandle hLibFolders (
        CreateFileW ( wszLibraryFolders,
                        GENERIC_READ,
                          FILE_SHARE_READ | FILE_SHARE_WRITE,
                            nullptr,        OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, // GetFileAttributesW (wszLibraryFolders)
                                nullptr ) );

      if (hLibFolders != INVALID_HANDLE_VALUE)
      {
        DWORD dwSizeHigh = 0,
              dwRead     = 0,
              dwSize     =
         GetFileSize (hLibFolders, &dwSizeHigh);

        std::unique_ptr <char []>
          local_data;
        char*   data = nullptr;

        local_data =
          std::make_unique <char []> (static_cast<size_t>(dwSize) + 4u);
              data = local_data.get ();

        if (data == nullptr)
          return steam_libs;

        dwRead = dwSize;

        if (ReadFile (hLibFolders, data, dwSize, &dwRead, nullptr))
        {
          data [dwSize] = '\0';

          for (int i = 1; i < MAX_STEAM_LIBRARIES - 1; i++)
          {
            // Old libraryfolders.vdf format
            std::wstring lib_path =
              SK_Steam_KeyValues::getValueAsUTF16 (
                data, { "LibraryFolders" }, std::to_string (i)
              );

            if (lib_path.empty ())
            {
              // New (July 2021) libraryfolders.vdf format
              lib_path =
                SK_Steam_KeyValues::getValueAsUTF16 (
                  data, { "LibraryFolders", std::to_string (i) }, "path"
                );
            }

            if (! lib_path.empty ())
            {
              lib_path = SKIF_Util_NormalizeFullPath (lib_path);

              wcsncpy_s (
                (wchar_t *)steam_lib_paths [steam_libs++], MAX_PATH,
                                 lib_path.c_str (),       _TRUNCATE );
            }

            else
              break;
          }
        }
      }

      // Finally, add the default Steam library
      wcsncpy_s ( (wchar_t *)steam_lib_paths [steam_libs++],
                                               MAX_PATH,
                          wszSteamPath,       _TRUNCATE );

      for (int i = 0; i < steam_libs; i++)
        PLOG_VERBOSE << "Steam Library [" << i << "]    : " << std::wstring(steam_lib_paths[i]);
    }

    scanned_libs = true;
  }

  if (ppLibraries != nullptr)
    *ppLibraries = steam_lib_paths;

  return steam_libs;
}

std::string
SK_UseManifestToGetAppName (app_record_steam_s *app)
{
  //PLOG_VERBOSE << "Steam AppID: " << appid;

  if (app->steam.manifest_data.empty())
      app->steam.manifest_data =
        SK_GetManifestContentsForAppID (app);

  if (! app->steam.manifest_data.empty ())
  {
    //PLOG_VERBOSE << "Parsing manifest for AppID: " << app->id;

    std::string app_name =
      SK_Steam_KeyValues::getValue (
        app->steam.manifest_data, { "AppState" }, "name"
      );

    if (! app_name.empty ())
    {
      return app_name;
    }
  }

  return "";
}

std::string
SK_UseManifestToGetCurrentBranch (app_record_steam_s *app)
{
  if (app->steam.manifest_data.empty())
      app->steam.manifest_data =
        SK_GetManifestContentsForAppID (app);

  if (! app->steam.manifest_data.empty ())
  {
    std::string branch =
      SK_Steam_KeyValues::getValue (
        app->steam.manifest_data, { "AppState", "UserConfig" }, "BetaKey"
      );

    if (! branch.empty ())
    {
      return branch;
    }
  }

  return "";
}

std::string
SKIF_Steam_GetLaunchOptions (AppId_t appid, SteamId3_t userid , app_record_steam_s *app)
{
  // Clear values
  app->steam.local.launch_option.clear();

  // Implementation using the ValveFileVDF project
  std::ifstream file (SKIF_Steam_GetUserConfigStorePath (userid, ConfigStore_UserLocal));

  if (file.is_open())
  {
    try
    {
      auto user_localconfig = tyti::vdf::read(file);
      file.close();

      if (user_localconfig.childs.size() > 0)
      {
        // LaunchOptions is tracked at "UserLocalConfigStore" -> "Software" -> "valve" -> "Steam" -> "apps" -> "<app-id>" -> "LaunchOptions"

        std::shared_ptr <tyti::vdf::object>
                                         apps_localconfig = SKIF_VDF_ciSearch ("Software", &user_localconfig.childs);
        if (apps_localconfig != nullptr) apps_localconfig = SKIF_VDF_ciSearch ("Valve",    &apps_localconfig->childs);
        if (apps_localconfig != nullptr) apps_localconfig = SKIF_VDF_ciSearch ("Steam",    &apps_localconfig->childs);
        if (apps_localconfig != nullptr) apps_localconfig = SKIF_VDF_ciSearch ("Apps",     &apps_localconfig->childs);

        /* case sensitive -- cannot be used
        auto& apps_localconfig =
          user_localconfig.
            childs.at("Software") ->
              childs.at("valve")  ->
                childs.at("Steam")->
                  childs.at("apps");
        */

        if (apps_localconfig != nullptr &&
            apps_localconfig->childs.size() > 0)
        {
          auto lc_app = apps_localconfig->childs.find(std::to_string(appid));
          if (lc_app != apps_localconfig->childs.end())
          {
            auto& attribs = lc_app->second->attribs;

            if (! attribs.empty() && attribs.count("LaunchOptions") > 0)
            {
              // Also updates the copy
              if (app != nullptr)
                app->steam.local.launch_option = attribs.at("LaunchOptions");

              return attribs.at("LaunchOptions");
            }
          }
        }
      }
    }

    // I don't expect this to throw any std::out_of_range exceptions any more
    //   but one can never be too sure when it comes to data structures like these.
    //     - Aemony
    catch (const std::exception& e)
    {
      UNREFERENCED_PARAMETER(e);
    }
  }

  return "";
}

// The values SKIF_Steam_PreloadUserLocalConfig ( ) uses from localconfig.vdf. The file takes tens of ms to parse and
//   rarely changes, so they are kept and reused while it is unchanged (same path, size and write time).
struct localconfig_cache_s {
  std::wstring                                   path;
  uint64_t                                       write  = 0,
                                                 size   = 0;
  bool                                           parsed = false; // The file was parsed and had content
  std::unordered_map <std::string, std::string>  launch_options; // App ID -> "LaunchOptions"
  std::vector <std::string>                      apptickets;     // App IDs under "apptickets"
};

// Steam's localconfig.vdf, as used by SKIF_Steam_PreloadUserLocalConfig ( ). It is also saved to
//   Assets\Cache\steam-localconfig.json, so a restart doesn't parse it again while it is unchanged.
static bool
SKIF_Steam_LoadSavedLocalConfig (localconfig_cache_s& cache, const std::wstring& path, uint64_t write, uint64_t size)
{
  nlohmann::json saved = SKIF_Library_ReadCache (L"steam-localconfig.json");

  localconfig_cache_s loaded;
  loaded.path  = path;
  loaded.write = write;
  loaded.size  = size;

  // value ( ), at ( ) and get ( ) throw on a damaged cache file: localconfig.vdf is then parsed again
  try {
    if (! saved.is_object ( )                                     ||
          saved.value ("path",  std::string ( )) != SK_WideCharToUTF8 (path) ||
          saved.value ("write", uint64_t (0))    != write          ||
          saved.value ("size",  uint64_t (0))    != size)
      return false;

    loaded.parsed = saved.at ("parsed").get <bool> ( );

    for (const auto& [id, options] : saved.at ("launch_options").items ( ))
      loaded.launch_options.emplace (id, options.get <std::string> ( ));

    for (const auto& appticket : saved.at ("apptickets"))
      loaded.apptickets.push_back (appticket.get <std::string> ( ));
  }
  catch (const std::exception&) {
    return false;
  }

  cache = std::move (loaded);
  return true;
}

static void
SKIF_Steam_SaveLocalConfig (const localconfig_cache_s& cache)
{
  nlohmann::json saved = {
    { "path",           SK_WideCharToUTF8 (cache.path) },
    { "write",          cache.write                    },
    { "size",           cache.size                     },
    { "parsed",         cache.parsed                   },
    { "launch_options", cache.launch_options           },
    { "apptickets",     cache.apptickets               }
  };

  SKIF_Library_WriteCache (L"steam-localconfig.json", saved);
}

bool
SKIF_Steam_PreloadUserLocalConfig (SteamId3_t userid, app_list_t *apps, std::set <std::string> *apptickets)
{
  if (apps->empty())
    return false;

  // Clear any cached app tickets to prevent stale data from sticking around
  apptickets->clear ( );

  // Clear out any cached launch option data
  for (auto& app : *apps)
  {
    if (app.second->store != app_record_s::Store::Steam)
      continue;

    // Reset any current data
    AsSteamRecord (app)->steam.local = { };
  }

  // Abort if the user signed out
  if (userid == 0)
    return false;

  // Also called by the main thread (SKIF_Steam_HasActiveProcessChanged), hence the lock
  static std::mutex          cache_mutex;
  static localconfig_cache_s cache;

  std::wstring path = SKIF_Steam_GetUserConfigStorePath (userid, ConfigStore_UserLocal);

  uint64_t write = 0,
           size  = 0;

  if (! SKIF_Library_GetFileStamp (path, write, size))
    return false;

  std::scoped_lock cache_lock (cache_mutex);

  if (cache.path == path && cache.write == write && cache.size == size)
    PLOG_INFO << "Preloading Steam user local config (unchanged; using the values read before)...";

  // Saved by an earlier run (Assets\Cache\steam-localconfig.json)?
  else if (SKIF_Steam_LoadSavedLocalConfig (cache, path, write, size))
    PLOG_INFO << "Preloading Steam user local config (unchanged since it was last read; using the saved values)...";

  else
  {
    PLOG_INFO << "Preloading Steam user local config...";

    cache       = { };
    cache.path  = path;
    cache.write = write;
    cache.size  = size;

    // Implementation using the ValveFileVDF project
    std::ifstream file (path);

    if (file.is_open())
    {
      try
      {
        auto user_localconfig = tyti::vdf::read(file);
        file.close();

        if (user_localconfig.childs.size() > 0)
        {
          // LaunchOptions are tracked at "UserLocalConfigStore" -> "Software" -> "valve" -> "Steam" -> "apps" -> "<app-id>" -> "LaunchOptions"
          std::shared_ptr <tyti::vdf::object>
                                           apps_localconfig = SKIF_VDF_ciSearch ("Software", &user_localconfig.childs);
          if (apps_localconfig != nullptr) apps_localconfig = SKIF_VDF_ciSearch ("Valve",    &apps_localconfig->childs);
          if (apps_localconfig != nullptr) apps_localconfig = SKIF_VDF_ciSearch ("Steam",    &apps_localconfig->childs);
          if (apps_localconfig != nullptr) apps_localconfig = SKIF_VDF_ciSearch ("Apps",     &apps_localconfig->childs);

          if (apps_localconfig != nullptr)
          {
            for (auto& lc_app : apps_localconfig->childs)
            {
              auto& attribs = lc_app.second->attribs;

              if (! attribs.empty() && attribs.count("LaunchOptions") > 0)
                cache.launch_options.emplace (lc_app.first, attribs.at("LaunchOptions"));
            }
          }

          // AppTickets are tracked at "UserLocalConfigStore" -> "apptickets" -> "<app-id>"
          // This is used to determine if a DLC related launch option should be visible
          std::shared_ptr <tyti::vdf::object>
            apptickets_localconfig =
              SKIF_VDF_ciSearch ("apptickets", &user_localconfig.childs);

          if (apptickets_localconfig != nullptr)
          {
            for (auto& child : apptickets_localconfig->attribs)
            {
              if (! child.first.empty())
                cache.apptickets.push_back (child.first);
            }
          }

          cache.parsed = true;
        }
      }

      // I don't expect this to throw any std::out_of_range exceptions any more
      //   but one can never be too sure when it comes to data structures like these.
      //     - Aemony
      catch (const std::exception& e)
      {
        PLOG_ERROR << "Unknown error occurred when trying to parse localconfig.vdf: " << e.what ();
      }
    }

    SKIF_Steam_SaveLocalConfig (cache);
  }

  // Preload LaunchOptions...
  for (auto& app : *apps)
  {
    if (app.second->store != app_record_s::Store::Steam)
      continue;

    auto lc_app = cache.launch_options.find (std::to_string(app.second->id));
    if ( lc_app != cache.launch_options.end ( ))
      AsSteamRecord (app)->steam.local.launch_option = lc_app->second;
  }

  // Preload DLC ownership (naively assume an app ticket indicates ownership)
  for (auto& appticket : cache.apptickets)
  {
    try {
      apptickets->emplace (appticket);
    }
    catch (const std::exception& e)
    {
      UNREFERENCED_PARAMETER(e);
    }
  }

  return cache.parsed;
}

bool
SKIF_Steam_PreloadUserSharedConfig (SteamId3_t userid, app_list_t *apps)
{
  if (apps->empty())
    return false;

  // Clear out any cached launch option data
  for (auto& app : *apps)
  {
    if (app.second->store != app_record_s::Store::Steam)
      continue;

    // Reset any current data
    AsSteamRecord (app)->steam.shared = { };
  }

  // Abort if the user signed out
  if (userid == 0)
    return false;

  PLOG_INFO << "Preloading Steam user roaming config...";

  // Implementation using the ValveFileVDF project
  std::ifstream file (SKIF_Steam_GetUserConfigStorePath (userid, ConfigStore_UserRoaming));

  if (file.is_open())
  {
    try
    {
      auto vdfConfig = tyti::vdf::read(file);
      file.close();

      if (vdfConfig.childs.size() > 0)
      {
        std::shared_ptr <tyti::vdf::object>
                                          vdfConfigAppsTree  = SKIF_VDF_ciSearch ("Software", &vdfConfig.childs);
        if (vdfConfigAppsTree != nullptr) vdfConfigAppsTree  = SKIF_VDF_ciSearch ("Valve",    &vdfConfigAppsTree->childs);
        if (vdfConfigAppsTree != nullptr) vdfConfigAppsTree  = SKIF_VDF_ciSearch ("Steam",    &vdfConfigAppsTree->childs);
        if (vdfConfigAppsTree != nullptr) vdfConfigAppsTree  = SKIF_VDF_ciSearch ("Apps",     &vdfConfigAppsTree->childs);
      //if (vdfConfigAppsTree != nullptr) PLOG_VERBOSE << "Found a match!";

        /* case sensitive -- cannot be used
        auto& vdfConfigAppsTree =
          vdfConfig. // UserRoamingConfigStore
            childs.at("Software") ->
              childs.at("Valve")  ->
                childs.at("Steam")->
                  childs.at("apps");
        */

        if (vdfConfigAppsTree != nullptr &&
            vdfConfigAppsTree->childs.size() > 0)
        {
          for (auto& app : *apps)
          {
            if (app.second->store != app_record_s::Store::Steam)
              continue;

            auto conf_app  = vdfConfigAppsTree->childs.find(std::to_string(app.second->id));
            if ( conf_app != vdfConfigAppsTree->childs.end())
            {
              // Load hidden state...
              // "UserRoamingConfigStore" -> "Software" -> "valve" -> "Steam" -> "apps" -> "<app-id>" -> "hidden" == 1
              auto& attribs = conf_app->second->attribs;
              if (! attribs.empty() && attribs.count("hidden") > 0 && attribs.at("hidden") == "1")
                AsSteamRecord (app)->steam.shared.hidden     = 1;

              // Load favorite state...
              // "UserRoamingConfigStore" -> "Software" -> "valve" -> "Steam" -> "apps" -> "<app-id>" -> "tags" -> "<order>" == "favorite"
              if (! conf_app->second->childs.empty() && conf_app->second->childs.count("tags") > 0)
              {
                auto& tags = conf_app->second->childs.at("tags");
                for (auto& child : tags->attribs)
                {
                  if (! child.first.empty() && child.second == "favorite")
                    AsSteamRecord (app)->steam.shared.favorite = 1;
                }
              }
            }
          }
        }

        return true;
      }
    }

    // I don't expect this to throw any std::out_of_range exceptions any more
    //   but one can never be too sure when it comes to data structures like these.
    //     - Aemony
    catch (const std::exception& e)
    {
      PLOG_ERROR << "Unknown error occurred when trying to parse sharedconfig.vdf: " << e.what ();
    }
  }

  return false;
}

void
SKIF_Steam_PreloadUserConfig (SteamId3_t userid, app_list_t* apps, std::set<std::string>* apptickets)
{
  SKIF_Steam_PreloadUserLocalConfig  (userid, apps, apptickets);
  SKIF_Steam_PreloadUserSharedConfig (userid, apps);
}

bool
SKIF_Steam_isSteamOverlayEnabled (AppId_t appid, SteamId3_t userid)
{
  std::ifstream file (SKIF_Steam_GetUserConfigStorePath (userid, ConfigStore_UserLocal));

  if (file.is_open())
  {
    try
    {
      auto user_localconfig = tyti::vdf::read(file);
      file.close();

      if (user_localconfig.childs.size() > 0)
      {
        // There are two relevant here:
        // - Global state is tracked at "UserLocalConfigStore" -> "system" -> "EnableGameOverlay"
        // - Game-specific state is tracked at "UserLocalConfigStore" -> "apps" -> "<app-id>" -> "OverlayAppEnable"

        std::shared_ptr <tyti::vdf::object>
          system_localconfig =
            SKIF_VDF_ciSearch ("system", &user_localconfig.childs);
          //user_localconfig.childs.at("system"); // case sensitive -- cannot be used


        // If global state is disabled, don't bother checking the local state
        if (! system_localconfig->attribs.empty() && system_localconfig->attribs.count("EnableGameOverlay") > 0 && system_localconfig->attribs.at("EnableGameOverlay") == "0")
          return false;

        // Continue checking the local state
        std::shared_ptr <tyti::vdf::object>
          apps_localconfig =
            SKIF_VDF_ciSearch ("apps", &user_localconfig.childs);
          //user_localconfig.childs.at("apps"); // case sensitive -- cannot be used

        if (apps_localconfig != nullptr &&
            apps_localconfig->childs.size() > 0)
        {
          auto lc_app = apps_localconfig->childs.find(std::to_string(appid));
          if (lc_app != apps_localconfig->childs.end())
          {
            auto& attribs = lc_app->second->attribs;

            if (! attribs.empty() && attribs.count("OverlayAppEnable") > 0 && attribs.at("OverlayAppEnable") == "0")
              return false;
          }
        }
      }
    }

    // I don't expect this to throw any std::out_of_range exceptions any more
    //   but one can never be too sure when it comes to data structures like these.
    //     - Aemony
    catch (const std::exception& e)
    {
      UNREFERENCED_PARAMETER(e);
    }
  }

  return true;
}

std::string
SK_UseManifestToGetAppOwner (app_record_steam_s *app)
{
  //PLOG_VERBOSE << "Steam AppID: " << appid;

  std::string manifest_data =
    SK_GetManifestContentsForAppID (app);

  if (! manifest_data.empty ())
  {
    //PLOG_VERBOSE << "Parsing manifest for AppID: " << appid;

    std::string app_owner =
      SK_Steam_KeyValues::getValue (
        manifest_data, { "AppState" }, "LastOwner"
      );

    if (! app_owner.empty ())
    {
      return app_owner;
    }
  }

  return "";
}

std::wstring
SK_UseManifestToGetInstallDir (app_record_steam_s *app)
{
  //PLOG_VERBOSE << "Steam AppID: " << appid;

  if (! app->install_dir.empty())
    return app->install_dir;

  if (app->steam.manifest_data.empty())
    app->steam.manifest_data =
      SK_GetManifestContentsForAppID (app);

  if (! app->steam.manifest_data.empty ())
  {
    //PLOG_VERBOSE << "Parsing manifest for AppID: " << appid;

    std::wstring app_path =
      SK_Steam_KeyValues::getValueAsUTF16 (
        app->steam.manifest_data, { "AppState" }, "installdir"
      );

    if (! app_path.empty ())
    {
      wchar_t    app_root [MAX_PATH + 2] = { };
      wcsncpy_s (app_root, MAX_PATH,
            app->steam.manifest_path.c_str (), _TRUNCATE);

      PathRemoveFileSpecW (app_root);
      PathAppendW         (app_root, L"common\\");

      wchar_t path [MAX_PATH + 2] = { };

      PathCombineW (path, app_root,
                          app_path.c_str ());

      app->install_dir = SKIF_Util_NormalizeFullPath (path);
    }
  }

  return app->install_dir;
}

std::vector <SK_Steam_Depot>
SK_UseManifestToGetDepots (app_record_steam_s *app)
{
  std::vector <SK_Steam_Depot> depots;

  std::string manifest_data =
    SK_GetManifestContentsForAppID (app);

  if (! manifest_data.empty ())
  {
    std::vector <std::string> values;
    auto                      mounted_depots =
      SK_Steam_KeyValues::getKeys (
        manifest_data, { "AppState", "MountedDepots" }, &values
      );

    int idx = 0;

    for ( auto& it : mounted_depots )
    {
      depots.push_back (
        SK_Steam_Depot {
          "", static_cast <uint32_t> (atoi  (it            .c_str ())),
              static_cast <uint64_t> (atoll (values [idx++].c_str ()))
        }
      );
    }
  }

  return depots;
}

ManifestId_t
SK_UseManifestToGetDepotManifest (app_record_steam_s *app, DepotId_t depot)
{
  std::string manifest_data =
    SK_GetManifestContentsForAppID (app);

  if (! manifest_data.empty ())
  {
    return
      atoll (
        SK_Steam_KeyValues::getValue (
          manifest_data, {
            "AppState", "InstalledDepots", std::to_string (depot)
          },
          "manifest"
        ).c_str ()
      );
  }

  return 0;
}

// Lists a Steam library on a network drive on a thread of its own: while its server cannot be reached, listing it waits
//   for the connection to time out (~20 seconds), which would hold up the games of every other library. Until it is
//     done, the library keeps what was listed before (nothing, the first time). Once done, the library is refreshed if
//       its number of manifests changed. Called with VFSManifestSection held.
static void
_ScanNetworkLibraryAsync (int idx)
{
  auto& library = steam_libraries [idx];

  if (library.network_scanning.exchange (true))
    return;

  try
  {
    std::thread ([idx, path = std::wstring (library.path), generation = SKIF_Util_GetNetworkRetryGeneration ( )]
    {
      SKIF_Util_SetThreadDescription (GetCurrentThread ( ), L"SKIF_SteamNetworkLibrary");

      const DWORD dwStart = SKIF_Util_timeGetTime1 ( );

      manifest_listing_s listing     = _ListManifests (path.c_str ( ));
      const bool         unreachable = SKIF_Util_IsNetworkError (listing.error);

      SKIF_Util_ReportNetworkPath (path, listing.error, generation);

      if (unreachable)
        PLOG_VERBOSE << "Could not list the Steam library " << path << " on a network drive (after " << (SKIF_Util_timeGetTime1 ( ) - dwStart) << " ms); its games are left out.";
      else
        PLOG_VERBOSE << "Listed the Steam library " << path << " on a network drive: " << listing.files.size ( ) << " manifests in " << (SKIF_Util_timeGetTime1 ( ) - dwStart) << " ms.";

      bool changed = false;

      EnterCriticalSection (&VFSManifestSection);
      {
        auto& lib = steam_libraries [idx];

        const int prevCount = lib.count;

        lib.manifest_vfs.clear ( );

        // Unreachable: its games are left out, but the size and time of its manifests are kept, so the cached manifests
        //   are still used once it can be reached again (see SKIF_Steam_SaveManifestCache)
        lib.count         = (unreachable) ? 0 : _ApplyManifests (lib.manifest_vfs, path.c_str ( ), listing);
        changed           = (lib.count != prevCount);
        lib.network_fresh = changed; // The refresh below uses this listing instead of listing it again
      }
      LeaveCriticalSection (&VFSManifestSection);

      steam_libraries [idx].network_scanning.store (false);

      extern HWND SKIF_Notify_hWnd;

      if (changed && SKIF_Notify_hWnd != NULL)
        PostMessage (SKIF_Notify_hWnd, WM_SKIF_REFRESHGAMES, 0x0, 0x0);
    }).detach ( );
  }

  catch (const std::exception&)
  {
    PLOG_ERROR << "Could not start a thread to list the Steam library " << library.path;

    library.network_scanning.store (false);
  }
}

// Lists a library: a local one right away, one on a network drive on a thread of its own (see _ScanNetworkLibraryAsync),
//   unless its server could not be reached recently. Called with VFSManifestSection held.
static void
_ScanLibrary (int idx)
{
  auto& library = steam_libraries [idx];

  if (! library.network)
  {
    library.manifest_vfs.clear ( );

    // Also the size and time of each manifest for the cache
    library.count =
      _ScanManifests (library.manifest_vfs, library.path);
  }

  // Just listed by its thread, which asked for this refresh
  else if (std::exchange (library.network_fresh, false))
    ;

  // Its games are left out until a retry is asked for (see SKIF_Util_RetryNetworkPaths)
  else if (SKIF_Util_IsNetworkPathUnreachable (library.path))
  {
    library.manifest_vfs.clear ( );
    library.count = 0;
  }

  else
    _ScanNetworkLibraryAsync (idx);
}

bool
SKIF_Steam_areLibrariesSignaled (void)
{
  bool isSignaled = false;

  steam_library_t* steam_lib_paths = nullptr;
  int              steam_libs      = SK_Steam_GetLibraries (&steam_lib_paths);

  extern HWND      SKIF_Notify_hWnd;

  if (SKIF_Notify_hWnd == NULL)
    return false;

  if (! steam_lib_paths)
    return false;

  if (steam_libs == 0)
    return false;

  if (! g_SteamLibrariesParsed.load())
    return false;

  if (! TryEnterCriticalSection (&VFSManifestSection))
    return false;

  for (int i = 0; i < steam_libs; i++)
  {
    auto& library =
      steam_libraries[i];

    // SKIF_FrameCount iterates at the start of the frame, so even the first frame will be frame count 1
    if (library.frame_last_scanned == 0)
    {
      swprintf (library.path, MAX_PATH,
                    LR"(%s\steamapps)",
                (wchar_t *)steam_lib_paths [i] );

      library.timer   = static_cast <UINT_PTR>(1983 + i); // 1983-1999
      library.network = SKIF_Util_IsNetworkPath (library.path);
    }

    bool countFiles = (library.frame_last_scanned == 0);

    // If we detect any changes, delay checking the details for a couple of seconds
    if (library.watch.isSignaled (library.path)) // UITab_Library // We do not wake up when unfocused as that causes SKIF to constantly be active during downloads/updates
    {
      library.signaled = SKIF_Util_timeGetTime ( );

      // Create a timer to trigger a refresh after the time has expired
      SetTimer (SKIF_Notify_hWnd, library.timer, 2500 + 50, NULL);
    }

    // Only refresh if there has been no further changes to the folder recently
    if (0 < library.signaled && library.signaled + 2500 < SKIF_Util_timeGetTime ( ))
    {
      KillTimer (SKIF_Notify_hWnd, library.timer);
      library.signaled = 0;
      countFiles = true;
    }

    // A library on a network drive is listed on a thread of its own, which refreshes the library itself if needed
    if (countFiles && library.network)
    {
      library.frame_last_scanned = SKIF_FrameCount.load();

      if (! SKIF_Util_IsNetworkPathUnreachable (library.path))
        _ScanNetworkLibraryAsync (i);
    }

    else if (countFiles)
    {
      library.frame_last_scanned = SKIF_FrameCount.load();

      int prevCount = library.count;

      // Clear out any existing paths
      library.manifest_vfs.clear();

      // Also the size and time of each manifest for the cache: the library worker uses this listing if it runs in the
      //   same frame (frame_last_scanned), so it has to be as current as its own would be
      library.count =
        _ScanManifests (library.manifest_vfs, library.path);

      if (library.count != prevCount)
        isSignaled = true;
    }
  }

  LeaveCriticalSection (&VFSManifestSection);

  return isSignaled;
};


// This is an internal helper function used by SKIF_Steam_GetInstalledAppIDs ( ).
// This function discovers and returns an unprocessed vector of all apps on the system,
//   with the full path of each app manifest (appmanifest_<id>.acf) found.
static std::vector <std::pair <AppId_t, std::wstring>>
SKIF_SteamInt_DiscoverInstalledApps (void)
{
  std::vector <std::pair <AppId_t, std::wstring>> apps;

  steam_library_t* steam_lib_paths = nullptr;
  int              steam_libs      = SK_Steam_GetLibraries (&steam_lib_paths);

  if (! steam_lib_paths)
    return apps;

  bool bHasSpecialK = false;

  int frame_count_ = SKIF_FrameCount.load();

  if (steam_libs != 0)
  {
    EnterCriticalSection (&VFSManifestSection);

    // Scan through the libraries first for all appmanifest files they contain
    for (int i = 0; i < steam_libs; i++)
    {
      auto& library =
        steam_libraries[i];

      // SKIF_FrameCount iterates at the start of the frame, so even the first frame will be frame count 1
      if (library.frame_last_scanned == 0)
      {
        swprintf (library.path, MAX_PATH + 2,
                      LR"(%s\steamapps)",
                  (wchar_t *)steam_lib_paths [i] );

        library.timer   = static_cast <UINT_PTR>(1983 + i); // 1983-1999
        library.network = SKIF_Util_IsNetworkPath (library.path);
      }

      // Scan the folder if we haven't already done so during this frame
      if (library.frame_last_scanned != frame_count_)
      {
        library.frame_last_scanned    = frame_count_;

        // The same listing also gives the size and time of each manifest, so unchanged ones come from the cache (see
        //   SKIF_Steam_SaveManifestCache). One on a network drive is listed on a thread of its own: its games are added
        //     once it is done, so the games of the other libraries are not held up (see _ScanNetworkLibraryAsync)
        _ScanLibrary (i);
      }

      SK_VirtualFS::vfsNode* pFolder =
        library.manifest_vfs;

      // Really, this will just iterate once, across pFolder->children[0]
      //   ...as long as SKIF doesn't dynamically recognize
      //        new Steam libraries during runtime, that is...
      for (const auto& folder : pFolder->children)
      {
        // Now add the App IDs of all manifests that are installed,
        //   and also check for Special K ownership on Steam...
        for (const auto& file : folder.second->children)
        {
          uint32_t appid;

          if ( swscanf (file.first.c_str(),
                            L"appmanifest_%lu.acf",
                              &appid ) == 1 )
          {
            apps.push_back ({ appid, file.second->getFullPath ( ) });

            if (appid == 1157970)
              bHasSpecialK = true;
          }
        }
      }
    }

    g_SteamLibrariesParsed.store (true);

    LeaveCriticalSection (&VFSManifestSection);
  }

  if (bHasSpecialK)
  {
    static bool
          bInit = false;
    if (! bInit)
    {
      CreateThread (nullptr, 0x0, [](LPVOID)->DWORD
      {
        static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( );

        // Everything below changes the environment of the SKIF process (including the variables SteamAPI_Init ( ) sets
        //   until the snapshot is restored), so hold the shared environment lock until this thread is done, which keeps
        //     launches on other threads from inheriting any of it in the meantime
        auto envLock = SKIF_Util_LockEnvironment ( );

        // We don't want Steam to draw its overlay on us
        _registry._LoadedSteamOverlay = true;
        SetEnvironmentVariable (L"SteamNoOverlayUIDrawing", L"1");

        // Store the current state of the environment variables
        auto env_str = GetEnvironmentStringsW ( );

        static bool bLoaded =
          (LoadLibraryW (L"steam_api64.dll") != nullptr);

        if (bLoaded)
        {
          using  SteamAPI_Init_pfn = bool (__cdecl *)(void);
          static SteamAPI_Init_pfn
                _SteamAPI_Init     = nullptr;

          if (_SteamAPI_Init == nullptr)
          {   _SteamAPI_Init =
              (SteamAPI_Init_pfn)GetProcAddress (GetModuleHandleW (
                 SK_RunLHIfBitness ( 64, L"steam_api64.dll",
                                         L"steam_api.dll" )
           ), "SteamAPI_Init");
          }

          if (_SteamAPI_Init != nullptr)
          {
            std::ofstream ("steam_appid.txt") << std::to_string (1157970);

            if (_SteamAPI_Init ())
            {
              DeleteFileW (L"steam_appid.txt");
              bInit = true;
            }
          }
        }

        // Restore the state (clears out any additional Steam set variables)
        SetEnvironmentStringsW  (env_str);
        FreeEnvironmentStringsW (env_str);

        // If the DLL file could not be loaded, go back to regular handling
        if (! bLoaded)
        {
          SetEnvironmentVariable (L"SteamNoOverlayUIDrawing", NULL);
          _registry._LoadedSteamOverlay = false;
        }

        return 0;
      }, nullptr, 0x0, nullptr);
    }
  }

  return apps;
}


// Updates the given vector with a filtered list of all discovered Steam apps.
// Filters out various non-game type of apps.
void
SKIF_Steam_GetInstalledAppIDs (app_list_t *apps)
{
  static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( );

  std::set <uint32_t> unique_apps;

  PLOG_INFO << "Detecting Steam games...";

  for (auto& [app, manifest_path] : SKIF_SteamInt_DiscoverInstalledApps ( ))
  {
    // Skip Steamworks Common Redists
    if (app == 228980) continue;

    // Skip IDs related to apps, DLCs, music, and tools (including Special K for now)
    if (std::find(std::begin(steam_apps_ignorable), std::end(steam_apps_ignorable), app) != std::end(steam_apps_ignorable)) continue;

    if (unique_apps.emplace (app).second)
    {
      app_record_steam_s record (app);
      record.store      = app_record_s::Store::Steam;
      record.store_utf8 = "Steam";
      record.steam.manifest_path = manifest_path; // Read directly later (no search), and tells the library worker which volume the game is on

      // Opening the manifests to read the names is a
      //   lengthy operation, so defer names and icons
      //   (LibraryWorkerThread resolves the name)
      apps->emplace_back (
        "", std::make_unique <app_record_steam_s> (std::move (record))
      );
    }
  }
};


// NOT THREAD-SAFE!!!
bool
SKIF_Steam_HasActiveProcessChanged (app_list_t *apps, std::set <std::string> *apptickets)
{
  static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( );
  static SKIF_RegistryWatch SteamActiveProcess (HKEY_CURRENT_USER, LR"(SOFTWARE\Valve\Steam\ActiveProcess)", L"SteamActiveUser", FALSE);
  static bool               firstRun = true;

  if (SteamActiveProcess.isSignaled () || firstRun)
  {
    WCHAR                    szData [255] = { };
    DWORD   dwSize = sizeof (szData);
    PVOID   pvData =         szData;
    CRegKey hKey ((HKEY)0);

    SteamId3_t oldUserID = g_SteamUserID;
    DWORD      oldProcID = g_dwSteamProcessID;
    firstRun         = false;

    if (RegOpenKeyExW (HKEY_CURRENT_USER, LR"(SOFTWARE\Valve\Steam\ActiveProcess\)", 0, KEY_READ, &hKey.m_hKey) == ERROR_SUCCESS)
    {
      if (RegGetValueW (hKey, NULL, L"ActiveUser", RRF_RT_REG_DWORD, NULL, pvData, &dwSize) == ERROR_SUCCESS)
        g_SteamUserID      = *(DWORD*)pvData;

      // Update SKIF's fallback registry value if the user is new
      if (g_SteamUserID != 0 && g_SteamUserID != _registry.uiSteamUser)
      {
        _registry.uiSteamUser = g_SteamUserID;
        _registry.regKVSteamUser.putData (g_SteamUserID);
      }

      // If the registry does not hold a value, fall back to using the last recognized user
      else if (g_SteamUserID == 0)
        g_SteamUserID = _registry.uiSteamUser;

      if (RegGetValueW (hKey, NULL, L"pid", RRF_RT_REG_DWORD, NULL, pvData, &dwSize) == ERROR_SUCCESS)
        g_dwSteamProcessID = *(DWORD*)pvData;

      hKey.Close ( );
    }

    // Refresh stuff if the current user has changed
    if ((g_SteamUserID != oldUserID || g_dwSteamProcessID != oldProcID)
               && apps != nullptr   &&         apptickets != nullptr)
    {
      // Preload user's local config
      SKIF_Steam_PreloadUserConfig (g_SteamUserID, apps, apptickets);

      // Reset DLC ownership
      for (auto& app : *apps)
        for (auto& launch_cfg : app.second->launch_configs)
          launch_cfg.second.owns_dlc = -1;
    }

    return (g_SteamUserID != oldUserID || g_dwSteamProcessID != oldProcID);
  }

  return false;
};


// Get SteamID3 of the signed in user.
SteamId3_t
SKIF_Steam_GetCurrentUser (void)
{
  static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( );

  return (g_SteamUserID != 0) ? g_SteamUserID : _registry.uiSteamUser;
}

DWORD
SKIF_Steam_GetActiveProcess (void)
{
  return g_dwSteamProcessID;
}

std::wstring
SKIF_Steam_GetAppStateString (HKEY* hKey, const wchar_t *wszStateKey)
{
  std::wstring str ( MAX_PATH, L'\0' );
  DWORD        len = MAX_PATH;
  LSTATUS   status =
    RegGetValueW ( *hKey,
                     NULL,
                       wszStateKey,
                         RRF_RT_REG_SZ,
                           nullptr,
                             str.data (),
                               &len );

  if (status == ERROR_SUCCESS)
    return str;
  else
    return L"";
}

wchar_t
SKIF_Steam_GetAppStateDWORD (HKEY* hKey, const wchar_t *wszStateKey, DWORD *pdwStateVal)
{
  DWORD     len    = sizeof (DWORD);
  LSTATUS   status =
    RegGetValueW ( *hKey,
                     NULL,
                       wszStateKey,
                         RRF_RT_DWORD,
                           nullptr,
                             pdwStateVal,
                               &len );

  if (status == ERROR_SUCCESS)
    return TRUE;
  else
    return FALSE;
}

bool
SKIF_Steam_UpdateAppState (app_record_s *pApp)
{
  if (! pApp)
    return false;

  HKEY hKey = nullptr;

  if (ERROR_SUCCESS == RegOpenKeyExW (HKEY_CURRENT_USER, SK_FormatStringW (LR"(SOFTWARE\Valve\Steam\Apps\%lu)", pApp->id).c_str(), 0, KEY_READ | KEY_WOW64_64KEY, &hKey))
  {
    // Not needed for the library worker's own list (see tl_isLibraryWorker)
    std::unique_lock <std::recursive_mutex> app_lock (SKIF_GamingCollection::Get().GetMutex(), std::defer_lock);

    if (! SKIF_GamingCollection::tl_isLibraryWorker)
      app_lock.lock ( );

    SKIF_Steam_GetAppStateDWORD (
      &hKey,   L"Installed",
      &pApp->_status.installed);

    if (pApp->_status.installed != 0x0)
    {   pApp->_status.running_client = 0x0;

      SKIF_Steam_GetAppStateDWORD (
        &hKey,   L"Running",
        &pApp->_status.running_client);

      // Steam is unaware of processes SKIF launched itself (instant play, custom launch configs), so include SKIF's own tracking
      pApp->_status.running = (pApp->_status.running_client || pApp->_status.running_skif);

      if (! pApp->_status.running_client)
      {
        SKIF_Steam_GetAppStateDWORD (
          &hKey,   L"Updating",
          &pApp->_status.updating);
      }

      else
      {
        pApp->_status.updating = 0x0;
      }

      if (pApp->names.normal.empty ())
      {
        std::wstring wide_name =
          SKIF_Steam_GetAppStateString (
            &hKey,   L"Name"
          );

        if (! wide_name.empty ())
        {
          pApp->names.normal =
            SK_WideCharToUTF8 (wide_name);
        }
      }
    }

    RegCloseKey (hKey);
  }

  return true;
}

SKIF_CoverResult
SKIF_Steam_IdentifyAssetPCGW (uint32_t app_id)
{
  static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( );
  static SKIF_CommonPathsCache& _path_cache = SKIF_CommonPathsCache::GetInstance ( );

  std::wstring targetAssetPath = SK_FormatStringW(LR"(%ws\Assets\Steam\%i\)", _path_cache.specialk_userdata, app_id);

  std::error_code ec;
  // Create any missing directories
  if (! std::filesystem::exists (            targetAssetPath, ec))
        std::filesystem::create_directories (targetAssetPath, ec);

  // Do not load a high-res copy if low-res covers are being used,
  //   as in those scenarios we prefer to load the original Steam cover
  if (! _registry._UseLowResCovers || _registry._UseLowResCoversHiDPIBypass)
  {

    // PCGamingWiki's cover, through the SKIF PCGW cover proxy: https://pcgw.special-k.info/v1/steam/<id>
    std::wstring targetPath = targetAssetPath + L"cover-pcgw.png";

    // If PCGW cover has not been downloaded
    if (! PathFileExistsW (targetPath.c_str()))
      return SKIF_PCGW_DownloadCover (SKIF_PCGW_Store::Steam, app_id, targetPath);
  }

  return SKIF_CoverResult::Found;
}

// Cover URIs of Steam games, looked up through the Steam store API (IStoreBrowseService/GetItems) in batches.
//
//   SKIF_Steam_GetCoverURI ( ) used to send one request per game (and one per region tried), each taking about a second,
//     which held up every cover download behind it. Now a caller queues its game and waits; a batch worker sends one
//       request for up to s_coverURIBatchMax queued games, the asked-for ones first, and fills the rest of the batch with
//         other games of the library that will need a download (no cover of SKIF's nor of the Steam client;
//           SKIF_Steam_SetCoverURICandidates), so their lookups are done before they are asked for. Asked-for games the
//             store does not return are retried in the next regions, in one batch per region once the first region is done.
//
//   Games looked up ahead are only tried in the first region: one not found there, or whose batch got no usable answer,
//     is forgotten, and looked up in full if it is asked for later.
//   Results are kept for the session (also "not found"), so a game is looked up at most once. A request that got no
//     response (offline, a server error, rate limited) is not: its asked-for games fail and are looked up again when asked
//       again, and no more games are looked up ahead until the library changes.
//   If a batch gets an HTTP answer that isn't usable (e.g. the API refuses that many games), its asked-for games are
//     looked up one at a time.

extern std::atomic<bool> SKIF_Shutdown; // SKIF.cpp

namespace
{
  struct steam_cover_uri_s {
    enum class State { Queued, InFlight, Resolved, NotFound, Failed };

    State        state     = State::Queued;
    size_t       region    = 0;     // Index into s_coverURIRegions of its next (or current) lookup
    bool         requested = false; // Asked for through SKIF_Steam_GetCoverURI ( ), not just looked up ahead
    bool         solo      = false; // Looked up on its own (its batch got no usable answer)
    std::string  format;            // asset_url_format: steam/apps/2483190/${FILENAME}?t=1779221600
    std::string  capsule2x;         // library_capsule_2x: library_600x900_2x.jpg
    std::string  capsule;           // library_capsule:    library_600x900.jpg
  };

  const std::initializer_list <const char*>
                   s_coverURIRegions    = { "US", "UK", "AU", "FR", "PL", "DE", "JP", "CN", "RU" };
  constexpr size_t s_coverURIBatchMax   = 40;   // Keeps the query within INTERNET_MAX_PATH_LENGTH (SKIF_Util_GetWebResource)
  constexpr size_t s_coverURIQueryMax   = 2000; // Characters of the query, as a safeguard
  constexpr int    s_coverURIWorkersMax = 2;    // So a slow batch (e.g. of a region retry) doesn't hold up the others

  // The shared state of the lookups. Never destroyed: a detached batch worker may still be waiting on a request when the
  //   process exits, and must not wake up to a destroyed mutex or map.
  struct steam_cover_uris_s {
    std::mutex                             mutex;
    std::condition_variable                results;           // Signalled when lookups have finished
    std::unordered_map <uint32_t,
                        steam_cover_uri_s> entries;           // Every game queued or looked up this session
    std::deque <uint32_t>                  queue;             // Queued games, in the order they were asked for (retries at the end)
    std::vector <steam_cover_candidate_s>  candidates;        // Games of the library to look up ahead (SKIF_Steam_SetCoverURICandidates)
    size_t                                 candidate     = 0; // The next one of them to consider
    int                                    workers       = 0; // Batch workers running
    int                                    firstInFlight = 0; // First-region batches being looked up (retries wait for them)
  };

  steam_cover_uris_s&
  _CoverURIs (void)
  {
    static steam_cover_uris_s* s = new steam_cover_uris_s; // Intentionally leaked (see above)
    return *s;
  }

  // The Steam client's copy of a game's cover (PrepareCoverSource); with an unknown boxart hash, just its librarycache folder
  std::wstring
  _GetClientCoverPath (uint32_t app_id, const std::string& boxart_hash)
  {
    static SKIF_CommonPathsCache& _path_cache = SKIF_CommonPathsCache::GetInstance ( );

    return std::wstring (_path_cache.steam_install) + LR"(/appcache/librarycache/)" +
             std::to_wstring (app_id) + L"/" + SK_FormatStringW (L"%hs", boxart_hash.c_str ( ));
  }

  // Regular files only: with an unknown boxart hash, the client cover path is just a folder
  bool
  _IsRegularFile (const std::wstring& path)
  {
    DWORD dwAttributes = GetFileAttributesW (path.c_str ( ));
    return (dwAttributes != INVALID_FILE_ATTRIBUTES && ! (dwAttributes & FILE_ATTRIBUTE_DIRECTORY));
  }

  void _StartCoverURIWorker (void); // The mutex held

  // The batch worker: takes batches until nothing is queued and no candidate is left, or SKIF is shutting down
  void
  _CoverURIWorker (void)
  {
    SKIF_Util_SetThreadDescription (GetCurrentThread (), L"SKIF_SteamCoverURIWorker");

    static SKIF_CommonPathsCache& _path_cache = SKIF_CommonPathsCache::GetInstance ( );
    static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( );

    const std::string pattern = "${FILENAME}";

    steam_cover_uris_s& st = _CoverURIs ( );

    std::unique_lock lock (st.mutex);

    while (! SKIF_Shutdown.load ( ))
    {
      std::vector <uint32_t> batch;
      size_t                 region = 0;

      // Moves the queued games matching pred (in queue order) to the batch, up to max
      auto _TakeQueued = [&](auto pred, size_t max)
      {
        for (auto it = st.queue.begin ( ); it != st.queue.end ( ) && batch.size ( ) < max; )
        {
          if (pred (st.entries [*it]))
          {
            batch.push_back (*it);
            it = st.queue.erase (it);
          }
          else
            ++it;
        }
      };

      // 1. An asked-for game whose batch got no usable answer: on its own, in its region
      _TakeQueued ([](const steam_cover_uri_s& entry) { return entry.solo; }, 1);

      const bool solo = ! batch.empty ( );

      if (solo)
        region = st.entries [batch.front ( )].region;

      // 2. The first region: the asked-for games, then the other queued ones, then the library's other games that will
      //   need a download. The files are checked without the lock.
      else
      {
        _TakeQueued ([](const steam_cover_uri_s& entry) { return entry.region == 0 && entry.requested; }, s_coverURIBatchMax);
        _TakeQueued ([](const steam_cover_uri_s& entry) { return entry.region == 0;                    }, s_coverURIBatchMax);

        // Nothing is looked up ahead in low bandwidth mode
        if (_registry.bLowBandwidthMode)
          st.candidate = st.candidates.size ( );

        while (batch.size ( ) < s_coverURIBatchMax && st.candidate < st.candidates.size ( ))
        {
          std::vector <steam_cover_candidate_s> picked;

          while (picked.size ( ) < s_coverURIBatchMax - batch.size ( ) && st.candidate < st.candidates.size ( ))
          {
            const steam_cover_candidate_s& candidate = st.candidates [st.candidate++];

            if (! st.entries.contains (candidate.id))
              picked.push_back (candidate);
          }

          lock.unlock ( );

          // Only those PrepareCoverSource ( ) would download a cover for: neither SKIF's copy nor the Steam client's exists.
          //   (A client cover that is really 300x450 is only found out when it is loaded: that game is looked up when asked for.)
          std::erase_if (picked, [&](const steam_cover_candidate_s& candidate) -> bool
          {
            return _IsRegularFile (SK_FormatStringW (LR"(%ws\Assets\Steam\%u\cover-original.jpg)", _path_cache.specialk_userdata, candidate.id)) ||
                   _IsRegularFile (_GetClientCoverPath (candidate.id, candidate.boxart_hash));
          });

          lock.lock ( );

          for (const auto& candidate : picked)
          {
            // Asked for (and queued) meanwhile: it is taken with the queue
            if (st.entries.contains (candidate.id))
              continue;

            st.entries [candidate.id] = { };
            batch.push_back (candidate.id);
          }
        }
      }

      // 3. The retries in the other regions (asked-for games only), once nothing is left to look up in the first one
      //   (queued, in flight or among the candidates). Then each region is asked once for every game retried in it,
      //     rather than once per batch the games came back from. The lowest region first, so a game goes through them in order.
      if (batch.empty ( ) && ! st.queue.empty ( ))
      {
        // First-region batches still in flight may add retries: wait for them (or for a new request), then pick again
        if (st.firstInFlight > 0)
        {
          st.results.wait (lock);
          continue;
        }

        region = s_coverURIRegions.size ( );

        for (uint32_t id : st.queue)
          region = std::min (region, st.entries [id].region);

        _TakeQueued ([region](const steam_cover_uri_s& entry) { return entry.region == region; }, s_coverURIBatchMax);
      }

      if (batch.empty ( ))
        break;

      if (region == 0)
        st.firstInFlight++;

      for (uint32_t id : batch)
        st.entries [id].state = steam_cover_uri_s::State::InFlight;

      const char* country = *(s_coverURIRegions.begin ( ) + region);

      std::wstring request = SKIF_SteamWebAPI_IStoreBrowseService_GetItems1 (batch, country);

      // Too long a query (more digits than expected): the last ones wait for the next batch
      while (batch.size ( ) > 1 && request.length ( ) - request.find (L'?') > s_coverURIQueryMax)
      {
        st.entries [batch.back ( )].state = steam_cover_uri_s::State::Queued;
        st.queue.push_front (batch.back ( ));
        batch.pop_back ( );

        request = SKIF_SteamWebAPI_IStoreBrowseService_GetItems1 (batch, country);
      }

      lock.unlock ( );

      PLOG_DEBUG << "Downloading Steam GetItems v1 JSON (" << country << ", " << batch.size ( ) << " game(s)): " << request;

      DWORD       dwStatus = 0;
      std::string response;

      SKIF_Util_GetWebResource (request, L"", L"GET", L"", "", L"", &response, &dwStatus);

      // No response at all (offline, a timeout), a server error or rate limited: nothing was learned about the games,
      //   so neither the next region nor a request per game would do better
      const bool failed = (dwStatus == 0 || dwStatus == 429 || dwStatus >= 500);

      // The items found, by app ID
      std::unordered_map <uint32_t, steam_cover_uri_s> found;
      bool answered = false; // The response was a list of items (even an empty one)

      if (failed)
        PLOG_WARNING << "Steam GetItems v1 request failed (" << country << ", " << batch.size ( ) << " game(s)); HTTP status: " << dwStatus;

      else try
      {
        nlohmann::json jf = nlohmann::json::parse (response, nullptr, false);

        if (jf.is_discarded ( ))
          PLOG_ERROR << "Could not read Steam GetItems v1 JSON! HTTP status: " << dwStatus;

        else
        {
          const auto jResponse = jf.find ("response");

          if (jResponse != jf.end ( ) && jResponse->is_object ( ))
          {
            const auto jItems = jResponse->find ("store_items");

            // A response without store_items is an answer too: none of the games was found
            answered = true;

            if (jItems != jResponse->end ( ) && jItems->is_array ( ))
            {
              for (const auto& item : *jItems)
              {
                if (! item.is_object ( ))
                  continue;

                uint32_t id = item.value ("appid", 0U);

                if (id == 0)
                  id = item.value ("id", 0U);

                if (id == 0)
                  continue;

                if (item.value ("unavailable_for_country_restriction", false))
                  continue;

                const auto assets = item.find ("assets");

                if (assets == item.end ( ) || ! assets->is_object ( ))
                  continue;

                steam_cover_uri_s entry;
                entry.format    = assets->value ("asset_url_format",   std::string{});
                entry.capsule2x = assets->value ("library_capsule_2x", std::string{});
                entry.capsule   = assets->value ("library_capsule",    std::string{});

                if ((entry.capsule2x.empty ( ) && entry.capsule.empty ( )) ||
                     entry.format.find (pattern) == std::string::npos)
                  continue;

                found [id] = std::move (entry);
              }
            }
          }
        }
      }
      catch (const std::exception& e)
      {
        PLOG_ERROR << "Error parsing Steam GetItems v1 JSON! " << e.what ();
        answered = false;
      }

      lock.lock ( );

      size_t resolved = 0, retried = 0, missing = 0, failures = 0, dropped = 0;

      for (uint32_t id : batch)
      {
        steam_cover_uri_s& entry = st.entries [id];

        if (auto it = found.find (id); it != found.end ( ))
        {
          entry.format    = std::move (it->second.format);
          entry.capsule2x = std::move (it->second.capsule2x);
          entry.capsule   = std::move (it->second.capsule);
          entry.state     = steam_cover_uri_s::State::Resolved;
          resolved++;
        }

        // Only looked up ahead, and not found (or no usable answer): forgotten, so it is looked up in full if asked for
        else if (! entry.requested)
        {
          st.entries.erase (id);
          dropped++;
        }

        // No response: those waiting get nothing now, and the game is looked up again when asked again
        else if (failed)
        {
          entry.state = steam_cover_uri_s::State::Failed;
          failures++;
        }

        // An HTTP answer that isn't usable for a batch: look its games up one at a time, from the same region
        else if (! answered && batch.size ( ) > 1)
        {
          entry.solo  = true;
          entry.state = steam_cover_uri_s::State::Queued;
          st.queue.push_back (id);
          retried++;
        }

        // Not found in this region: the next one
        else if (entry.region + 1 < s_coverURIRegions.size ( ))
        {
          entry.region++;
          entry.state = steam_cover_uri_s::State::Queued;
          st.queue.push_back (id);
          retried++;
        }

        else
        {
          entry.state = steam_cover_uri_s::State::NotFound;
          missing++;
        }
      }

      // Offline (or the API is down): no more games are looked up ahead until the library changes
      if (failed)
        st.candidate = st.candidates.size ( );

      PLOG_VERBOSE << "Steam GetItems v1 (" << country << "): " << resolved << " found, " << retried << " to retry, "
                   << missing << " not found, " << failures << " failed, " << dropped << " looked up ahead dropped.";

      if (region == 0)
        st.firstInFlight--;

      st.results.notify_all ( );

      // A retry to do while this worker is not done: another worker can take it meanwhile
      if (! st.queue.empty ( ))
        _StartCoverURIWorker ( );
    }

    st.workers--;
  }

  void
  _StartCoverURIWorker (void)
  {
    steam_cover_uris_s& st = _CoverURIs ( );

    if (st.workers >= s_coverURIWorkersMax || SKIF_Shutdown.load ( ))
      return;

    try
    {
      std::thread (_CoverURIWorker).detach ( );
      st.workers++;
    }
    catch (const std::exception& e)
    {
      PLOG_ERROR << "Failed to start a Steam cover URI worker: " << e.what ( );
    }
  }
}

// Main thread: the Steam games of the library, in library order. Their cover URIs are looked up along with those asked for.
void
SKIF_Steam_SetCoverURICandidates (std::vector <steam_cover_candidate_s> candidates)
{
  steam_cover_uris_s& st = _CoverURIs ( );

  std::scoped_lock lock (st.mutex);

  st.candidates = std::move (candidates);
  st.candidate  = 0;
}

std::wstring
SKIF_Steam_GetCoverURI (uint32_t app_id, bool force_2x)
{
  const std::string SteamCDN = "https://shared.fastly.steamstatic.com/store_item_assets/";
  const std::string pattern  = "${FILENAME}";

  steam_cover_uris_s& st = _CoverURIs ( );

  std::unique_lock lock (st.mutex);

  auto existing = st.entries.find (app_id);

  // Not looked up yet, or its last request got no response: from the first region
  if (existing == st.entries.end ( ) || existing->second.state == steam_cover_uri_s::State::Failed)
  {
    steam_cover_uri_s entry;
    entry.requested = true;

    st.entries [app_id] = std::move (entry);
    st.queue.push_back (app_id);

    // A worker waiting for the first region to finish takes it
    st.results.notify_all ( );
  }

  // Being looked up ahead: from now on it is taken first, and retried in the other regions too
  else
    existing->second.requested = true;

  // Not looked up yet (a candidate picked by a batch is already in flight)
  if (st.entries [app_id].state == steam_cover_uri_s::State::Queued)
    _StartCoverURIWorker ( );

  // At most 9 regions, each request with its own timeouts. On a timeout the lookup goes on, and a later call gets its result.
  constexpr auto timeout = std::chrono::seconds (120);

  bool done = st.results.wait_for (lock, timeout, [&st, app_id](void) -> bool
  {
    const auto state = st.entries [app_id].state;
    return (state == steam_cover_uri_s::State::Resolved ||
            state == steam_cover_uri_s::State::NotFound ||
            state == steam_cover_uri_s::State::Failed);
  });

  if (! done)
  {
    PLOG_WARNING << "Timed out waiting for the Steam store API to find the cover of app ID " << app_id;
    return L"";
  }

  const steam_cover_uri_s& entry = st.entries [app_id];

  // Not found in any region: the store API leaves out some games that the CDN still has a cover of (e.g. Grand Theft
  //   Auto, 12170), so try the CDN's usual path of the 2x cover. A game without one gets a 404, which writes no file.
  if (entry.state == steam_cover_uri_s::State::NotFound && force_2x)
  {
    lock.unlock ( );

    std::string url = SteamCDN + "steam/apps/" + std::to_string (app_id) + "/library_600x900_2x.jpg";

    PLOG_VERBOSE << "Not found through the Steam store API; trying the usual CDN path: " << url;

    return SK_UTF8ToWideChar (url);
  }

  if (entry.state != steam_cover_uri_s::State::Resolved)
    return L"";

  std::string asset = (! entry.capsule2x.empty ( ))
                       ? entry.capsule2x
                       : (force_2x                    // Force library_600x900_2x.jpg even if only library_600x900.jpg is set,
                          ? "library_600x900_2x.jpg"  //   as apparently some games are just weird like that, such as Returnal (1649240) and Forbidden West (2420110).
                          : entry.capsule);

  const std::string format = entry.format; // The map may change once the lock is released

  lock.unlock ( );

  std::string url = format;
  url = SteamCDN + url.replace (url.find (pattern), pattern.length ( ), asset);

  PLOG_VERBOSE << "asset_url_format: " << format;
  PLOG_VERBOSE << "asset: " << url;

  return SK_UTF8ToWideChar (url);
}

// Downloads the cover at url (from SKIF_Steam_GetCoverURI) to path. A 404 (the store API's asset, or the guessed CDN
//   path of a game the store API has none of) is recorded in db.json, so the store's cover is not asked for again for a
//     while (see MetaDB_SetCoverMiss); a game without one would otherwise be looked up on every cover load.
static void
_DownloadSteamCover (const app_record_s* pApp, const std::wstring& url, const std::wstring& path)
{
  PLOG_DEBUG << "Downloading cover asset: " << url;

  DWORD status = 0;
  SKIF_Util_GetWebResource (url, path, L"GET", L"", "", L"", nullptr, &status);

  if (status == 404)
    SKIF_GamingCollection::Get ( ).MetaDB_SetCoverMiss (pApp, "store");
}

std::wstring
SKIF_SteamWebAPI_AppDetails (uint32_t app_id)
{
  const std::wstring URI = L"https://store.steampowered.com/api/appdetails/";

  std::wstring request =
    URI +
    L"?appids=" + std::to_wstring (app_id);

  return request;
}

std::wstring
SKIF_SteamWebAPI_IStoreBrowseService_GetItems1 (uint32_t app_id, std::string country_code)
{
  return SKIF_SteamWebAPI_IStoreBrowseService_GetItems1 (std::vector <uint32_t> { app_id }, country_code);
}

std::wstring
SKIF_SteamWebAPI_IStoreBrowseService_GetItems1 (const std::vector <uint32_t>& app_ids, std::string country_code)
{
  const std::wstring URI = L"https://api.steampowered.com/IStoreBrowseService/GetItems/v1/";

  nlohmann::json ids = nlohmann::json::array ( );

  for (uint32_t app_id : app_ids)
    ids.push_back ({ {"appid", app_id} });

  nlohmann::json payload =
  {
    {"ids", ids},
    {"context", {
      {"country_code", country_code},
      {"language", "english"}
    }},
    {"data_request", {
      {"include_assets",                   true},
      {"include_release",                 false},
      {"include_platforms",               false},
      {"include_all_purchase_options",    false},
      {"include_screenshots",             false},
      {"include_trailers",                false},
      {"include_ratings",                 false},
      {"include_reviews",                 false},
    //{"include_tag_count",                   1}, // omitted so it excludes tags entirely
      {"include_basic_info",              false},
      {"include_supported_languages",     false},
      {"include_full_description",        false},
      {"include_included_items",          false},
      {"include_assets_without_overrides", true},
      {"include_links",                   false}
    }}
  };

  std::string payloadText =
    SKIF_Util_URLEncode (payload.dump());

  std::wstring request =
    URI +
    L"?input_json=" + SK_UTF8ToWideChar (payloadText);

  return request;
}

std::wstring
SKIF_SteamWebAPI_ISteamUserStats_GetNumberOfCurrentPlayers1 (uint32_t app_id)
{
  const std::wstring URI = L"https://api.steampowered.com/ISteamUserStats/GetNumberOfCurrentPlayers/v1/";

  std::wstring request =
    URI +
    L"?appid=" + std::to_wstring (app_id);

  return request;
}

// Polls the Steam client (through the registry) for this game's running/updating state,
//   unless a delay is active after a recent state change
void
app_record_steam_s::RefreshClientState (DWORD dwTimeNow)
{
  if (! steamRunning)
    return;

  if (_status.dwTimeDelayChecks != 0)
  {
    if (_status.dwTimeDelayChecks < dwTimeNow)
      _status.dwTimeDelayChecks = 0;
  }

  else
    _status.refresh (this);
}


#pragma region Launching

std::wstring
app_record_steam_s::GetJumpListIconPath (launch_config_s* config) const
{
  static SKIF_CommonPathsCache& _path_cache = SKIF_CommonPathsCache::GetInstance ( );

  UNREFERENCED_PARAMETER (config);

  return SK_FormatStringW (LR"(%ws\Assets\Steam\%i\icon-original.ico)",  _path_cache.specialk_userdata, id);
}

std::string
app_record_steam_s::GetStoreLaunchOptions (uint32_t steamAppID)
{
  return SKIF_Steam_GetLaunchOptions (steamAppID, SKIF_Steam_GetCurrentUser(), this);
}

bool
app_record_steam_s::PrefersInstantLaunch (bool viaPlatform, launch_config_s* config) const
{
  static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( );

  // The Steam client only starts its own launch (steam://launch/<id>/dialog), so other launch configs are run directly
  if (config != nullptr && ! ClientCanLaunch (*config) && config->isExecutableFullPathValid ( ))
    return true;

  // Convert all except those where we are dealing with an invalid launch config (e.g. Link2EA)
  return (! viaPlatform && UsesInstantPlay (GetInstantPlayDefault ( )) && config->isExecutableFullPathValid ( ));
}

// Launch Steam game (regular), unless an instant launch was requested
void
app_record_steam_s::Launch (const launch_context_s& ctx)
{
  static SKIF_CommonPathsCache& _path_cache = SKIF_CommonPathsCache::GetInstance ( );
  static SKIF_GamingCollection& _games      = SKIF_GamingCollection::Get ( );

  if (ctx.instant)
  {
    LaunchInstant (ctx);
    return;
  }

  PLOG_VERBOSE << "Performing a Steam launch...";

  bool launchDecision = true;

  // Check localconfig.vdf if user is attempting to launch without Special K
  if (! ctx.usingSK && ! ctx.localInjection)
  {
    if (SKIF_Steam_GetLaunchOptions (id, SKIF_Steam_GetCurrentUser(), this).size() > 0)
    {
      if (SKIF_Util_ToLower (steam.local.launch_option).find("skif ") == 0)
      {
        launchDecision = false;

        // The message is shown as is (not as a format), so percent signs (%) need no escaping
        std::string confirmCopy = steam.local.launch_option;

        SKIF_ImGui_InfoMessage (_("Conflicting configuration"),
                                std::string (_("Could not launch game due to conflicting launch options in Steam:")) + "\n"
                                "\n"
                              +  confirmCopy + "\n"
                                "\n"
                              + _("Please change the launch options in Steam before trying again."));

        PLOG_WARNING << "Steam game " << id << " (" << names.normal << ") was unable to launch due to a conflict with the launch option of Steam: " << confirmCopy;
      }
    }
  }

  if (launchDecision)
  {
    // steam://run/1289310/          <- Always launches using the developer-specified primary launch configuration
    // steam://launch/1289310/dialog <- For games with multiple launch configurations, opens the launch config dialog or uses the user-specified default launch configuration
    std::wstring launchOptions = SK_FormatStringW (LR"(steam://launch/%d/dialog)", id);
    if (SKIF_Util_OpenURI (launchOptions) != 0)
    {
      std::scoped_lock app_lock (_games.GetMutex());

      // Don't check the running state for at least 7.5 seconds
      _status.dwTimeDelayChecks = ctx.timeNow + 7500;
      _status.running           = true;

      std::wstring iconPath = SK_FormatStringW (LR"(%ws\Assets\Steam\%i\icon-original.ico)",  _path_cache.specialk_userdata, id);

      SKIF_Shell_AddJumpList (SK_UTF8ToWideChar (names.normal), L"", launchOptions, L"", iconPath, (! ctx.localInjection && ctx.usingSK));
    }
  }
}

#pragma endregion

#pragma region Library UI

bool
app_record_steam_s::GetInstantPlayDefault (void) const
{
  static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( );

  return _registry.bInstantPlaySteam;
}

std::wstring
app_record_steam_s::GetStoreAssetDirectory (void) const
{
  static SKIF_CommonPathsCache& _path_cache = SKIF_CommonPathsCache::GetInstance ( );

  return SK_FormatStringW (LR"(%ws\Assets\Steam\%i\)",  _path_cache.specialk_userdata, id);
}

std::string
app_record_steam_s::GetLocalizedName (void)
{
  return SK_UseManifestToGetAppName (this);
}

bool
app_record_steam_s::CanCreateDesktopShortcut (void)
{
  return CanLaunchExecutableDirectly ( );
}

std::wstring
app_record_steam_s::GetDesktopShortcutArgs (void)
{
  return app_record_s::GetDesktopShortcutArgs ( ) + L" SKIF_SteamAppId=" + std::to_wstring (id);
}

std::vector <std::pair <std::string, std::string>>
app_record_steam_s::GetStoreDebugFields (void) const
{
  return {
    { "Branch",           steam.branch                                    },
    { "Launch Option",    steam.local.launch_option                       },
    { "Manifest Path",    SK_WideCharToUTF8 (steam.manifest_path)         },
    { "CPU Architecture", std::to_string ((int)common_config.cpu_type)    },
    { "Favorited",        std::to_string (steam.shared.favorite)          },
    { "Hidden",           std::to_string (steam.shared.hidden)            }
  };
}

#pragma endregion

#pragma region Context Menu

void
app_record_steam_s::DrawStoreMenu (void)
{
  static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( );

  if (ImGui::BeginMenuEx ("Steam", ICON_FA_STEAM))
  {
    if (SKIF_ImGui_MenuItemEx2 (L_("Details"), ICON_FA_BARS_STAGGERED, (_registry._StyleLightMode) ? ImColor(0, 0, 0) : ImColor(255, 255, 255)))
      SKIF_Util_OpenURI (L"steam://nav/games/details/" + std::to_wstring (id));

    SKIF_ImGui_SetMouseCursorHand ( );
    SKIF_ImGui_SetHoverText       (SKIF_Util_FormatStringRaw ("steam://nav/games/details/%lu", id));

    if (SKIF_ImGui_MenuItemEx2 ("Steam Input", ICON_FA_GAMEPAD, (_registry._StyleLightMode) ? ImColor(0, 0, 0) : ImColor(255, 255, 255)))
      SKIF_Util_OpenURI (L"steam://controllerconfig/" + std::to_wstring (id));

    SKIF_ImGui_SetMouseCursorHand ( );
    SKIF_ImGui_SetHoverTip        (_("A controller must be connected."));
    SKIF_ImGui_SetHoverText       (SKIF_Util_FormatStringRaw ("steam://controllerconfig/%lu", id));

    if (SKIF_ImGui_MenuItemEx2 (L_("Game properties"), ICON_FA_WRENCH, ImColor(200, 200, 200, 255)))
      SKIF_Util_OpenURI (L"steam://gameproperties/" + std::to_wstring (id));

    SKIF_ImGui_SetMouseCursorHand ( );
    SKIF_ImGui_SetHoverText       (SKIF_Util_FormatStringRaw ("steam://gameproperties/%lu", id));

    ImGui::EndMenu     ( );
  }
}

void
app_record_steam_s::DrawWebsiteMenuItems (void)
{
  static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( );

  if (SKIF_ImGui_MenuItemEx2 ("Steam Community", ICON_FA_STEAM_SYMBOL, ((_registry._StyleLightMode) ? ImColor(0, 0, 0) : ImColor(255, 255, 255))))
    SKIF_Util_OpenURI (L"https://steamcommunity.com/app/" + std::to_wstring (id));

  SKIF_ImGui_SetMouseCursorHand ( );
  SKIF_ImGui_SetHoverText       (SKIF_Util_FormatStringRaw ("https://steamcommunity.com/app/%lu", id));

  if (SKIF_ImGui_MenuItemEx2 ("SteamDB", ICON_FA_DATABASE, ImColor(101, 192, 244, 255)))
    SKIF_Util_OpenURI (L"https://steamdb.info/app/" + std::to_wstring (id));

  SKIF_ImGui_SetMouseCursorHand ( );
  SKIF_ImGui_SetHoverText       (SKIF_Util_FormatStringRaw ("https://steamdb.info/app/%lu", id));
}

void
app_record_steam_s::DrawDeveloperDataMenus (void)
{
  if (SKIF_ImGui_BeginMenuEx2 ("Steam Web API", ICON_FA_DATABASE))
  {
    ImGui::PushID         ("#Storefront");

    // ---

    if (steam.urls.AppDetails.empty())
    {
      steam.urls.AppDetails      = SKIF_SteamWebAPI_AppDetails (id);
      steam.urls.AppDetails_utf8 = SK_WideCharToUTF8 (steam.urls.AppDetails);
    }

    if (SKIF_ImGui_MenuItemEx2 ("/AppDetails/", (const char*)u8"\u2022", ImColor(101, 192, 244, 255)))
      SKIF_Util_OpenURI (steam.urls.AppDetails);

    SKIF_ImGui_SetMouseCursorHand ( );
    SKIF_ImGui_SetHoverText       (steam.urls.AppDetails_utf8.c_str());

    // ---

    if (steam.urls.ISteamUserStats_GetNumberOfCurrentPlayers1.empty())
    {
      steam.urls.ISteamUserStats_GetNumberOfCurrentPlayers1 = SKIF_SteamWebAPI_ISteamUserStats_GetNumberOfCurrentPlayers1 (id);
      steam.urls.ISteamUserStats_GetNumberOfCurrentPlayers1_utf8 = SK_WideCharToUTF8 (steam.urls.ISteamUserStats_GetNumberOfCurrentPlayers1);
    }

    if (SKIF_ImGui_MenuItemEx2 ("/ISteamUserStats/GetNumberOfCurrentPlayers/v1/", (const char*)u8"\u2022", ImColor(101, 192, 244, 255)))
      SKIF_Util_OpenURI (steam.urls.ISteamUserStats_GetNumberOfCurrentPlayers1);

    SKIF_ImGui_SetMouseCursorHand ( );
    SKIF_ImGui_SetHoverText       (steam.urls.ISteamUserStats_GetNumberOfCurrentPlayers1_utf8.c_str());

    // ---

    if (steam.urls.IStoreBrowseService_GetItems1.empty())
    {
      steam.urls.IStoreBrowseService_GetItems1      = SKIF_SteamWebAPI_IStoreBrowseService_GetItems1 (id, "US");
      steam.urls.IStoreBrowseService_GetItems1_utf8 = SK_WideCharToUTF8 (steam.urls.IStoreBrowseService_GetItems1);
    }

    if (SKIF_ImGui_MenuItemEx2 ("/IStoreBrowseService/GetItems/v1/", (const char*)u8"\u2022", ImColor(101, 192, 244, 255)))
      SKIF_Util_OpenURI (steam.urls.IStoreBrowseService_GetItems1.c_str());

    SKIF_ImGui_SetMouseCursorHand ( );
    SKIF_ImGui_SetHoverText       (steam.urls.IStoreBrowseService_GetItems1_utf8.c_str());

    // ---

    ImGui::PopID        ( );
    ImGui::EndMenu      ( );
  }
}

void
app_record_steam_s::DrawDeveloperLaunchConfigItems (launch_config_s& launch)
{
  if (launch.id_steam != -1)
  {
    
    ImGui::Separator ( );

    ImGui::PushID       ("#Steam");
    ImGui::TextDisabled ("Steam Data");
    if (ImGui::MenuItem ("Application ID", std::to_string(launch.id_steam).c_str()))
      SKIF_Util_SetClipboardData (std::to_wstring(launch.id_steam));
    ImGui::PopID        ( );
  }
}

#pragma endregion

#pragma region Library Population

void
app_record_steam_s::RefreshInstallState (void)
{
  if (SKIF_Steam_UpdateAppState (this))
    _status.dwTimeLastChecked = SKIF_Util_timeGetTime1 ( ) + 333UL; // _RefreshInterval

  // Set uninstalled apps id to 0 so that they are filtered out
  if (! _status.installed)
    id = 0;
}

// This populates install_dir for Steam games
void
app_record_steam_s::ResolveInstallDirectory (void)
{
  SK_UseManifestToGetInstallDir (this);
}

// Preload active branch for Steam games
void
app_record_steam_s::ResolveStoreDetails (void)
{
  steam.branch = SK_UseManifestToGetCurrentBranch (this);

  if (! steam.branch.empty())
    PLOG_VERBOSE << "App ID " << id << " has active branch : " << steam.branch;
}

// Parse appinfo data for the current game
// This must be done from the main thread since it also manipulates the app list (SKIF_GamingCollection)
void
app_record_steam_s::LoadStoreDetails (void)
{
  static SKIF_GamingCollection& _games      = SKIF_GamingCollection::Get ( );

  // The appinfo.vdf reader arrives with the first library (SwapInPopulatedGames): until then there is nothing to read
  if (! processed && appinfo != nullptr)
    appinfo->getAppInfo ( id, &_games.GetApps() );
}

// Do not check games that are being updated (aka installed)
//   nor expose the option for shell execute based games (e.g. Link2EA, which requires the Steam client running)
bool
app_record_steam_s::CanLaunchExecutableDirectly (void)
{
  if (launch_configs.empty ( ) || _status.updating)
    return false;

  return launch_configs.begin ( )->second.isExecutableFullPathValid ( );
}

#pragma endregion

#pragma region Run State

app_record_s::ProcessMatch
app_record_steam_s::MatchProcess (const wchar_t* wszExeFile, const wchar_t* wszExePath, DWORD dwExePathLen)
{
  UNREFERENCED_PARAMETER (wszExeFile);

  // The executable of any launch config (the primary one, or another launched instead: see MatchesLaunchExecutable ( ))
  if (MatchesLaunchExecutable (wszExePath, dwExePathLen))
  {
    // Only set the running state if the primary registry monitoring is unavailable
    //   (otherwise the match is still tracked as running_skif, combined with Steam's state in RefreshRunningApps ( ))
    return (steamFallback) ? ProcessMatch::Running : ProcessMatch::PidOnly;
  }

  return ProcessMatch::None;
}

bool
app_record_steam_s::KeepsRunningStateDuringScan (void) const
{
  return (steamRunning || ! steamFallback);
}

bool
app_record_steam_s::IsRunningStateFromClient (void) const
{
  return (steamRunning && ! steamFallback);
}

#pragma endregion

#pragma region Special K Compatibility

// Exclude the local DLL update check for games with known older versions
bool
app_record_steam_s::HasLegacySpecialKVersion (void) const
{
  return (id == 405900 || // Disgaea PC
        //id == 359870 || // FFX/X-2 HD Remaster  // Not compatible with the latest version as of 2026-10-01
        //id == 578330 || // LEGO City Undercover // Do not exclude from the updater as its a part of mainline SK
          id == 429660 || // Tales of Berseria
          id == 372360 || // Tales of Symphonia
        //id == 738540 || // Tales of Vesperia DE // Do not exclude from the updater as mainline SK further improves the game
          id == 351970);  // Tales of Zestiria
}

// Expose installer for those games with better specific mods
bool
app_record_steam_s::HasSpecialKModInstaller (void) const
{
  return (//id == 405900 || // Disgaea PC
          //id == 359870 || // FFX/X-2 HD Remaster  // Not compatible with the latest version as of 2026-10-01
          //id == 578330 || // LEGO City Undercover // Do not exclude from the updater as its a part of mainline SK
            id == 429660 || // Tales of Berseria
            id == 372360    // Tales of Symphonia
          //id == 738540 || // Tales of Vesperia DE
          //id == 351970    // Tales of Zestiria
         );
}

#pragma endregion

#pragma region Artwork

std::wstring
app_record_steam_s::ResolveArtwork (LibraryTexture type, const std::wstring& source, bool& isCustom, bool& isManaged)
{
  static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( );
  static SKIF_CommonPathsCache& _path_cache = SKIF_CommonPathsCache::GetInstance ( );

  // Special K: only custom artwork in Assets\ (otherwise LoadLibraryTexture uses the embedded resources)
  if (IsSpecialK ( ))
  {
    std::wstring load_str = FindCustomArtwork (type);

    isCustom = isManaged = (! load_str.empty ( ));

    return load_str;
  }

  std::wstring SKIFCustomPath  = GetStoreAssetDirectory ( ) + ((type == LibraryTexture::Cover) ? L"cover" : L"icon");
  std::wstring SteamCustomPath = SK_FormatStringW (LR"(%ws\userdata\%i\config\grid\%i)", _path_cache.steam_install, SKIF_Steam_GetCurrentUser ( ), id);

  // Extract a copy of the official Steam icon and save it as a .ico
  if (type == LibraryTexture::Icon)
  {
    std::wstring
      ExtractedIconPath = GetStoreAssetDirectory ( ) + L"icon-original.ico";

    // Only if Steam has an icon for the game (source: from the library cache, which may have none)
    if (! source.empty ( ) && ! PathFileExistsW (ExtractedIconPath.c_str()) && PathFileExistsW (source.c_str()))
      SKIF_Util_SaveImageAsICO (source.c_str(), ExtractedIconPath.c_str(), 32);
  }

  std::wstring load_str = FindCustomArtwork (type);

  isCustom = (! load_str.empty ( ));

  if (! isCustom)
  {
    isManaged = false; // Steam's user-specific custom covers are not managed

    if      (type == LibraryTexture::Cover && (_registry.iPCGWCovers & GetStoreFlag ( )) &&
             PathFileExistsW ((SKIFCustomPath + L"-pcgw.png").c_str()))
    {
      load_str =               SKIFCustomPath + L"-pcgw.png";
      isManaged = true; // PCGW cover is managed!
    }
    else if (type == LibraryTexture::Cover &&
             PathFileExistsW ((SteamCustomPath + L"p.png").c_str()))
      load_str =               SteamCustomPath + L"p.png";
    else if (type == LibraryTexture::Cover &&
             PathFileExistsW ((SteamCustomPath + L"p.jpg").c_str()))
      load_str =               SteamCustomPath + L"p.jpg";
    else {
      load_str =               source;

      // The fallback is normally managed! <%ws\Assets\Steam\%i\cover-original.jpg>
      // The only time it is not is when SKIF is in tinyCovers mode and loaded the original 300x450 cover from the Steam client
      if (load_str.find (L"cover-original.jpg") != std::wstring::npos)
        isManaged = true;
    }
  }

  return load_str;
}

// Cover worker thread: library cache cover, upgraded to the 600x900 cover from the CDN when available
std::wstring
app_record_steam_s::PrepareCoverSource (bool queryPCGW)
{
  static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( );
  static SKIF_CommonPathsCache& _path_cache = SKIF_CommonPathsCache::GetInstance ( );
  static SKIF_GamingCollection& _games      = SKIF_GamingCollection::Get ( );

  // Special K: no store cover
  if (IsSpecialK ( ))
    return L"";

  std::wstring load_str;

  std::wstring load_str_2x (
    SK_FormatStringW (LR"(%ws\Assets\Steam\%i\)", _path_cache.specialk_userdata, id)
  );

  std::error_code ec;
  // Create any missing directories
  if (! std::filesystem::exists (            load_str_2x, ec))
        std::filesystem::create_directories (load_str_2x, ec);

  load_str_2x += L"cover-original.jpg";
  load_str     = _GetClientCoverPath (id, common_config.boxart_hash); // Also what the cover lookups ahead check

  // Decided on the main thread (SKIF_LibraryArtwork::StartCoverWorker), which also marks tex_cover.queriedPCGW
  if (queryPCGW && ! _games.MetaDB_IsCoverMiss (this, "pcgw") && SKIF_Steam_IdentifyAssetPCGW (id) == SKIF_CoverResult::NotFound)
    _games.MetaDB_SetCoverMiss (this, "pcgw");

  // Regular files only: with an unknown boxart hash, load_str is just the app's librarycache folder
  auto _IsFile = [](const std::wstring& path) -> bool
  {
    DWORD dwAttributes = GetFileAttributesW (path.c_str ());
    return (dwAttributes != INVALID_FILE_ATTRIBUTES && ! (dwAttributes & FILE_ATTRIBUTE_DIRECTORY));
  };

  bool hasClientCover = _IsFile (load_str);    // The Steam client's library cache copy (600x900, sometimes really 300x450)
  bool hasSKIFCover   = _IsFile (load_str_2x); // SKIF's downloaded 600x900_2x copy
  bool useLowRes      = (_registry._UseLowResCovers && ! _registry._UseLowResCoversHiDPIBypass);

  // Whether to ask the Steam store / CDN for the cover: not in low bandwidth mode, nor when neither had one recently (db.json)
  auto _CanDownload = [&](void) -> bool
  {
    return (! _registry.bLowBandwidthMode && ! _games.MetaDB_IsCoverMiss (this, "store"));
  };

  // Steam typically uses one of two different CDNs:
  // * CloudFlare : https://cdn.cloudflare.steamstatic.com/steam/apps/2673660/library_600x900_2x.jpg
  // * Akamai     :        https://steamcdn-a.akamaihd.net/steam/apps/2673660/library_600x900_2x.jpg
  // Historically the Akamai CDN has been ever so slightly more reliable than the CloudFlare CDN.
  // SKIF_Steam_GetCoverURI ( ) looks the asset up through the Steam store API instead.

  // Neither the Steam client nor SKIF has a copy: download one (also with low-res covers, as anything beats a missing cover)
  if (! hasClientCover && ! hasSKIFCover)
  {
    // ... but only if low bandwidth mode is disabled (and neither had one recently)
    if (_CanDownload ( ))
    {
      std::wstring url = SKIF_Steam_GetCoverURI (id, true);

      if (! url.empty ( ))
        _DownloadSteamCover (this, url, load_str_2x);

      if (! _IsFile (load_str_2x))
        PLOG_WARNING << "Could not find a cover asset for app ID " << id;
    }

    if (_IsFile (load_str_2x))
      load_str = load_str_2x;
  }

  // Only SKIF's copy exists: use it (also with low-res covers)
  else if (! hasClientCover)
    load_str = load_str_2x;

  // Do not load a high-res copy if low-res covers are being used,
  //   as in those scenarios we prefer to load the original 300x450 cover
  else if (! useLowRes)
  {
    std::wstring load_str_final = load_str;

    // If 600x900 exists but 600x900_x2 cannot be found
    if (! hasSKIFCover)
    {
      DirectX::TexMetadata meta = { };

      // Load the metadata from 600x900, but only if low bandwidth mode is not enabled (and the store had a cover recently)
      if ( _CanDownload ( ) &&
            SUCCEEDED (
            DirectX::GetMetadataFromWICFile (
              load_str.c_str (),
                DirectX::WIC_FLAGS_FILTER_POINT,
                  meta
              )
            )
          )
      {
        // If the image is in reality 300x450, which indicates a real cover,
        //   download the real 600x900 cover and store it in _x2
        if (meta.width  == 300 &&
            meta.height == 450)
        {
          std::wstring url = SKIF_Steam_GetCoverURI (id, true);

          // Not found (e.g. no longer on the store): keep the Steam client's cover
          if (! url.empty ( ))
          {
            _DownloadSteamCover (this, url, load_str_2x);

            if (_IsFile (load_str_2x))
              load_str_final = load_str_2x;
          }
        }
      }
    }

    // If 600x900_x2 exists, check the last modified time stamps
    else {
      WIN32_FILE_ATTRIBUTE_DATA faX1{}, faX2{};

      // ... but only if low bandwidth mode is disabled (and the store had a cover recently: SKIF's copy is kept otherwise)
      if (GetFileAttributesEx (load_str   .c_str (), GetFileExInfoStandard, &faX1) &&
          GetFileAttributesEx (load_str_2x.c_str (), GetFileExInfoStandard, &faX2))
      {
        // If 600x900 has been edited after 600_900_x2,
        //   download new copy of the 600_900_x2 cover
        if (CompareFileTime (&faX1.ftLastWriteTime, &faX2.ftLastWriteTime) == 1 && _CanDownload ( ))
        {
          DeleteFile (load_str_2x.c_str ());

          std::wstring url = SKIF_Steam_GetCoverURI (id, true);

          if (! url.empty ( ))
            _DownloadSteamCover (this, url, load_str_2x);
        }
      }

      // If 600x900_x2 exists now, load it
      if (_IsFile (load_str_2x))
        load_str_final = load_str_2x;
    }

    load_str = load_str_final;
  }

  return load_str;
}

std::wstring
app_record_steam_s::GetIconSource (void) const
{
  static SKIF_CommonPathsCache& _path_cache = SKIF_CommonPathsCache::GetInstance ( );

  if (IsSpecialK ( ))
    return L"sk_icon.jpg";

  return SK_FormatStringW(LR"(%ws\appcache\librarycache\%i\%hs.jpg)", _path_cache.steam_install, id, common_config.icon_hash.c_str ()); //L"_icon.jpg"
}

bool
app_record_steam_s::PrepareIconSource (void)
{
  static SKIF_GamingCollection& _games      = SKIF_GamingCollection::Get ( );

  if (IsSpecialK ( ))
    return true;

  // The appinfo.vdf reader arrives with the full library (SwapInPopulatedGames), but the early library (the first library
  //   of a session, see SwapInEarlyGames) can show Steam games before that: their icons wait for it, as the icon hash
  //     comes from appinfo.vdf
  if (appinfo == nullptr)
    return false;

  appinfo->getAppInfo ( id, &_games.GetApps() );

  return true;
}

bool
app_record_steam_s::WantsPCGWCover (void) const
{
  static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( );

  return ((_registry.iPCGWCovers & GetStoreFlag ( )) && ! IsSpecialK ( ));
}

// We may also store a PCGW cover that we must reset
bool
app_record_steam_s::DeleteStoreCoverFiles (const std::wstring& assetDir)
{
  tex_cover.queriedPCGW = false;

  return DeleteFile ((assetDir + L"cover-pcgw.png").c_str());
}

#pragma endregion

#pragma region IGDB covers

bool
app_record_steam_s::WantsIGDBCover (void) const
{
  static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( );

  return ((_registry.iIGDBCovers & GetStoreFlag ( )) && ! IsSpecialK ( ));
}

// Cover worker thread: by Steam app ID, else by name
SKIF_CoverResult
app_record_steam_s::DownloadIGDBCover (const std::wstring& targetPath)
{
  SKIF_CoverResult result = SKIF_IGDB_DownloadCover (SKIF_IGDB_Source::Steam, std::to_string (id), targetPath);

  return (result == SKIF_CoverResult::Found) ? result
                                             : SKIF_CoverResult_Combine (result, app_record_s::DownloadIGDBCover (targetPath));
}

#pragma endregion
