#include <regex>
#include <cwctype>
#include <regex>
#include <iostream>
#include <locale>
#include <codecvt>
#include <fstream>
#include <filesystem>
#include <string>
#include <sstream>
#include <concurrent_queue.h>
#include <memory>
#include <map>
#include <unordered_map>
#include <thread>
#include <functional>
#include <algorithm>
#include <mutex>
#include <Shlwapi.h>
#include <process.h>
#include <ctime>
#include <iomanip>

#include <utility/games.h>
#include <SKIF.h>
#include <utility/utility.h>
#include "stores/Steam/apps_ignore.h"
#include <utility/injection.h>
#include <utility/fsutil.h>
#include <stores/GOG/gog_library.h>
#include <stores/epic/epic_library.h>
#include <stores/EA/ea_library.h>
#include <stores/itch/itch_library.h>
#include <stores/Ubisoft/ubisoft_library.h>
#include <stores/Xbox/xbox_library.h>
#include <stores/SKIF/custom_library.h>
#include <stores/SKIF/skiv_library.h>

// Registry Settings
#include <utility/registry.h>
#include <utility/launch_behaviors.h>
#include <stores/Steam/steam_library.h>

// Stuff
#include <utility/skif_imgui.h>

// Last, as it defines short macros such as _ ( )
#include <utility/l10n.h>

CONDITION_VARIABLE LibRefreshPaused = { };

#pragma region Trie Keyboard Hint Search

// Iterative function to insert a key in the Trie
void
Trie::insert (const std::string& key)
{
  // Characters outside 0-127 have no node (char is signed: they would index outside the node)
  for (const char c : key)
    if (static_cast <unsigned char> (c) >= CHAR_SIZE)
      return;

  // start from root node
  Trie* curr = this;
  for (const char c : key)
  {
    auto& next = curr->character [static_cast <unsigned char> (c)];

    // create a new node if path doesn't exists
    if (next == nullptr)
        next = std::make_unique <Trie> ( );

    // go to next node
    curr = next.get ( );
  }

  // mark current node as leaf
  curr->isLeaf = true;
}

// Iterative function to search a key in Trie. It returns true
// if the key is found in the Trie, else it returns false
bool
Trie::search (const std::string& key) const
{
  const Trie* curr = this;
  for (const char c : key)
  {
    if (static_cast <unsigned char> (c) >= CHAR_SIZE)
      return false;

    // go to next node
    curr = curr->character [static_cast <unsigned char> (c)].get ( );

    // if string is invalid (reached end of path in Trie)
    if (curr == nullptr)
      return false;
  }

  // if current node is a leaf and we have reached the
  // end of the string, return true
  return curr->isLeaf;
}

void
InsertTrieKey (app_entry_t* app, Trie* labels)
{
  static SKIF_RegistrySettings& _registry = SKIF_RegistrySettings::GetInstance ( );

  std::string all_upper = SKIF_Util_ToUpper (app->first),
              all_upper_alnum;

  for (const char c : app->first)
  {
    if (! ( isalnum (static_cast <unsigned char> (c)) || isspace (static_cast <unsigned char> (c)) )) // Negative values are undefined for these
      continue;

    all_upper_alnum += (char)toupper (static_cast <unsigned char> (c));
  }

  size_t stripped = 0;

  if (_registry.bLibraryIgnoreArticles)
  {
    static const
      std::string toSkip [] =
      {
        std::string ("A "),
        std::string ("AN "),
        std::string ("THE ")
      };

    for ( auto& skip_ : toSkip )
    {
      if (all_upper_alnum.find (skip_) == 0)
      {
        all_upper_alnum =
          all_upper_alnum.substr (
            skip_.length ()
          );

        stripped = skip_.length ();
        break;
      }
    }
  }

  std::string trie_builder;

  for ( const char c : all_upper_alnum)
  {
    trie_builder += c;

    labels->insert (trie_builder);
  }

  app->second->names.normal          = app->first;
  app->second->names.all_upper       = all_upper;
  app->second->names.all_upper_alnum = all_upper_alnum;
  app->second->names.pre_stripped    = stripped;
}

#pragma endregion



// This sorts the app vector
void
SKIF_GamingCollection::SortApps (app_list_t *apps)
{
  // Not needed for the library worker's own list (see tl_isLibraryWorker)
  std::unique_lock <std::recursive_mutex> app_lock (SKIF_GamingCollection::Get().GetMutex(), std::defer_lock);

  if (! tl_isLibraryWorker)
    app_lock.lock ( );

  static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( );

  // The base sort is by name
  std::stable_sort ( apps->begin (),
                     apps->end   (),
    []( const app_entry_t& a,
        const app_entry_t& b ) -> int
    {
      return a.second->names.all_upper_alnum.compare(
             b.second->names.all_upper_alnum
      ) < 0;
    }
  );

  // Then we apply any overarching custom sort
  switch (_registry.iLibrarySort)
  {

  case 1: // Sorting by used count
    PLOG_VERBOSE << "Sorting by used count...";
    std::stable_sort ( apps->begin (),
                       apps->end   (),
      []( const app_entry_t& a,
          const app_entry_t& b ) -> int
      {
        return a.second->skif.uses >
               b.second->skif.uses;
      }
    );
    break;

  case 2: // Sorting by last used
    PLOG_VERBOSE << "Sorting by last used...";
    std::stable_sort ( apps->begin (),
                       apps->end   (),
      []( const app_entry_t& a,
          const app_entry_t& b ) -> int
      {
        return a.second->skif.used.compare(
               b.second->skif.used
        ) > 0;
      }
    );
    break;
  }

  // Now we sort by the pinned state
  std::stable_sort ( apps->begin (),
                     apps->end   (),
    []( const app_entry_t& a,
        const app_entry_t& b ) -> int
    {
      // Use the highest value between SKIF's pinned value, or 0 / Steam's pinned value if SKIF's is unset
      return std::max (a.second->skif.pinned, (a.second->skif.pinned == -1) ? a.second->GetClientFavorite ( ) : 0) >
             std::max (b.second->skif.pinned, (b.second->skif.pinned == -1) ? b.second->GetClientFavorite ( ) : 0);
    }
  );

  // We need an iterator at the unpinned entries to sort the rest separately
  auto   it  = apps->begin ();
  while (it != apps->end   ())
  {
    auto& item = *it;
    if (std::max (item.second->skif.pinned, (item.second->skif.pinned == -1) ? item.second->GetClientFavorite ( ) : 0) == 0)
      break;

    it++;
  }

  // Then sort unpinned entires by category
  std::stable_sort ( it,
                     apps->end   (),
    []( const app_entry_t& a,
        const app_entry_t& b ) -> int
    {
      return a.second->skif.category.compare(
             b.second->skif.category) < 0;
    }
  );

  // And move all uncategorized entries last
  std::stable_partition ( it,
                          apps->end   (),
    []( const app_entry_t& a ) -> bool
    {
      return ! a.second->skif.category.empty();
    }
  );
}




#pragma region RefreshRunningApps

void
SKIF_GamingCollection::RefreshRunningApps (app_list_t *apps, bool forced)
{
  static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( );
  static SKIF_CommonPathsCache& _path_cache = SKIF_CommonPathsCache::GetInstance ( );

  static DWORD lastGameRefresh = 0;
  static std::wstring exeSteam = L"steam.exe";


  DWORD        current_time = SKIF_Util_timeGetTime ( );
  static DWORD last_checked = 0;

  bool any_running      = false;
  bool focused          = SKIF_ImGui_IsFocused ();
  int  focus_multiplier = focused ? 1 : 10;

  // Runs on SKIF_LibRefreshWorker: ImGui is not thread-safe, so the mouse state comes from s_bAnyMouseDownUI (set by the main thread)
  if (forced || (current_time > lastGameRefresh + 666 * focus_multiplier && current_time > last_checked + 333UL * focus_multiplier && (! s_bAnyMouseDownUI.load ( ))))
  {
    // The main thread must hold this lock as well whenever it changes the app list or an app's launch configs
    //   (e.g. LoadStoreDetails ( ), which rebuilds launch_configs), as the loop below reads them
    std::scoped_lock app_lock (SKIF_GamingCollection::Get().GetMutex());

    if (! forced)
      last_checked = current_time;

    bool new_steamRunning = false;

    // Stage the current state, it will be pushed to the actual state at the end of the function.
    //
    //   This avoids issues with the UI thread reading the state while we are in the middle of refreshing.
    for (auto& app : *apps)
    {
      if (app.second->_status.running)
        any_running = true;

      app.second->_staging.running_pid  = app.second->_status.running_pid;
      app.second->_staging.running      = app.second->_status.running;
      app.second->_staging.running_skif = app.second->_status.running_skif;

      if (app.second->_status.dwTimeDelayChecks > current_time && (! forced))
        continue;

      app.second->_staging.running_pid  = 0;
      app.second->_staging.running_skif = 0;

      // Some store clients keep their own running state (Steam, unless in process fallback without the client)
      if (app.second->KeepsRunningStateDuringScan ( ))
        continue;

      app.second->_staging.running = false;
    }

    PROCESSENTRY32W none = { },
                    pe32 = { };

    SK_AutoHandle hProcessSnap (
      CreateToolhelp32Snapshot (TH32CS_SNAPPROCESS, 0)
    );

    if ((intptr_t)hProcessSnap.m_h > 0)
    {
      pe32.dwSize = sizeof (PROCESSENTRY32W);
      std::wstring exeFileLast, exeFileNew;

      if (Process32FirstW (hProcessSnap, &pe32))
      {
        do
        {
          SetLastError (NO_ERROR);
          CHandle hProcess (OpenProcess (PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe32.th32ProcessID));
          // Use PROCESS_QUERY_LIMITED_INFORMATION since that allows us to retrieve exit code/full process name for elevated processes

          if (hProcess == nullptr)
            continue;

          exeFileNew = pe32.szExeFile;

          // Skip duplicate processes
          // NOTE: Potential bug is that Epic, GOG and SKIF Custom games with two running and identically named executables (launcher + game) may not be detected as such
          if (exeFileLast == exeFileNew)
            continue;

          exeFileLast = exeFileNew;

          // Recognize that the Steam client is running
          if (_wcsnicmp (exeFileLast.c_str(), exeSteam.c_str(), exeSteam.length()) == 0)
          {
            new_steamRunning = true;
            continue;
          }

          bool accessDenied =
            GetLastError ( ) == ERROR_ACCESS_DENIED;

          // Get exit code to filter out zombie processes
          DWORD dwExitCode = 0;
          GetExitCodeProcess (hProcess, &dwExitCode);

          WCHAR szExePath     [MAX_PATH + 2] = { };
          DWORD szExePathLen = MAX_PATH + 2; // Specifies the size of the lpExeName buffer, in characters.

          if (! accessDenied)
          {
            // If the process is not active any longer, skip it (terminated or zombie process)
            if (dwExitCode != STILL_ACTIVE)
              continue;

            // See if we can retrieve the full path of the executable
            if (! QueryFullProcessImageName (hProcess, 0, szExePath, &szExePathLen))
              szExePathLen = 0;
          }

          for (auto& app : *apps)
          {
            if (app.second->_status.dwTimeDelayChecks > current_time && (! forced))
              continue;

            if (! app.second->launch_configs.contains (0))
              continue;

            // Store-specific matching (Xbox: process name; Steam: PID only while the client owns the running state)
            app_record_s::ProcessMatch match =
              app.second->MatchProcess (pe32.szExeFile, szExePath, szExePathLen);

            if (match == app_record_s::ProcessMatch::None)
              continue;

            app.second->_staging.running_pid  = pe32.th32ProcessID;
            app.second->_staging.running_skif = true; // Used when the store client owns the running state (PidOnly)

            if (match == app_record_s::ProcessMatch::PidOnly)
              continue;

            app.second->_staging.running     = true;
            break;
          }

          if (! _registry.bWarningRTSS        &&
              ! SKIF_ImGui_IsAnyPopupOpen ( ) &&
              ! wcscmp (pe32.szExeFile, L"RTSS.exe"))
          {
            _registry.bWarningRTSS = true;
            _registry.regKVWarningRTSS.putData (_registry.bWarningRTSS);

            const char* error_title =
              _("One-time warning about RTSS.exe");
            // TRANSLATORS: 'Use Microsoft Detours API hooking' is an option of RTSS (in English)
            const std::string error_label =
              std::string (_("RivaTuner Statistics Server (RTSS) occasionally conflicts with Special K.\n"
                             "Try closing it down if Special K does not behave as expected, or enable\n"
                             "the option 'Use Microsoft Detours API hooking' in the settings of RTSS.\n"
                             "\n"
                             "If you use MSI Afterburner, try closing it as well as otherwise it will\n"
                             "automatically restart RTSS silently in the background."))
              + "\n\n" + _("This warning will not appear again.");

            SKIF_ImGui_InfoMessage (error_title, error_label);
          }

        } while (Process32NextW (hProcessSnap, &pe32));
      }
    }

    steamRunning = new_steamRunning;

    if (! forced)
      lastGameRefresh = current_time;
  }


  // Instant Play monitoring...

  for (auto& monitored_app : SKIF_GamingCollection::Get ( ).GetInstantPlayProcesses ( ))
  {
    if (monitored_app.id != 0)
    {
      HANDLE hProcess      = monitored_app.hProcess.load();
      HANDLE hWorkerThread = monitored_app.hWorkerThread.load();
      int    iReturnCode   = monitored_app.iReturnCode.load();
      DWORD  dwProcessId   = monitored_app.dwProcessId.load();

      for (auto& app : *apps)
      {
        if (monitored_app.id       ==      app.second->id &&
            monitored_app.store_id == (int)app.second->store)
        {
          app.second->_staging.running      = 1;
          app.second->_staging.running_skif = 1; // The store client (Steam) is unaware of processes SKIF launched itself

          // Failed start -- let's clean up the wrong data
          if (iReturnCode > 0)
          {
            PLOG_ERROR << "Worker thread for launching app ID " << monitored_app.id << " from platform ID " << monitored_app.store_id << " failed!";
            app.second->_staging.running      =  0;
            app.second->_staging.running_skif =  0;
            app.second->_status .running_skif =  0;

            monitored_app.id               =  0;
            monitored_app.store_id         = -1;
            monitored_app.iReturnCode.store (-1);
            monitored_app.dwProcessId.store ( 0);

            if (hProcess != NULL)
            {
              CloseHandle (hProcess);
              hProcess = NULL;
              monitored_app.hProcess.store(NULL);
            }

            // Clean up these as well if they haven't been done so yet
            if (hWorkerThread != NULL)
            {
              CloseHandle(hWorkerThread);
              hWorkerThread = NULL;
              monitored_app.hWorkerThread.store(NULL);
            }
          }

          // Monitor the external process primarily
          if (hProcess != NULL)
          {
            if (WAIT_OBJECT_0 == WaitForSingleObject (hProcess, 0))
            {
              PLOG_DEBUG << "Game process (PID " << dwProcessId << ") for app ID " << monitored_app.id << " from platform ID " << monitored_app.store_id << " has ended!";
              app.second->_staging.running      = 0;
              app.second->_status .running      = 0;
              app.second->_staging.running_skif = 0;
              app.second->_status .running_skif = 0;

              monitored_app.id              =  0;
              monitored_app.store_id        = -1;
              monitored_app.dwProcessId.store (0);

              CloseHandle (hProcess);
              hProcess = NULL;
              monitored_app.hProcess.store(NULL);

              // Clean up these as well if they haven't been done so yet
              if (hWorkerThread != NULL)
              {
                CloseHandle(hWorkerThread);
                hWorkerThread = NULL;
                monitored_app.hWorkerThread.store(NULL);
              }

              PostMessage (SKIF_ImGui_hWnd, WM_NULL, 0x0, 0x0);
            }
          }

          // If we cannot monitor the game process, monitor the worker thread
          if (hWorkerThread != NULL)
          {
            if (WAIT_OBJECT_0 == WaitForSingleObject (hWorkerThread, 0))
            {
              PLOG_DEBUG << "Worker thread for launching app ID " << monitored_app.id << " from platform ID " << monitored_app.store_id << " has ended!";

              CloseHandle (hWorkerThread);
              hWorkerThread = NULL;
              monitored_app.hWorkerThread.store(NULL);
            }
          }
        }
      }
    }
  }

  {
    std::scoped_lock app_lock (SKIF_GamingCollection::Get().GetMutex());

    // Push staging changes to actual state
    for (auto& app : *apps)
    {
      // The store client owns the running state (Steam: client running, registry monitoring available),
      //   but is unaware of processes SKIF launched itself (instant play, custom launch configs), so combine it with SKIF's own tracking
      if (app.second->IsRunningStateFromClient ( ))
      {
        if (app.second->_staging.running_skif || app.second->_status.running_skif)
          any_running = true;

        if (app.second->_status.dwTimeDelayChecks > current_time && (! forced))
          continue;

        app.second->_status.running_skif = app.second->_staging.running_skif;
        app.second->_status.running_pid  = app.second->_staging.running_pid;
        app.second->_status.running      = (app.second->_status.running_client || app.second->_status.running_skif);
        continue;
      }

      if (app.second->_staging.running || app.second->_status.running)
        any_running = true;

      if (app.second->_status.dwTimeDelayChecks > current_time && (! forced))
          continue;

      app.second->_status.running      = app.second->_staging.running;
      app.second->_status.running_pid  = app.second->_staging.running_pid;
      app.second->_status.running_skif = app.second->_staging.running_skif;
    }
  }

  // If any game is running, and SKIF is not focused, then trigger a repaint every 2 seconds
  //   to ensure the running state is updated without any user input.
  if (any_running)
  {
    WINDOWINFO                       wndInfo = { .cbSize = sizeof (WINDOWINFO) };
    GetWindowInfo (SKIF_ImGui_hWnd, &wndInfo);

    if ((wndInfo.dwStyle & WS_ACTIVECAPTION) == 0)
    {
      Sleep (2000UL);

      PostMessage (SKIF_ImGui_hWnd, WM_NULL, 0x0, 0x0);
    }
  }
}

#pragma endregion


#pragma region Library Population

// Defined in tabs/library.cpp
extern bool SKIF_STEAM_OWNER;
extern concurrency::concurrent_queue <IUnknown *> SKIF_ResourcesToFree;

struct SKIF_GamingCollection::worker_s {
  AppList                 apps       = { };
  std::set <std::string>  apptickets = { };
  SteamId3_t              steam_user = 0;
  Trie                    labels     = { };
  HANDLE                  hWorker    = NULL;
  int                     iWorker    = 0;
  std::atomic <bool>      done       = false; // Set by the worker once it no longer uses this (see IsPopulateFinished)
  bool                    pcores     = false; // First refresh of the session (launch): its threads run on the P-cores
  std::unique_ptr <skValveDataFile>
                          appinfo    = nullptr; // Steam's appinfo.vdf, read by the worker (see SwapInPopulatedGames)
  std::vector <std::wstring>
                          assetDirs  = { };     // See GetKnownAssetDirectories ( )

  // The early library (the first library of a session, see LibraryWorkerThread): copies of the records of the stores
  //   scanned first, and their labels. The worker fills them, then sets earlyReady; from then on they are the main
  //     thread's (SwapInEarlyGames).
  std::atomic <bool>      earlyReady  = false;
  bool                    earlyTaken  = false; // Main thread: swapped in
  AppList                 earlyApps   = { };
  Trie                    earlyLabels = { };
};

bool
SKIF_GamingCollection::PopulateGames (void)
{
  static SKIF_CommonPathsCache& _path_cache = SKIF_CommonPathsCache::GetInstance ( );

  if (m_worker != nullptr)
    return false;

  // This relies on _path_cache having been initialized, so it cannot be done in the constructor
  if (m_metadataPath.empty ( ))
    m_metadataPath = SK_FormatStringW(LR"(%ws\Assets\db.json)", _path_cache.specialk_userdata);

  PLOG_INFO << "Populating library list...";

  // The Steam appinfo.vdf reader is reset by the library worker, which reads the file (all of it, which takes several
  //   ms), and SwapInPopulatedGames ( ) hands it over. Until then the current reader (if any) stays in use.

  m_worker = new worker_s;
  m_worker->steam_user = SKIF_Steam_GetCurrentUser ( );

  // The user waits on the library at launch, so that refresh runs on the P-cores; later ones keep the process default
  //   (E-cores, see SKIF_Util_SetProcessPrefersECores)
  static bool firstRefresh = true;
  m_worker->pcores = firstRefresh;
  firstRefresh     = false;

  HANDLE hWorkerThread = (HANDLE)
  _beginthreadex (nullptr, 0x0, LibraryWorkerThread, m_worker, 0x0, nullptr);

  bool threadCreated = (hWorkerThread != NULL);

  if (threadCreated)
  {
    m_worker->hWorker = hWorkerThread;
    m_worker->iWorker = 1;
  }
  else // Someting went wrong during thread creation, so free up the memory we allocated earlier
  {
    delete m_worker;
    m_worker = nullptr;
  }

  return threadCreated;
}

bool
SKIF_GamingCollection::IsPopulating (void) const
{
  return (m_worker != nullptr);
}

bool
SKIF_GamingCollection::IsEarlyLibraryReady (void) const
{
  return (m_worker != nullptr && m_worker->iWorker == 1 && ! m_worker->earlyTaken &&
          m_worker->earlyReady.load ( ) && ! m_worker->done.load ( ));
}

bool
SKIF_GamingCollection::IsPopulateFinished (void) const
{
  // Not the thread handle: the worker posts WM_SKIF_ICON to wake the main thread just after setting done, and could
  //   otherwise still be running during the frames that message adds, leaving the results waiting for the next wake
  return (m_worker != nullptr && m_worker->iWorker == 1 && m_worker->done.load ( ));
}

app_record_s*
SKIF_GamingCollection::Find (app_record_s::Store store, uint32_t appid)
{
  for (auto& app : m_apps)
  {
    if (app.second->id    != 0     &&
        app.second->id    == appid &&
        app.second->store == store)
      return app.second.get ( );
  }

  return nullptr;
}

std::shared_ptr <app_record_s>
SKIF_GamingCollection::FindShared (const app_key_s& key)
{
  for (auto& app : m_apps)
  {
    if (app.second->id    != 0         &&
        app.second->id    == key.appid &&
        app.second->store == key.store)
      return app.second;
  }

  return nullptr;
}

// Workers still using a record that is replaced here keep it alive (shared_ptr), so nothing waits for them
void
SKIF_GamingCollection::SwapInEarlyGames (bool* pChanged)
{
  if (pChanged != nullptr)
    *pChanged = true;

  if (! IsEarlyLibraryReady ( ))
    return;

  std::scoped_lock app_lock (m_apps_mutex);

  m_worker->earlyTaken = true;

  _SwapInApps (m_worker->earlyApps, pChanged);

  m_tLabels = std::move (m_worker->earlyLabels);

  // The rest stays with the worker until its full library is swapped in: the Steam app tickets, the known asset folders
  //   (the cover caches of games not in the library yet would otherwise be cleaned up), the appinfo.vdf reader
  m_worker->earlyApps.clear ( );
  m_worker->earlyLabels = Trie { };

  PLOG_VERBOSE << "Swapped in the early library data (the stores scanned so far)!";
}

void
SKIF_GamingCollection::SwapInPopulatedGames (bool* pChanged)
{
  if (pChanged != nullptr)
    *pChanged = true;

  if (! IsPopulateFinished ( ))
    return;

  std::scoped_lock app_lock (m_apps_mutex);

  _SwapInApps (m_worker->apps, pChanged);

  m_apptickets = std::move (m_worker->apptickets); // The worker is discarded after the swap
  m_tLabels    = std::move (m_worker->labels); // Trie is move-only (it owns its nodes)
  m_assetDirs  = std::move (m_worker->assetDirs);

  // The Steam appinfo.vdf reader the worker created
  appinfo = std::move (m_worker->appinfo);

  CloseHandle (m_worker->hWorker);
  m_worker->hWorker = NULL;
  m_worker->iWorker = 2;
  m_worker->labels  = Trie { };
  m_worker->apps.clear ();
  m_worker->apptickets.clear();
  m_worker->earlyApps.clear ( ); // An early library that was never swapped in
  m_worker->earlyLabels = Trie { };

  delete m_worker;
  m_worker = nullptr;

  PLOG_VERBOSE << "Swapped in the new library data (collection)!";
}

// Under m_apps_mutex. Replaces the app list with apps (the worker's full library, or its early library), keeping the
//   current records that are unchanged (see SwapInPopulatedGames in games.h)
void
SKIF_GamingCollection::_SwapInApps (AppList& apps, bool* pChanged)
{
  // Indexed by store + app ID instead of searching the current list for every game
  auto _Key = [](const app_record_s& record) -> uint64_t
  {
    return (static_cast <uint64_t> (record.store) << 32) | static_cast <uint64_t> (record.id);
  };

  // The games shown (entries with ID 0 are not), in order
  auto _ShownKeys = [&](const AppList& list) -> std::vector <uint64_t>
  {
    std::vector <uint64_t> keys;
    keys.reserve (list.size ( ));

    for (auto& app : list)
      if (app.second != nullptr && app.second->id != 0)
        keys.push_back (_Key (*app.second));

    return keys;
  };

  // Nothing shown changes if the same games are shown in the same order and every record is kept
  bool changed = (! m_populatedOnce.load ( ) || _ShownKeys (m_apps) != _ShownKeys (apps));

  std::unordered_map <uint64_t, app_entry_t*> current;
  current.reserve (m_apps.size ( ));

  for (auto& app : m_apps)
    if (app.second->id != 0)
      current.emplace (_Key (*app.second), &app); // First match wins

  // Counted for the log: shown games that are new, gone, kept or replaced
  int added = 0, removed = 0, kept = 0, replaced = 0;

  for (auto& app : apps)
  {
    if (app.second->id == 0)
      continue;

    auto it = current.find (_Key (*app.second));

    // A new game (its icon loads as it is drawn)
    if (it == current.end ( ))
    {
      changed = true;
      added++;
      continue;
    }

    app_entry_t& cur = *it->second;
    current.erase (it); // Each current record is used once

    // Same library data: keep the current record, along with everything loaded into it since (store details and
    //   injection state from its selection, run state, icon), so the game is shown exactly as before
    if (cur.first == app.first && cur.second->HasSameLibraryData (*app.second))
    {
      app.second = std::move (cur.second);
      kept++;
      continue;
    }

    // Changed: use the new record, but carry over what doesn't come from the library data
    changed = true;
    replaced++;

    // The icon (it stays the same unless the icon itself changed, which reloads it)
    if (cur.second->tex_icon.texture.p != nullptr)
    {
      app.second->tex_icon         = std::move (cur.second->tex_icon); // Move it over
      app.second->tex_icon.iWorker = 2;
      cur.second->tex_icon         = { }; // Not for release
    }

    // An icon still loading: its result is put on this record (found by its key), so don't start another
    else if (cur.second->tex_icon.iWorker == 1)
      app.second->tex_icon.iWorker = 1;

    // The thumbnail (grid view), with its state: a load in flight is put on this record (its request matches)
    app.second->tex_thumb = std::move (cur.second->tex_thumb);
    cur.second->tex_thumb = { }; // Not for release

    // The run state, until SKIF_LibRefreshWorker checks it again (it would otherwise blink out for a moment)
    if (cur.second->_status.running != 0 && app.second->_status.running == 0)
    {
      app.second->_status .running      = cur.second->_status .running;
      app.second->_status .running_pid  = cur.second->_status .running_pid;
      app.second->_status .running_skif = cur.second->_status .running_skif;
      app.second->_staging.running      = cur.second->_staging.running;
      app.second->_staging.running_pid  = cur.second->_staging.running_pid;
      app.second->_staging.running_skif = cur.second->_staging.running_skif;
    }
  }

  // The current records left unmatched are the games no longer shown
  removed = static_cast <int> (current.size ( ));

  PLOG_VERBOSE << "Library refresh: " << added    << " added, "
                                      << removed  << " removed, "
                                      << kept     << " kept, "
                                      << replaced << " replaced"
                                      << ((! m_populatedOnce.load ( )) ? " (first library)" :
                                          (! changed)                  ? " (unchanged)"     : "") << ".";

  // Push the icons and thumbnails of the records not carried over for release
  for (auto& app : m_apps)
  {
    if (app.second != nullptr && app.second->tex_icon.texture.p != nullptr)
    {
      SKIF_ResourcesToFree.push(app.second->tex_icon.texture.p);
      app.second->tex_icon.texture.p = nullptr;
    }

    if (app.second != nullptr && app.second->tex_thumb.texture.p != nullptr)
    {
      SKIF_ResourcesToFree.push(app.second->tex_thumb.texture.p);
      app.second->tex_thumb.texture.p = nullptr;
    }
  }

  // Insert new data (the current records not kept are freed, unless a worker still holds one)
  m_apps       = std::move (apps);

  m_populatedOnce.store (true);
  m_swapCount++;

  if (pChanged != nullptr)
    *pChanged = changed;
}

// Main thread: takes the embedded textures once the library worker's thread has loaded them
void
SKIF_GamingCollection::AdoptEmbeddedTextures (void)
{
  if (m_embeddedState.load ( ) != Embedded_Loaded)
    return;

  std::scoped_lock embedded_lock (m_embeddedMutex);

  m_pPatTexSRV          = m_pPatTexSRV_loaded;
  m_pSKLogoTexSRV       = m_pSKLogoTexSRV_loaded;
  m_pSKLogoTexSRV_small = m_pSKLogoTexSRV_small_loaded;

  m_pPatTexSRV_loaded         .Release ( );
  m_pSKLogoTexSRV_loaded      .Release ( );
  m_pSKLogoTexSRV_small_loaded.Release ( );

  m_embeddedState.store (Embedded_Adopted);
}

void
SKIF_GamingCollection::ReleaseTextures (void)
{
  // Loaded again by the next library refresh; textures still being loaded (on the old device) are discarded
  {
    std::scoped_lock embedded_lock (m_embeddedMutex);

    m_embeddedGeneration++;

    m_pPatTexSRV_loaded         .Release ( );
    m_pSKLogoTexSRV_loaded      .Release ( );
    m_pSKLogoTexSRV_small_loaded.Release ( );

    m_embeddedState.store (Embedded_None);
  }

  if (m_pPatTexSRV.p != nullptr)
  {
    SKIF_ResourcesToFree.push(m_pPatTexSRV.p);
    m_pPatTexSRV.p = nullptr;
  }

  if (m_pSKLogoTexSRV.p != nullptr)
  {
    SKIF_ResourcesToFree.push(m_pSKLogoTexSRV.p);
    m_pSKLogoTexSRV.p = nullptr;
  }

  if (m_pSKLogoTexSRV_small.p != nullptr)
  {
    SKIF_ResourcesToFree.push(m_pSKLogoTexSRV_small.p);
    m_pSKLogoTexSRV_small.p = nullptr;
  }
}

// Main thread: loads the embedded textures again on a background thread (device reset, after ReleaseTextures)
void
SKIF_GamingCollection::ReloadTextures (void)
{
  int embeddedNone = Embedded_None;

  // Already being loaded (on the current device), or loaded
  if (! m_embeddedState.compare_exchange_strong (embeddedNone, Embedded_Loading))
    return;

  try {
    std::thread ([]
    {
      SKIF_Util_SetThreadDescription (GetCurrentThread (), L"SKIF_LibraryTextures");
      SetThreadPriority              (GetCurrentThread (), THREAD_PRIORITY_BELOW_NORMAL);

      CoInitializeEx (nullptr, 0x0);

      SKIF_GamingCollection::Get ( ).LoadEmbeddedTextures ( );

      CoUninitialize ( );
    }).detach ( );
  }
  catch (const std::system_error&)
  {
    // Not started: the next library refresh loads them
    m_embeddedState.store (Embedded_None);
  }
}

// Any thread: loads the embedded textures (Patreon, Special K logo) and hands them to the main thread (AdoptEmbeddedTextures)
//   The caller has set m_embeddedState to Embedded_Loading. A device reset meanwhile (ReleaseTextures) makes it discard them.
void
SKIF_GamingCollection::LoadEmbeddedTextures (void)
{
  const unsigned int generation = m_embeddedGeneration.load ( );

  PLOG_VERBOSE << "Loading the embedded Patreon texture...";

  ImVec2 dontCare;
  CComPtr <ID3D11ShaderResourceView> pPatreon, pLogo, pLogoSmall;

  LoadLibraryTexture (LibraryTexture::Patreon, SKIF_STEAM_APPID, pPatreon,   L"patreon.png",         dontCare);
  LoadLibraryTexture (LibraryTexture::Logo,    SKIF_STEAM_APPID, pLogo,      L"sk_boxart.png",       dontCare);
  LoadLibraryTexture (LibraryTexture::Logo,    SKIF_STEAM_APPID, pLogoSmall, L"sk_boxart_small.png", dontCare);

  {
    std::scoped_lock embedded_lock (m_embeddedMutex);

    int embeddedLoading = Embedded_Loading;

    // Textures loaded across a device reset were (or may have been) created on the old device
    if (generation == m_embeddedGeneration.load ( ) &&
        m_embeddedState.compare_exchange_strong (embeddedLoading, Embedded_Loaded))
    {
      m_pPatTexSRV_loaded          = pPatreon;
      m_pSKLogoTexSRV_loaded       = pLogo;
      m_pSKLogoTexSRV_small_loaded = pLogoSmall;
    }
  }

  // Redraw with them
  PostMessage (SKIF_Notify_hWnd, WM_SKIF_ICON, 0x0, 0x0);
}

#pragma region Store caches

bool
SKIF_Library_GetFileStamp (const std::wstring& path, uint64_t& write, uint64_t& size)
{
  WIN32_FILE_ATTRIBUTE_DATA fad = { };

  if (! GetFileAttributesExW (path.c_str ( ), GetFileExInfoStandard, &fad))
    return false;

  write = (static_cast <uint64_t> (fad.ftLastWriteTime.dwHighDateTime) << 32) | fad.ftLastWriteTime.dwLowDateTime;
  size  = (static_cast <uint64_t> (fad.nFileSizeHigh)                  << 32) | fad.nFileSizeLow;

  return true;
}

static std::wstring
SKIF_Library_GetCachePath (const wchar_t* name)
{
  static SKIF_CommonPathsCache& _path_cache = SKIF_CommonPathsCache::GetInstance ( );

  return SK_FormatStringW (LR"(%ws\Assets\Cache\%ws)", _path_cache.specialk_userdata, name);
}

nlohmann::json
SKIF_Library_ReadCache (const wchar_t* name)
{
  std::ifstream file (SKIF_Library_GetCachePath (name), std::ios::binary);

  if (! file.is_open ( ))
    return nullptr;

  std::string data ((std::istreambuf_iterator <char> (file)), std::istreambuf_iterator <char> ( ));

  nlohmann::json json = nlohmann::json::parse (data, nullptr, false);

  if (json.is_discarded ( ))
  {
    PLOG_WARNING << "Ignoring the invalid cache file " << name;
    return nullptr;
  }

  return json;
}

void
SKIF_Library_WriteCache (const wchar_t* name, const nlohmann::json& data)
{
  static SKIF_CommonPathsCache& _path_cache = SKIF_CommonPathsCache::GetInstance ( );

  CreateDirectoryW (SK_FormatStringW (LR"(%ws\Assets\Cache)", _path_cache.specialk_userdata).c_str ( ), nullptr);

  // Written to a temporary file first, so a cache file is never left half-written
  std::wstring path = SKIF_Library_GetCachePath (name),
               temp = path + L".tmp";

  {
    std::ofstream file (temp, std::ios::binary | std::ios::trunc);

    if (! file.is_open ( ))
    {
      PLOG_WARNING << "Could not write the cache file " << name;
      return;
    }

    // Invalid UTF-8 is replaced, as dump ( ) otherwise throws on it
    file << data.dump (-1, ' ', false, nlohmann::json::error_handler_t::replace);
  }

  if (! MoveFileExW (temp.c_str ( ), path.c_str ( ), MOVEFILE_REPLACE_EXISTING))
    PLOG_WARNING << "Could not replace the cache file " << name;
}

#pragma endregion

// The drive a path is on ("x:\" or "\\server\share\"), lower-case; empty if unknown.
//   The library worker processes the games of each drive on their own thread.
//   Read from the path itself: GetVolumePathNameW queries the file system for every folder in the path, which costs
//   more than the parallel processing saves. (A volume mounted into a folder counts as its host drive; that only
//   affects how the games are split across threads.)
static std::wstring
SKIF_GetVolumeKey (const std::wstring& path)
{
  std::wstring root = path;
  std::replace (root.begin ( ), root.end ( ), L'/', L'\\');

  if      (root.starts_with (LR"(\\?\UNC\)"))
    root = LR"(\\)" + root.substr (8);
  else if (root.starts_with (LR"(\\?\)"))
    root = root.substr (4);

  // Drive letter
  if (root.length ( ) >= 2 && root [1] == L':')
    return SKIF_Util_ToLowerW (root.substr (0, 2)) + L"\\";

  // Network share
  if (root.starts_with (LR"(\\)"))
  {
    size_t server = root.find (L'\\', 2);

    if (server != std::wstring::npos && server > 2)
      return SKIF_Util_ToLowerW (root.substr (0, root.find (L'\\', server + 1))) + L"\\";
  }

  return L"";
}

// Mirrors the profile names in HKCU\SOFTWARE\Kaldaien\Special K\Profiles (game path -> profile name) to
//   <Special K>\Profiles\AppCache\ProfileNames.json. Special K reads the file when the current Windows user has no
//   mapping in the registry, which happens for games that run as another user than the one using SKIF (e.g. the
//   itch.io app's sandbox runs games as an itch-player-* user). Only written when the contents changed.
//
//   { "version": 1, "profiles": { "<path>": "<profile name>", ... } }
static void
SKIF_Library_WriteSharedProfileNames (HKEY hProfilesKey)
{
  static SKIF_CommonPathsCache& _path_cache = SKIF_CommonPathsCache::GetInstance ( );

  DWORD dwValues = 0, dwMaxNameLen = 0, dwMaxDataLen = 0;

  if (RegQueryInfoKeyW (hProfilesKey, NULL, NULL, NULL, NULL, NULL, NULL, &dwValues, &dwMaxNameLen, &dwMaxDataLen, NULL, NULL) != ERROR_SUCCESS)
    return;

  nlohmann::json profiles = nlohmann::json::object ( );

  std::vector <wchar_t> name (static_cast <size_t> (dwMaxNameLen) + 1);
  std::vector <BYTE>    data (static_cast <size_t> (dwMaxDataLen) + sizeof (wchar_t));

  for (DWORD i = 0; i < dwValues; i++)
  {
    DWORD dwNameLen = static_cast <DWORD> (name.size ( ));
    DWORD dwDataLen = static_cast <DWORD> (data.size ( ) - sizeof (wchar_t));
    DWORD dwType    = 0;

    if (RegEnumValueW (hProfilesKey, i, name.data ( ), &dwNameLen, NULL, &dwType, data.data ( ), &dwDataLen) != ERROR_SUCCESS || dwType != REG_SZ || dwNameLen == 0)
      continue;

    std::wstring value (reinterpret_cast <const wchar_t*> (data.data ( )), dwDataLen / sizeof (wchar_t));
    value.erase (std::find (value.begin ( ), value.end ( ), L'\0'), value.end ( )); // Strip the null terminator(s)

    if (! value.empty ( ))
      profiles [SK_WideCharToUTF8 (std::wstring (name.data ( ), dwNameLen))] = SK_WideCharToUTF8 (value);
  }

  std::string contents =
    nlohmann::json { { "version", 1 }, { "profiles", profiles } }.dump (2, ' ', false, nlohmann::json::error_handler_t::replace);

  std::filesystem::path file =
    std::filesystem::path (_path_cache.specialk_userdata) / L"Profiles" / L"AppCache" / L"ProfileNames.json";

  // Unchanged: nothing to do
  {
    std::ifstream current (file, std::ios::binary);

    if (current.is_open ( ) && std::string (std::istreambuf_iterator <char> (current), { }) == contents)
      return;
  }

  std::error_code ec;
  std::filesystem::create_directories (file.parent_path ( ), ec);

  // Written to a temporary file first, so Special K never reads a partial file
  std::filesystem::path temp = file;
  temp += L".tmp";

  {
    std::ofstream out (temp, std::ios::binary | std::ios::trunc);

    if (! out.is_open ( ) || ! out.write (contents.data ( ), contents.size ( )))
    {
      PLOG_WARNING << "Could not write the shared profile names: " << temp.wstring ( );
      return;
    }
  }

  if (MoveFileExW (temp.c_str ( ), file.c_str ( ), MOVEFILE_REPLACE_EXISTING))
    PLOG_VERBOSE << "Wrote " << profiles.size ( ) << " shared profile names to " << file.wstring ( );
  else
  {
    PLOG_WARNING << "Could not replace the shared profile names: " << file.wstring ( );
    DeleteFileW (temp.c_str ( ));
  }
}

unsigned __stdcall
SKIF_GamingCollection::LibraryWorkerThread (void* var)
{
  static SKIF_CommonPathsCache& _path_cache = SKIF_CommonPathsCache::GetInstance ( );
  static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( );
  static SKIF_GamingCollection& self        = SKIF_GamingCollection::Get ( );

  SKIF_Util_SetThreadDescription (GetCurrentThread (), L"SKIF_LibraryWorker");

  // Is this combo really appropriate for this thread?
  //SKIF_Util_SetThreadPowerThrottling (GetCurrentThread (), 1); // Enable EcoQoS for this thread
  //SetThreadPriority (GetCurrentThread (), THREAD_MODE_BACKGROUND_BEGIN);

  PLOG_VERBOSE << "SKIF_LibraryWorker thread started!";

  // This thread and the ones it starts work on the worker's own app list (moved into the collection by
  //   SwapInPopulatedGames ( ) once this thread has ended), so they don't take the apps lock, and the main thread
  //   isn't held up by the library refresh
  tl_isLibraryWorker = true;

  worker_s* _worker = static_cast <worker_s*> (var);

  // First refresh of the session: this thread and the ones it starts run on the P-cores (see PopulateGames ( ))
  auto _PreferPCores = [pcores = _worker->pcores](void) -> bool
  {
    return (pcores && SKIF_Util_SetThreadPrefersPCores ( ));
  };

  // (Called outside the log macro: plog skips evaluating its condition when verbose logging is off)
  const bool onPCores = _PreferPCores ( ); // Only on hybrid CPUs

  PLOG_VERBOSE_IF (onPCores) << "This refresh runs on the P-cores (first refresh of the session).";

  // Work that runs on a thread of its own, unless this thread gets to it first. Starting a thread can take tens of ms at
  //   launch: a new thread has to wait for the Windows loader lock, which the main thread holds while it loads DLLs to
  //   create and show its window. With the caches the scans take a few ms, so once this thread is done with its own
  //   share it does any work whose thread hasn't started yet (_Steal), and a thread that starts after its work was
  //   taken just ends. The threads are detached so that a late one never holds this thread up: until it claims its
  //   work, it only touches its task (shared), and claimed work (which uses this function's locals) is always waited
  //   for (_Wait) before this function returns.
  struct worker_task_s {
    const wchar_t*              name    = L"";
    std::function <void (void)> work;
    std::atomic <bool>          claimed = false; // Taken by its thread or by this one
    std::atomic <bool>          done    = false;
  };

  using worker_task_t = std::shared_ptr <worker_task_s>;

  // Does the work, unless it was taken already; true if it did
  auto _Claim = [](worker_task_s& task) -> bool
  {
    if (task.claimed.exchange (true))
      return false;

    // Caught, as an exception would otherwise end SKIF (or, from _Steal ( ), the library worker without the task done):
    //   the library then lacks what the task would have added
    try {
      task.work ( );
    }

    catch (const std::exception& e)
    {
      PLOG_ERROR << "[Library Processing] " << task.name << " failed: " << e.what ( );
    }

    task.done.store      (true);
    task.done.notify_all ( );

    return true;
  };

  auto _Start = [&](const wchar_t* name, std::function <void (void)> work, bool background = false) -> worker_task_t
  {
    auto task  = std::make_shared <worker_task_s> ( );
    task->name = name;
    task->work = std::move (work);

    try {
      std::thread ([task, background, _Claim, _PreferPCores]
      {
        SKIF_Util_SetThreadDescription (GetCurrentThread (), task->name);
        tl_isLibraryWorker = true;
        _PreferPCores ( );

        if (background)
          SetThreadPriority (GetCurrentThread (), THREAD_PRIORITY_BELOW_NORMAL);

        _Claim (*task);
      }).detach ( );
    }
    catch (const std::system_error&) { } // Not started: _Steal ( ) does the work here

    return task;
  };

  auto _Steal = [&](const worker_task_t& task)
  {
    if (task && _Claim (*task))
      PLOG_VERBOSE << "[Library Processing] " << task->name << ": done by the library worker (its thread had not started yet).";
  };

  auto _Wait = [](const worker_task_t& task)
  {
    if (task)
      task->done.wait (false);
  };

  // The embedded textures (loaded once) don't depend on the library, so they load alongside it, below normal priority
  //   (they're only needed once the library shows, so the store scanning gets the CPU first). The library doesn't wait
  //   for them: they're created on the hardware device, which SKIF may still be waiting for (see SKIF_D3D11_GetDevice).
  //   So the work only uses its own locals and the collection (a static), and hands the textures to the main thread
  //   (AdoptEmbeddedTextures); a device reset meanwhile (ReleaseTextures) makes it discard them.
  int embeddedNone = Embedded_None;

  if (self.m_embeddedState.compare_exchange_strong (embeddedNone, Embedded_Loading))
  {
    _Start (L"SKIF_LibraryWorker_Textures", []
    {
      self.LoadEmbeddedTextures ( );
    }, true);
  }

  // Read Steam's app info (appinfo.vdf, or the appinfo\appinfo_XX.vdf files of the split format; all of it, several
  //   ms) alongside the library refresh. Only the main thread uses the reader, once SwapInPopulatedGames ( ) has handed
  //     it over, so the library doesn't need it.
  worker_task_t appinfoTask =
    _Start (L"SKIF_LibraryWorker_AppInfo", [_worker]
    {
      DWORD dwStart = SKIF_Util_timeGetTime1 ( );

      _worker->appinfo = std::make_unique <skValveDataFile> (std::wstring (_path_cache.steam_install) + LR"(\appcache)");

      PLOG_DEBUG << "[Library Processing] Read Steam's app info in " << (SKIF_Util_timeGetTime1 ( ) - dwStart) << " ms.";
    });

  DWORD pre   = 0,
        post  = 0,
        start = SKIF_Util_timeGetTime1 ( );

  worker_s* _data = static_cast<worker_s*>(var);

  size_t games = _data->apps.size();

  // Load the games of the enabled stores in parallel: each store reads its own sources (client files, registry,
  //   manifests) into its own list. The lists are merged in a fixed order afterwards: Steam, Special K, GOG, Epic, EA, itch, Ubisoft, Xbox, custom.
  enum { Scan_Steam, Scan_GOG, Scan_Epic, Scan_EA, Scan_itch, Scan_Ubisoft, Scan_Xbox, Scan_Custom, Scan_Count };

  app_list_t                scanned [Scan_Count];
  worker_task_t             scans   [Scan_Count]; // On threads of their own (see _Start)
  std::vector <std::function <void (void)>>
                            scans_here;           // Quick ones (~1 ms), done on this thread first

  auto _LogScan = [&](const char* what, size_t count, DWORD dwStart)
  {
    if (! _registry._LibraryHidden)
      PLOG_DEBUG << "[Library Processing] Processed " << count << " " << what << " in " << (SKIF_Util_timeGetTime1 ( ) - dwStart) << " ms.";
  };

  // Load Steam titles from disk
  if (_registry.bLibrarySteam || _registry._LibraryHidden)
  {
    scans [Scan_Steam] = _Start (L"SKIF_LibraryWorker_Steam", [&]
    {
      DWORD dwStart = SKIF_Util_timeGetTime1 ( );

      SKIF_Steam_GetInstalledAppIDs (&scanned [Scan_Steam]);

      _LogScan ("Steam games", scanned [Scan_Steam].size ( ), dwStart);
      dwStart = SKIF_Util_timeGetTime1 ( );

      // Preload user-specific stuff for all Steam games (custom launch options + DLC ownership)
      SKIF_Steam_PreloadUserConfig (_data->steam_user, &scanned [Scan_Steam], &_data->apptickets);

      if (! _registry._LibraryHidden)
        PLOG_DEBUG << "[Library Processing] Processed Steam user configs in " << (SKIF_Util_timeGetTime1 ( ) - dwStart) << " ms.";
    });
  }

  // Load GOG titles from registry
  if (_registry.bLibraryGOG || _registry._LibraryHidden)
  {
    scans_here.emplace_back ([&]
    {
      DWORD dwStart = SKIF_Util_timeGetTime1 ( );
      SKIF_GOG_GetInstalledAppIDs  (&scanned [Scan_GOG]);
      _LogScan ("GOG games", scanned [Scan_GOG].size ( ), dwStart);
    });
  }

  // Load Epic titles from disk
  if (_registry.bLibraryEpic || _registry._LibraryHidden)
  {
    scans [Scan_Epic] = _Start (L"SKIF_LibraryWorker_Epic", [&]
    {
      DWORD dwStart = SKIF_Util_timeGetTime1 ( );
      SKIF_EpicCollection::GetInstance ( ).GetInstalledAppIDs (&scanned [Scan_Epic]);
      _LogScan ("Epic games", scanned [Scan_Epic].size ( ), dwStart);
    });
  }

  // Load EA titles from the registry (uninstall entries) and their installerdata.xml manifests
  if (_registry.bLibraryEA || _registry._LibraryHidden)
  {
    scans [Scan_EA] = _Start (L"SKIF_LibraryWorker_EA", [&]
    {
      DWORD dwStart = SKIF_Util_timeGetTime1 ( );
      SKIF_EA_GetInstalledAppIDs (&scanned [Scan_EA]);
      _LogScan ("EA games", scanned [Scan_EA].size ( ), dwStart);
    });
  }

  // Load itch.io titles from the itch app's database (butler.db)
  if (_registry.bLibraryitch || _registry._LibraryHidden)
  {
    scans [Scan_itch] = _Start (L"SKIF_LibraryWorker_itch", [&]
    {
      DWORD dwStart = SKIF_Util_timeGetTime1 ( );
      SKIF_itch_GetInstalledAppIDs (&scanned [Scan_itch]);
      _LogScan ("itch.io games", scanned [Scan_itch].size ( ), dwStart);
    });
  }

  // Load Ubisoft Connect titles from the registry (Launcher\Installs) and the client's configurations cache
  if (_registry.bLibraryUbisoft || _registry._LibraryHidden)
  {
    scans [Scan_Ubisoft] = _Start (L"SKIF_LibraryWorker_Ubisoft", [&]
    {
      DWORD dwStart = SKIF_Util_timeGetTime1 ( );
      SKIF_Ubisoft_GetInstalledAppIDs (&scanned [Scan_Ubisoft]);
      _LogScan ("Ubisoft Connect games", scanned [Scan_Ubisoft].size ( ), dwStart);
    });
  }

  if (_registry.bLibraryXbox || _registry._LibraryHidden)
  {
    scans [Scan_Xbox] = _Start (L"SKIF_LibraryWorker_Xbox", [&]
    {
      DWORD dwStart = SKIF_Util_timeGetTime1 ( );
      SKIF_Xbox_GetInstalledAppIDs (&scanned [Scan_Xbox]);
      _LogScan ("Xbox games", scanned [Scan_Xbox].size ( ), dwStart);
    });
  }

  // Load custom SKIF titles from registry
  if (_registry.bLibraryCustom || _registry._LibraryHidden)
  {
    scans_here.emplace_back ([&]
    {
      DWORD dwStart = SKIF_Util_timeGetTime1 ( );
      SKIF_GetCustomAppIDs (&scanned [Scan_Custom]);
      _LogScan ("custom SKIF titles", scanned [Scan_Custom].size ( ), dwStart);
    });
  }

  for (auto& scan : scans_here)
    scan ( );

  // Any scan whose thread hasn't started yet is done here
  for (auto& scan : scans)
    _Steal (scan);

  // The first library of the session (while "Loading games..." shows): if a store is still being scanned
  //   EARLY_LIBRARY_AFTER ms after the refresh started (e.g. a Steam library on a network drive that is slow to answer),
  //     the games of the stores that are done are processed and swapped in first, as an early library (copies of their
  //       records, see SwapInEarlyGames), and the full library replaces it once the rest is done (SwapInPopulatedGames,
  //         which keeps the records that are unchanged, along with what was loaded into them meanwhile). Not on later
  //           refreshes: the games of the slower stores would disappear from the list shown until the full library is in.
  constexpr DWORD EARLY_LIBRARY_AFTER = 150;

  auto _ScansDone = [&](void) -> bool
  {
    for (auto& scan : scans)
      if (scan && ! scan->done.load ( ))
        return false;

    return true;
  };

  bool early = false;

  if (! self.HasPopulatedOnce ( ) && ! _registry._LibraryHidden)
  {
    while (! _ScansDone ( ) && SKIF_Util_timeGetTime1 ( ) - start < EARLY_LIBRARY_AFTER)
      Sleep (2);

    early = ! _ScansDone ( );
  }

  // The scans that are part of the early library: those done by now (the quick ones on this thread are)
  bool inEarly [Scan_Count] = { };

  for (int i = 0; i < Scan_Count; i++)
    inEarly [i] = (early && (! scans [i] || scans [i]->done.load ( )));

  // The Special K entry
  auto _AddSpecialK = [&](AppList& to)
  {
  if ( ! SKIF_STEAM_OWNER )
  {
    app_record_steam_s SKIF_record (SKIF_STEAM_APPID);

    SKIF_record.id                = SKIF_STEAM_APPID;
    SKIF_record.names.normal      = "Special K";
    SKIF_record.names.all_upper   = "SPECIAL K";
    SKIF_record._status.installed = true;
    SKIF_record.install_dir       = _path_cache.specialk_install;
    SKIF_record.store             = app_record_s::Store::Steam;
    SKIF_record.store_utf8        = "Steam";
    SKIF_record.ImGuiLabelID      = SKIF_Util_FormatStringRaw ("##%i-%i-selectable", (int)SKIF_record.store, SKIF_record.id);
    SKIF_record.ImGuiPushID       = SKIF_Util_FormatStringRaw ("##%i-%i",            (int)SKIF_record.store, SKIF_record.id);

    SKIF_record.specialk.profile_dir      = SK_FormatStringW(LR"(%ws\Profiles)", _path_cache.specialk_userdata);
    SKIF_record.specialk.profile_dir_utf8 = SK_WideCharToUTF8 (SKIF_record.specialk.profile_dir);

    app_entry_t
      SKIF ( "Special K", std::make_unique <app_record_steam_s> (std::move (SKIF_record)) );

    to.emplace_back (std::move (SKIF));
  }
  };

  // Merges the scans' lists in a fixed order: Steam, Special K (and its image viewer), GOG, Epic, EA, itch, Ubisoft, Xbox, custom. earlyPart:
  //   the scans of the early library (with the Special K entry), or the others; without an early library, all of them.
  auto _MergeScans = [&](AppList& to, bool earlyPart)
  {
    // Reserve for every store's results (+2 for the Special K and Special K Image Viewer entries) so the merge does not reallocate
    size_t total_apps = to.size ( ) + 2;
    for (int i = 0; i < Scan_Count; i++)
      if (! early || inEarly [i] == earlyPart)
        total_apps += scanned [i].size ( );
    to.reserve (total_apps);

    for (int i = 0; i < Scan_Count; i++)
    {
      if (! early || inEarly [i] == earlyPart)
      {
        for (auto& entry : scanned [i])
          to.emplace_back (std::move (entry));

        scanned [i].clear ( );
      }

      if (i == Scan_Steam && (! early || earlyPart))
      {
        _AddSpecialK    (to);
        SKIF_SKIV_AddTo (to);
      }
    }
  };

  // The keyboard hint / search labels of a list (as the processing below makes them)
  auto _MakeLabels = [](AppList& list, Trie& labels)
  {
    for (auto& app : list)
      if (app.second->id != 0 && app.second->_status.installed && ! app.second->IsSpecialK ( ))
        InsertTrieKey (&app, &labels);
  };

  // The persistent metadata is used by the processing of every list

  PLOG_INFO << "Loading persistent metadata...";

  std::ifstream file(self.m_metadataPath);
  if (file.is_open())
  {
    std::scoped_lock jsonLock (self.m_jsonMetaDB_mutex);

    self.m_jsonMetaDB = nlohmann::json::parse(file, nullptr, false);
    file.close();

    if (self.m_jsonMetaDB.is_discarded ( ))
    {
      PLOG_ERROR << "Error occurred while trying to parse " << self.m_metadataPath;
      MoveFileEx (self.m_metadataPath.c_str(), (self.m_metadataPath + L".bak").c_str(), MOVEFILE_REPLACE_EXISTING);
      self.m_jsonMetaDB = nlohmann::json();
    }
    else {
      PLOG_INFO << "Successfully read persistent metadata (" << self.MetaDB_CountElements ( ) << " items) from JSON file.";
    }
  }
  else {
    PLOG_ERROR << "Could not open JSON file for reading: " << self.m_metadataPath;
  }

  // Processes a list of games -- launch configs, names, install folders, metadata, shared state -- as one library
  //   refresh did before there were early libraries (the code below keeps its indentation, for its history). steamDone:
  //     the Steam scan is done (the list may lack it: an early library).
  auto _ProcessList = [&](AppList& list, Trie& labels, bool steamDone) -> void
  {

  PLOG_INFO << "Loading custom launch configs synchronously...";

  static const std::pair <bool, std::wstring> lc_files[] = {
    { false, SK_FormatStringW (LR"(%ws\Assets\lc_user.json)", _path_cache.specialk_userdata) }, // We load user-specified first
    {  true, SK_FormatStringW (LR"(%ws\Assets\lc.json)",      _path_cache.specialk_userdata) }
  };

  for (auto& lc_file : lc_files)
  {
    // Both are optional: lc_user.json is only there if the user made one, and lc.json until it has been downloaded
    if (! PathFileExistsW (lc_file.second.c_str ( )))
    {
      PLOG_VERBOSE << "No custom launch configs at " << lc_file.second;
      continue;
    }

    std::ifstream file(lc_file.second);
    nlohmann::json jf = nlohmann::json::parse(file, nullptr, false);
    file.close();

    if (jf.is_discarded ( ))
    {
      PLOG_ERROR << "Error occurred while trying to parse " << lc_file.second;

      // We are dealing with lc.json and something went wrong
      //   delete the file so a new attempt is performed later
      if (lc_file.first)
        PLOG_INFO_IF(DeleteFile (lc_file.second.c_str())) << "Deleting file so a retry occurs the next time an online check is performed...";

      continue;
    }

    if (! jf.is_object ( ))
    {
      PLOG_ERROR << "Error occurred while trying to parse " << lc_file.second << ": not a JSON object";
      continue;
    }

    for (auto& app : list)
    {
      auto& record     = *app.second;

      // { "<store>": { "<key>": [ <launch config>, ... ] } }
      auto store       = jf.find (record.store_utf8);

      if (store == jf.end ( ) || ! store->is_object ( ))
        continue;

      std::string key  = record.GetPersistentKey ( );
      auto game        = store->find (key);

      if (game == store->end ( ) || ! game->is_array ( ))
        continue;

      auto& append_cfg = record.GetOnlineLaunchConfigs ( );

      // Each entry on its own, so a malformed one (at ( ) throws if a key is missing or not a string) skips only itself
      for (auto& launch_config : *game)
      {
        try {
          app_record_s::launch_config_s lc;
          lc.id                       = static_cast<int> (append_cfg.size());
          lc.valid                    = 1;
          lc.description              = SK_UTF8ToWideChar(launch_config.at("Desc"));
          lc.executable               = SK_UTF8ToWideChar(launch_config.at("Exe"));
          std::replace(lc.executable.begin(), lc.executable.end(), '/', '\\'); // Replaces all forward slashes with backslashes
          lc.working_dir              = SK_UTF8ToWideChar(launch_config.at("Dir"));
          std::replace(lc.working_dir.begin(), lc.working_dir.end(), '/', '\\'); // Replaces all forward slashes with backslashes
          lc.launch_options           = SK_UTF8ToWideChar(launch_config.at("Args"));

          // Optional: the environment variables of the launch (utility/env_vars.h)
          if (auto env = launch_config.find ("Env"); env != launch_config.end ( ))
            SKIF_EnvVars::FromJson (*env, lc.env);

          lc.executable_path          = record.install_dir + LR"(\)" + lc.executable;
          lc.install_dir              = record.install_dir;
          lc.custom_skif              =   lc_file.first;
          lc.custom_user              = ! lc.custom_skif;

          // Dir is relative to the install folder of the game, same as Exe (absolute paths are kept as they are)
          if (! lc.working_dir.empty ( ) && PathIsRelativeW (lc.working_dir.c_str ( )))
            lc.working_dir            = record.install_dir + LR"(\)" + lc.working_dir;

          append_cfg.emplace (lc.id, lc);
        }

        catch (const std::exception& e)
        {
          PLOG_ERROR << "Error occurred when trying to parse " << ((lc_file.first) ? "online-based" : "user-specified") << " launch config of " << record.store_utf8 << " " << key << ": " << e.what ();
        }
      }
    }
  }

  PLOG_INFO << "Processing detected games...";
  pre = SKIF_Util_timeGetTime1 ( );

  bool     newCategories = true;
  HKEY     hProfilesKey  = 0;
  HKEY     hAppIdsKey    = 0;
  LSTATUS lsKey = RegCreateKeyW (HKEY_CURRENT_USER, LR"(SOFTWARE\Kaldaien\Special K\Profiles)", &hProfilesKey);

  if (lsKey == ERROR_SUCCESS)
      lsKey  = RegCreateKeyW (HKEY_CURRENT_USER, LR"(SOFTWARE\Kaldaien\Special K\AppIds)", &hAppIdsKey);
  else if (      hProfilesKey != 0)
    RegCloseKey (hProfilesKey);

  // UNIX timestamp for new arrivals
  time_t ltime;
  time (&ltime);
  std::string szTime = std::to_string (ltime);

  // Process the list of apps -- prepare their names, check their install folders, load their metadata, and remove
  //   any uninstalled entries. This touches each game's files, so the games are grouped by the volume their files are on
  //   and each volume is processed on its own thread: several drives are read at once, but each drive by one thread.
  //   Shared state (vecCategories, the label trie, the Profiles / AppIds registry values) is updated afterwards.
  //   The game threads don't touch the shared metadata (db.json): each game's entry is copied in before and written
  //   back after the parallel part, by this thread.
  struct game_job_s {
    app_entry_t*   app   = nullptr;
    std::string    key;           // GetPersistentKey ( ), taken before the processing (it may set a Steam game's ID to 0)
    nlohmann::json meta;          // The game's db.json entry (null if it has none); updated by the processing
    bool           write = false; // Write meta back to db.json
    bool           missingFolder = false; // Skipped as its install folder is missing (summarized per drive, not logged per game)
  };

  DWORD dwPhase = SKIF_Util_timeGetTime1 ( );

  // The asset folders of every game the stores reported, taken before the processing below skips any (hidden games,
  //   and in the hidden games view the others; games without a name; games whose install folder is missing, e.g. on a
  //     drive that is not connected): none of those are gone, so their cover caches stay (CleanUpOrphanedCoverCaches)
  _data->assetDirs.reserve (list.size ( ));

  for (auto& app : list)
    if (app.second != nullptr && app.second->id != 0 && ! app.second->IsSpecialK ( ))
      _data->assetDirs.push_back (app.second->GetAssetDirectory ( ));

  std::vector <game_job_s> jobs (list.size ( ));
  bool                     metaAvailable = false;

  {
    std::scoped_lock jsonLock (self.m_jsonMetaDB_mutex);

    const nlohmann::json& db = self.m_jsonMetaDB;
    metaAvailable            = ! db.is_discarded ( );

    for (size_t i = 0; i < jobs.size ( ); i++)
    {
      auto& job = jobs [i];
      job.app   = &list [i];

      if (! metaAvailable)
        continue;

      job.key   = job.app->second->GetPersistentKey ( );

      if (db.is_object ( ))
      {
        auto store = db.find (job.app->second->store_utf8);

        if (store != db.end ( ) && store->is_object ( ))
        {
          auto entry = store->find (job.key);

          if (entry != store->end ( ))
            job.meta = *entry;
        }
      }
    }
  }

  // The install folders are checked against a listing of their parent folder (e.g. a Steam library's steamapps\common),
  //   read once per parent folder and refresh, instead of a lookup per game: on a network drive each lookup is a round
  //     trip (e.g. a Steam library on a NAS with hundreds of downloads queued: their manifests exist, their folders not
  //       yet). The games of a volume are checked by several threads at once, so the first to need a listing reads it
  //         and the others wait for it (std::call_once).
  struct folder_listing_s {
    std::once_flag                           once;
    bool                                     ok = false; // Listed (an empty listing if the parent folder does not exist)
    std::unordered_map <std::wstring, bool>  entries;    // Lowercase names; true for a reparse point (junction, symbolic link)
  };

  std::mutex                                                           listingsMutex;
  std::unordered_map <std::wstring, std::unique_ptr <folder_listing_s>> listings;

  // As PathFileExists ( ) on the install folder (also true for a file of that name), from the listing of its parent.
  //   Falls back to PathFileExists ( ) if the parent can't be listed (e.g. access denied), and for reparse points (a
  //     junction whose target is gone is listed, but does not exist).
  auto _InstallFolderExists = [&](const std::wstring& path) -> bool
  {
    std::wstring folder = path;
    std::replace (folder.begin ( ), folder.end ( ), L'/', L'\\');

    while (folder.length ( ) > 3 && folder.back ( ) == L'\\')
      folder.pop_back ( );

    const size_t slash = folder.rfind (L'\\');

    // A drive root, a relative path, or nothing at all: as before
    if (slash == std::wstring::npos || slash < 2 || slash + 1 >= folder.length ( ))
      return (PathFileExistsW (path.c_str ( )) != FALSE);

    const std::wstring parent = folder.substr (0, slash);
    const std::wstring name   = SKIF_Util_ToLowerW (std::wstring_view (folder).substr (slash + 1));

    folder_listing_s* listing = nullptr;

    {
      std::scoped_lock lock (listingsMutex);

      auto& entry = listings [SKIF_Util_ToLowerW (parent)];

      if (entry == nullptr)
        entry = std::make_unique <folder_listing_s> ( );

      listing = entry.get ( );
    }

    std::call_once (listing->once, [&]
    {
      const DWORD dwStart = SKIF_Util_timeGetTime1 ( );

      WIN32_FIND_DATAW ffd   = { };
      HANDLE           hFind = FindFirstFileExW ((parent + L"\\*").c_str ( ), FindExInfoBasic, &ffd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);

      if (hFind == INVALID_HANDLE_VALUE)
      {
        const DWORD dwError = GetLastError ( );

        // The parent folder does not exist: neither does the install folder
        listing->ok = (dwError == ERROR_FILE_NOT_FOUND || dwError == ERROR_PATH_NOT_FOUND);

        PLOG_VERBOSE_IF (! listing->ok) << "[Library Processing] Could not list " << parent << " (" << SKIF_Util_GetErrorAsWStr (dwError) << "); checking its install folders one by one.";
        return;
      }

      do
      {
        if (wcscmp (ffd.cFileName, L".") == 0 || wcscmp (ffd.cFileName, L"..") == 0)
          continue;

        listing->entries [SKIF_Util_ToLowerW (ffd.cFileName)] = ((ffd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0);
      } while (FindNextFileW (hFind, &ffd));

      FindClose (hFind);

      listing->ok = true;

      PLOG_VERBOSE << "[Library Processing] Listed " << parent << ": " << listing->entries.size ( ) << " entries in " << (SKIF_Util_timeGetTime1 ( ) - dwStart) << " ms.";
    });

    if (! listing->ok)
      return (PathFileExistsW (path.c_str ( )) != FALSE);

    auto it = listing->entries.find (name);

    if (it == listing->entries.end ( ))
      return false;

    // A junction or symbolic link: whether its target exists
    if (it->second)
      return (PathFileExistsW (path.c_str ( )) != FALSE);

    return true;
  };

  auto _ProcessGame = [&](game_job_s& job) -> void
  {
    app_entry_t& app = *job.app;

#ifdef _DEBUG
    // Per game in debug builds only: one line for each game the stores report (hundreds); the drives are summarized below
    PLOG_VERBOSE << "Working on " << app.second->id << " (" << app.second->store_utf8 << ")";
#endif

    bool isSpecialK = app.second->IsSpecialK ( );

    // Steam handling...
    // Special handling for non-Steam owners of Special K / SKIF
    if (isSpecialK)
    {
      app.first               = "Special K";

      // Default values that needs to be set
      app.second->skif.pinned  = 99; // Default to pinned
      app.second->ui.pcgw      = app.second->GetPCGamingWikiURL ( );
      app.second->ui.sgdbGrids = app.second->GetSteamGridDBURL  (false);
      app.second->ui.sgdbIcons = app.second->GetSteamGridDBURL  (true);
    }

    else if (app.second->IsSKIV ( ))
      app.second->skif.pinned  = SKIF_SKIV_PINNED; // Default to pinned

    // Regular handling for the remaining games (Steam: queries the client; uninstalled games get id 0)
    else
      app.second->RefreshInstallState ( );

    // Only bother opening the application manifest
    //   and looking for a name if the client claims
    //     the app is installed.
    if (app.second->_status.installed)
    {
      // Load any custom data (the game's own copy of its db.json entry: see game_job_s)
      if (metaAvailable)
      {
        const std::string& item = job.key;

        try {
          auto& key = job.meta;

          std::string keyName         = "";
          int         keyCPU          =  0;
          long long   keyCPUCached    =  0;   // Missing in older db.json files: the executable is checked again
          int         keyAutoStop     =  0;   // Only read to migrate it to the registry
          app_record_s::launch_ref_s
                      keyDefaultLaunch;
          int         keyHidden       = -1;   // will be 1 for hidden Steam games; 0 for the rest
          int         keyUses         =  0;
          std::string keyUsed         = "";
          std::string keyGroup        = "";
          int         keyPinned       = -1; // will be 1 for favorited Steam games; 0 for the rest

          // Special K defaults to pinned
          if (isSpecialK)
            keyPinned        = 99; // Needed as otherwise we'd overwrite it below

          // ... and so does Special K Image Viewer
          else if (app.second->IsSKIV ( ))
            keyPinned        = SKIF_SKIV_PINNED;

          if (key != nullptr && ! key.empty())
          {
            if (key.contains("Name"))
              keyName        = key.at("Name");

            if (key.contains("CPU"))
              keyCPU         = key.at("CPU");

            if (key.contains("CPUCached") && key.at("CPUCached").is_number_integer ( ))
              keyCPUCached   = key.at("CPUCached").get <long long> ( );

            if (key.contains("AutoStop"))
              keyAutoStop    = key.at("AutoStop");

            if (key.contains("Hidden"))
              keyHidden      = key.at("Hidden");

            if (key.contains("Uses"))
              keyUses        = key.at("Uses");

            if (key.contains("Used"))
              keyUsed        = key.at("Used");

            if (key.contains("Pin"))
              keyPinned      = key.at("Pin");

            if (key.contains("Category"))
              keyGroup      = key.at("Category");

            if (key.contains("DefaultLaunch"))
              keyDefaultLaunch = SKIF_Library_LaunchRefFromJson (key.at("DefaultLaunch"));
          }

          // Populate SKIF's custom variables with the values as well
          app.second->skif.name           = keyName;
          app.second->skif.cpu_type       = keyCPU;
          app.second->skif.cpu_cached     = keyCPUCached;
          app.second->skif.hidden         = keyHidden;
          app.second->skif.default_launch = keyDefaultLaunch;

          // The auto-stop behavior is stored per install folder in the registry (SKIF_LaunchBehaviors), which is also what
          //   the launcher mode uses (SKIF %COMMAND%). An old db.json value is migrated once, unless the folder already has
          //   its own; db.json no longer stores it, so the key is gone after the write below.
          if (! app.second->install_dir.empty ( ) && keyAutoStop >= 1 && keyAutoStop <= 3)
          {
            SKIF_LaunchBehaviors::Resolved existing;

            if (! SKIF_LaunchBehaviors::ReadExact (app.second->install_dir, existing) ||
                existing.autoStop == SKIF_LaunchBehaviors::AutoStop::Inherit)
              SKIF_LaunchBehaviors::SetAutoStop (app.second->install_dir, static_cast <SKIF_LaunchBehaviors::AutoStop> (keyAutoStop));
          }
          app.second->skif.uses           = keyUses;
          app.second->skif.used           = keyUsed;
          app.second->skif.category       = keyGroup;
          app.second->skif.pinned         = keyPinned;

          // Unrecognized categories are added to SKIF's internal database after the parallel part (vecCategories is shared)

          // For newly arrived games, we populate the used parameter with the current time
          //   so they appear on top when sorting by Last Played, mirroring Steam a bit...
          if (app.second->skif.used.empty())
            app.second->skif.used         = szTime;

          // Human-readable time format (local time)
          time_t          last_played    = (time_t)strtol(app.second->skif.used.c_str(), NULL, 10);
          app.second->skif.used_formatted = SK_WideCharToUTF8 (SKIF_Util_timeGetTimeAsWStr (last_played));

          if (app.second->isInstantPlayCompatible () && key.contains ("InstantPlay"))
          {
            app.second->skif.instant_play = key.at ("InstantPlay");
          }

          // This also populates the JSON object with empty entries for new games
          key = {
            { "Name",     app.second->skif.name      },
            { "CPU",      app.second->skif.cpu_type  },
            { "CPUCached",app.second->skif.cpu_cached},
            { "Hidden",   app.second->skif.hidden    },
            { "Uses",     app.second->skif.uses      },
            { "Used",     app.second->skif.used      },
            { "Category", app.second->skif.category  },
            { "Pin",      app.second->skif.pinned    }
          };

          if (app.second->isInstantPlayCompatible ())
            key += { "InstantPlay", app.second->skif.instant_play };

          if (! app.second->skif.default_launch.empty ( ))
            key ["DefaultLaunch"] = SKIF_Library_LaunchRefToJson (app.second->skif.default_launch);

          job.write = true;
        }
        catch (const std::exception& e)
        {
          PLOG_ERROR << "Error occurred when trying to parse " << item << " (" << (int)app.second->store << ") from " << self.m_metadataPath << ": " << e.what ();
        }
      }

      if (! app.second->names.normal.empty ())
        app.first = app.second->names.normal;

      // Some games have an install state but no name,
      //   for those we have to consult the store's own data (Steam: the app manifest)
      else if (! isSpecialK)
      {
        std::string fallbackName = app.second->GetFallbackName ( );

        if (! fallbackName.empty ( ))
          app.first = fallbackName;
      }

      // Corrupted app manifest / not known to Steam client; SKIP!
      if (app.first.empty ())
      {
        PLOG_DEBUG << "App ID " << app.second->id << " (" << app.second->store_utf8 << ") has no name; ignoring!";

        app.second->id = 0;
        return;
      }

      // Hide any... uhm... hidden... games...
      if (! _registry._LibraryHidden && app.second->IsHidden ( ))
      {
        PLOG_DEBUG << "App ID " << app.second->id << " (" << app.second->store_utf8 << ") has been hidden; ignoring!";

        app.second->id = 0;
        return;
      }

      // Hide all non-hidden games if we are in "hidden mode", lol?
      // Except for Special K, obviously
      else if (_registry._LibraryHidden && ! isSpecialK && (app.second->skif.hidden == 0 || (app.second->skif.hidden == -1 && app.second->GetClientHidden ( ) == 0)))
      {
        app.second->id = 0;
        return;
      }

      // Strip any remaining null terminators
      app.first.erase(std::find(app.first.begin(), app.first.end(), '\0'), app.first.end());

      app.second->names.original = app.first;

      // Some games use weird Unicode character combos that ImGui can't handle,
      //  so let's replace those with the normal ones.

      // Replace RIGHT SINGLE QUOTATION MARK (Code: 2019 | UTF-8: E2 80 99)
      //  with a APOSTROPHE (Code: 0027 | UTF-8: 27)
      SKIF_Util_ReplaceAll (app.first, "\xE2\x80\x99", "\x27");

      // Replace LATIN SMALL LETTER O (Code: 006F | UTF-8: 6F) and COMBINING DIAERESIS (Code: 0308 | UTF-8: CC 88)
      //  with a LATIN SMALL LETTER O WITH DIAERESIS (Code: 00F6 | UTF-8: C3 B6)
      SKIF_Util_ReplaceAll (app.first, "\x6F\xCC\x88", "\xC3\xB6");

      // Remove COPYRIGHT SIGN (Code: 00A9 | UTF-8: C2 A9)
      SKIF_Util_ReplaceAll (app.first, "\xC2\xA9", "");

      // Remove REGISTERED SIGN (Code: 00AE | UTF-8: C2 AE)
      SKIF_Util_ReplaceAll (app.first, "\xC2\xAE", "");

      // Remove TRADE MARK SIGN (Code: 2122 | UTF-8: E2 84 A2)
      SKIF_Util_ReplaceAll (app.first, "\xE2\x84\xA2", "");

      // Output the name change (use widechar to have them appear correct in the logs)
      if (app.second->names.original != app.first)
        PLOG_DEBUG << R"(Game title was changed: ")" << SK_UTF8ToWideChar(app.second->names.original.c_str()) << R"(" --> ")" << SK_UTF8ToWideChar(app.first.c_str()) << R"(")";

      SKIF_Util_TrimSpaces (app.first);

      // Strip any remaining null terminators
      //app.first.erase(std::find(app.first.begin(), app.first.end(), '\0'), app.first.end());

      // Store the cleaned copy of the original
      app.second->names.clean = app.first;

      // Apply any custom name
      if (! app.second->skif.name.empty())
      {
        app.second->names.normal  = app.second->skif.name;
        app.first                = app.second->names.normal;
      }

      // Update ImGuiLabelID and ImGuiPushID
      app.second->ImGuiLabelID    = SKIF_Util_FormatStringRaw ("###%i-%i-selectable", (int)app.second->store, app.second->id); // ("%s###%i-%i", app.first.c_str(), (int)app.second.store, app.second.id)
      app.second->ImGuiPushID     = SKIF_Util_FormatStringRaw ("###%i-%i",            (int)app.second->store, app.second->id);

#if 0
      PLOG_DEBUG << "\nGame Titles: (" << app.second->id << ")"
                 << "\nOriginal   : " << SK_UTF8ToWideChar(app.second->names.original)
                 << "\nCleaned    : " << SK_UTF8ToWideChar(app.second->names.clean)
                 << "\nNormal     : " << SK_UTF8ToWideChar(app.second->names.normal)
                 << "\nImGuiLID   : " << SK_UTF8ToWideChar(app.second->ImGuiLabelID)
                 << "\nInstallDir : " << app.second->install_dir;
#endif
    }

    // Check if install folder exists (but not for Xbox games or Special K)
    if (app.second->ValidatesInstallDirectory ( ) && ! isSpecialK)
    {
      // This populates install_dir for Steam games
      app.second->ResolveInstallDirectory ( );

      // Not logged per game: e.g. hundreds of Steam downloads that are queued have their manifests, but no folders yet
      //   (see the summary per drive below)
      if (! _InstallFolderExists (app.second->install_dir))
      {
        job.missingFolder = true;

        app.second->id = 0;
        return;
      }

      // Preload store-specific details (Steam: active branch)
      app.second->ResolveStoreDetails ( );
    }
  };

  std::map <std::wstring, std::vector <game_job_s*>> volumes;

  for (auto& job : jobs)
    volumes [SKIF_GetVolumeKey (job.app->second->GetStorageLocation ( ))].push_back (&job);

  // A network drive (a mapped drive letter or a share): the time goes to waiting on the network, as each manifest read
  //   and folder check is a round trip (tens of ms each), so several threads check its games at once. E.g. a Steam
  //     library on a NAS with hundreds of downloads queued: their manifests exist, their folders not yet.
  auto _IsNetworkVolume = [](const std::wstring& key) -> bool
  {
    if (key.starts_with (LR"(\\)"))
      return true;

    return (key.length ( ) >= 3 && key [1] == L':' && GetDriveTypeW (key.c_str ( )) == DRIVE_REMOTE);
  };

  // The games of one or more volumes, taken one at a time by its threads
  struct workload_s {
    std::vector <game_job_s*> jobs;
    std::atomic <size_t>      next    = 0;
    size_t                    threads = 1;
  };

  const size_t cpuThreads     = std::max <size_t> (1, std::thread::hardware_concurrency ( ));
  const size_t networkThreads = std::clamp <size_t> (cpuThreads, 2, 16);

  std::vector <std::pair <std::wstring, std::vector <game_job_s*>*>> bySize;
  for (auto& volume : volumes)
    bySize.push_back ({ volume.first, &volume.second });

  std::stable_sort (bySize.begin ( ), bySize.end ( ), [](const auto& a, const auto& b) { return a.second->size ( ) > b.second->size ( ); });

  // Each network volume gets a workload of its own (with several threads); the local ones one per volume, at most one
  //   per CPU thread; with more local volumes than that, each goes to the local workload with the fewest games
  std::vector <std::unique_ptr <workload_s>> workloads;
  std::vector <workload_s*>                  local;

  size_t localVolumes = 0;

  for (auto& volume : bySize)
    if (! _IsNetworkVolume (volume.first))
      localVolumes++;

  for (size_t i = 0; i < std::min (localVolumes, cpuThreads); i++)
  {
    workloads.push_back (std::make_unique <workload_s> ( ));
    local.push_back     (workloads.back ( ).get ( ));
  }

  for (auto& volume : bySize)
  {
    const bool network = _IsNetworkVolume (volume.first);

    workload_s* workload = nullptr;

    if (network)
    {
      workloads.push_back (std::make_unique <workload_s> ( ));
      workload          = workloads.back ( ).get ( );
      workload->threads = std::min (networkThreads, volume.second->size ( ));
    }

    else
      workload =
        *std::min_element (local.begin ( ), local.end ( ), [](const workload_s* a, const workload_s* b) { return a->jobs.size ( ) < b->jobs.size ( ); });

    workload->jobs.insert (workload->jobs.end ( ), volume.second->begin ( ), volume.second->end ( ));

    PLOG_VERBOSE << "[Library Processing] Volume " << (volume.first.empty ( ) ? L"(unknown)" : volume.first) << ": " << volume.second->size ( ) << " games"
                 << ((network) ? SK_FormatStringW (L" (network drive: %zu threads)", workload->threads) : L"");
  }

  // The largest first: this thread works on it
  std::stable_sort (workloads.begin ( ), workloads.end ( ), [](const auto& a, const auto& b) { return a->jobs.size ( ) > b->jobs.size ( ); });

  PLOG_DEBUG << "[Library Processing] Prepared the games (metadata, drives) in " << (SKIF_Util_timeGetTime1 ( ) - dwPhase) << " ms.";
  dwPhase = SKIF_Util_timeGetTime1 ( );

  auto _RunWorkload = [&](workload_s& workload)
  {
    for (size_t i = workload.next.fetch_add (1); i < workload.jobs.size ( ); i = workload.next.fetch_add (1))
      _ProcessGame (*workload.jobs [i]);
  };

  // Each workload has its threads (one, or several for a network drive); this thread is one of the first (largest)
  //   workload's, so one local drive means no extra threads at all. As with the store scans, this thread does any
  //     whose thread hasn't started yet (see _Start): a workload's threads share its games, so that is always safe.
  std::vector <worker_task_t> drives;
  size_t                      threadsUsed = (workloads.empty ( )) ? 0 : 1;

  for (size_t i = 0; i < workloads.size ( ); i++)
  {
    workload_s* workload = workloads [i].get ( );

    for (size_t t = (i == 0) ? 1 : 0; t < workload->threads; t++)
    {
      drives.push_back (_Start (L"SKIF_LibraryWorker_Games", [&, workload]
      {
        _RunWorkload (*workload);
      }));

      threadsUsed++;
    }
  }

  if (! workloads.empty ( ))
    _RunWorkload (*workloads [0]);

  for (auto& drive : drives)
    _Steal (drive);

  for (auto& drive : drives)
    _Wait (drive);

  // One line per drive: how many games were kept, and which were skipped as their install folder is missing (the
  //   first few IDs). The others were skipped as not installed according to the store, without a name, or hidden (the
  //     last two are logged per game above)
  for (auto& [volume, volumeJobs] : volumes)
  {
    constexpr size_t maxListed = 10;

    size_t       kept    = 0,
                 missing = 0,
                 other   = 0;
    std::wstring listed;

    for (const game_job_s* job : volumeJobs)
    {
      if (job->missingFolder)
      {
        if (missing++ < maxListed)
        {
          if (! listed.empty ( ))
            listed += L", ";

          // Its ID was set to 0: the persistent key has it (e.g. Steam's app ID, Epic's AppName)
          listed += SK_UTF8ToWideChar (job->key) + L" (" + SK_UTF8ToWideChar (job->app->second->store_utf8) + L")";
        }
      }

      else if (job->app->second->id == 0)
        other++;
      else
        kept++;
    }

    std::wstring summary = SK_FormatStringW (L"[Library Processing] Volume %ws: %zu game(s) kept", (volume.empty ( ) ? L"(unknown)" : volume.c_str ( )), kept);

    if (missing > 0)
    {
      summary += SK_FormatStringW (L", %zu skipped as their install folder is missing (%ws", missing, listed.c_str ( ));

      if (missing > maxListed)
        summary += SK_FormatStringW (L", and %zu more", missing - maxListed);

      summary += L")";
    }

    if (other > 0)
      summary += SK_FormatStringW (L", %zu skipped for other reasons", other);

    PLOG_DEBUG << summary << ".";
  }

  // The Steam manifests that were read (see SKIF_Steam_SaveManifestCache): only once the Steam scan is in, as saving
  //   drops the manifests it hasn't listed (an early library is processed while it may still be listing them)
  if (steamDone && (_registry.bLibrarySteam || _registry._LibraryHidden))
    SKIF_Steam_SaveManifestCache ( );

  PLOG_DEBUG << "[Library Processing] Processed games on " << volumes.size ( ) << " drive(s) using " << threadsUsed << " thread(s) in " << (SKIF_Util_timeGetTime1 ( ) - dwPhase) << " ms.";
  dwPhase = SKIF_Util_timeGetTime1 ( );

  // Write the updated metadata back to db.json (in memory; the file is written below)
  if (metaAvailable)
  {
    std::scoped_lock jsonLock (self.m_jsonMetaDB_mutex);

    // db.json may be valid JSON of another shape (e.g. a store that is not an object), on which operator [ ] throws
    if (! self.m_jsonMetaDB.is_object ( ) && ! self.m_jsonMetaDB.is_null ( ))
    {
      PLOG_ERROR << "The persistent metadata is not a JSON object; starting over with an empty one...";
      self.m_jsonMetaDB = nlohmann::json::object ( );
    }

    for (auto& job : jobs)
    {
      if (! job.write)
        continue;

      try {
        auto& entry = self.m_jsonMetaDB [job.app->second->store_utf8][job.key];

        // The cover misses as they are now: the job's copy is rebuilt from the record without them, and a cover worker
        //   may have recorded one since the copy was taken (MetaDB_SetCoverMiss)
        if (entry.is_object ( ) && entry.contains ("CoverMisses") && job.meta.is_object ( ))
          job.meta ["CoverMisses"] = entry ["CoverMisses"];

        entry = std::move (job.meta);
      }

      catch (const std::exception& e)
      {
        PLOG_ERROR << "Error occurred when trying to update the JSON metadata for " << job.key << ": " << e.what ( );
      }
    }
  }

  // Shared state, in list order
  for (auto& app : list)
  {
    // For unrecognized categories, add them to SKIF's internal database as well
    const std::string& keyGroup = app.second->skif.category;

    if (! keyGroup.empty() && std::find_if(_registry.vecCategories.begin(), _registry.vecCategories.end(), [&](const SKIF_RegistrySettings::category_s& category) { return category.name == keyGroup; }) == _registry.vecCategories.end())
    {
      // The categories are shared with the main thread
      std::scoped_lock categories_lock (self.m_apps_mutex);

      _registry.vecCategories.push_back (SKIF_RegistrySettings::category_s { keyGroup, false });
      newCategories = true;
    }

    // Games that made it through the processing above (the others have an ID of 0)
    if (app.second->id != 0 && app.second->_status.installed && ! app.second->IsSpecialK ( ))
    {
      // Prepare for the keyboard hint / search/filter functionality
      InsertTrieKey (&app, &labels);

      // No profile mappings for Special K Image Viewer: its folder is the one of Special K itself
      if (app.second->IsSKIV ( ))
        continue;

      std::wstring wsName =
        SK_UTF8ToWideChar (app.second->names.original);

      // Ensure the Profiles registry key is populated properly, but only write it once to ensure
      //   profile folders are not randomly renamed if a game gets renamed on the storefront
      if (ERROR_SUCCESS        == lsKey &&
          ERROR_FILE_NOT_FOUND == RegQueryValueExW (hProfilesKey, app.second->install_dir.c_str(), NULL, NULL, NULL, NULL))
      {
        if (ERROR_SUCCESS != RegSetValueExW (hProfilesKey, app.second->install_dir.c_str(), 0, REG_SZ, (LPBYTE)wsName.data(), (DWORD)wsName.length() * sizeof(wchar_t)))
          PLOG_ERROR   << "Failed adding profile name (" << wsName << ") to registry value: " << app.second->install_dir;
      }

      // Populate a list of Path-to-AppID mappings in the registry for platforms that may not have a manifest that Special K can parse (e.g. Epic)
      std::string appIdMapping = app.second->GetAppIdMapping ( );

      if (ERROR_SUCCESS == lsKey && ! appIdMapping.empty ())
      {
        std::wstring wsAppId =
          SK_UTF8ToWideChar (appIdMapping);

        if (ERROR_SUCCESS != RegSetValueExW (hAppIdsKey, app.second->install_dir.c_str(), 0, REG_SZ, (LPBYTE)wsAppId.data (), (DWORD)wsAppId.length() * sizeof(wchar_t)))
          PLOG_ERROR   << "Failed adding appid mapping (" << wsAppId << ") to registry value : " << appIdMapping;
      }

      // Register profile mappings for all launch configs
      for (auto& lc : app.second->launch_configs)
      {
        auto& exe_path =
          lc.second.executable_path;

        if (ERROR_SUCCESS        == lsKey &&
            ERROR_FILE_NOT_FOUND == RegQueryValueExW (hProfilesKey, exe_path.c_str (), NULL, NULL, NULL, NULL))
        {
          if (ERROR_SUCCESS != RegSetValueExW (hProfilesKey, exe_path.c_str (), 0, REG_SZ, (LPBYTE)wsName.data(), (DWORD)wsName.length() * sizeof(wchar_t)))
            PLOG_ERROR   << "Failed adding profile name (" << wsName << ") to registry value: " << exe_path;
        }
      }

      // Some stores have additional directories (Xbox: app and Program Files folders),
      //   but otherwise the procedure is the same as above: if any is unmapped, map them all.
      std::vector <std::wstring> additionalPaths = app.second->GetAdditionalProfilePaths ( );

      if (! additionalPaths.empty ( ) && ERROR_SUCCESS == lsKey &&
          std::any_of (additionalPaths.begin ( ), additionalPaths.end ( ), [&](const std::wstring& path) {
            return ERROR_FILE_NOT_FOUND == RegQueryValueExW (hProfilesKey, path.c_str(), NULL, NULL, NULL, NULL); }))
      {
        for (auto& path : additionalPaths)
        {
          if (ERROR_SUCCESS != RegSetValueExW (hProfilesKey, path.c_str(), 0, REG_SZ, (LPBYTE)wsName.data(), (DWORD)wsName.length() * sizeof(wchar_t)))
            PLOG_ERROR << "Failed adding profile name (" << wsName << ") to registry value: " << path;
        }
      }
    }

    // Special K: no profile mappings and not in the labels above, but it needs its sort key (names.all_upper_alnum) all the
    //   same, or SortApps ( ) puts it before every other game (an empty name sorts first)
    else if (app.second->id != 0 && app.second->IsSpecialK ( ))
    {
      Trie unused;
      InsertTrieKey (&app, &unused);
    }
  }

  if (ERROR_SUCCESS == lsKey) {
    SKIF_Library_WriteSharedProfileNames (hProfilesKey);
    RegCloseKey (hProfilesKey);
    RegCloseKey (hAppIdsKey);
  }

  PLOG_DEBUG << "[Library Processing] Updated the metadata, categories, search and registry in " << (SKIF_Util_timeGetTime1 ( ) - dwPhase) << " ms.";

  // Update the db.json file with any additions and whatnot
  self.MetaDB_WriteFile ( );

  // We have detected new categories!
  if (newCategories)
  {
    // The categories are shared with the main thread
    std::scoped_lock categories_lock (self.m_apps_mutex);

    // Sort the list of categories
    _registry.vecCategories = _registry.SortCategories (_registry.vecCategories);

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
  }
  };

  if (! early)
  {
    for (auto& scan : scans)
      _Wait (scan);

    _MergeScans (_data->apps, false);

    post = SKIF_Util_timeGetTime1 ( );
    PLOG_DEBUG << "[Library Processing] Loaded the stores' games (in parallel) in " << (post - start) << " ms.";

    _ProcessList (_data->apps, _data->labels, true);
  }

  else
  {
    // The early library: the stores done so far, processed and sorted, handed to the main thread as copies (it may use
    //   them while this thread goes on with the rest)
    AppList earlyApps;
    _MergeScans (earlyApps, true);

    PLOG_DEBUG << "[Library Processing] Still scanning after " << EARLY_LIBRARY_AFTER << " ms: showing the "
               << earlyApps.size ( ) << " games of the stores done so far first.";

    Trie earlyLabels;
    _ProcessList (earlyApps, earlyLabels, inEarly [Scan_Steam] || ! scans [Scan_Steam]);
    SKIF_GamingCollection::SortApps (&earlyApps);

    {
      AppList copies;
      copies.reserve (earlyApps.size ( ));

      for (auto& app : earlyApps)
        copies.emplace_back (app.first, std::shared_ptr <app_record_s> (app.second->Clone ( )));

      Trie labels;
      _MakeLabels (copies, labels);

      _data->earlyApps   = std::move (copies);
      _data->earlyLabels = std::move (labels);
      _data->earlyReady.store (true); // From here on, the main thread owns earlyApps and earlyLabels (SwapInEarlyGames)
    }

    // Wake the main thread to swap in the early library
    PostMessage (SKIF_Notify_hWnd, WM_SKIF_ICON, 0x0, 0x0);

    PLOG_DEBUG << "[Library Processing] Early library ready " << (SKIF_Util_timeGetTime1 ( ) - start) << " ms after the refresh started.";

    // The rest
    for (auto& scan : scans)
      _Wait (scan);

    AppList lateApps;
    _MergeScans (lateApps, false);

    post = SKIF_Util_timeGetTime1 ( );
    PLOG_DEBUG << "[Library Processing] Loaded the stores' games (in parallel) in " << (post - start) << " ms.";

    Trie lateLabels;
    _ProcessList (lateApps, lateLabels, true);

    // The full library: both lists (sorted below), and the labels of all of them
    _data->apps.reserve (earlyApps.size ( ) + lateApps.size ( ));

    for (auto& app : earlyApps)
      _data->apps.emplace_back (std::move (app));

    for (auto& app : lateApps)
      _data->apps.emplace_back (std::move (app));

    _MakeLabels (_data->apps, _data->labels);
  }

  games = _data->apps.size();


  post = SKIF_Util_timeGetTime1 ( );
  games = games - 1; // Do not count Special K as a game
  PLOG_DEBUG << "Finished processing " << games << " detected games in " << (post - pre) << " ms.";

  SKIF_GamingCollection::SortApps (&_data->apps);

  //PLOG_INFO << "Apps were sorted!";

  // The appinfo.vdf reader is handed over with the library
  _Steal (appinfoTask);
  _Wait  (appinfoTask);

  PLOG_INFO << "Finished populating the library list.";

  PLOG_DEBUG << "Library refresh took " << (SKIF_Util_timeGetTime1 ( ) - start) << " ms.";

  PLOG_VERBOSE << "SKIF_LibraryWorker thread stopped!";

  // The last use of _data: from here on, SwapInPopulatedGames ( ) may swap in its results and delete it
  _data->done.store (true);

  // Wake the main thread to swap in the results
  PostMessage (SKIF_Notify_hWnd, WM_SKIF_ICON, 0x0, 0x0);

  //SetThreadPriority (GetCurrentThread (), THREAD_MODE_BACKGROUND_END);

  return 0;
}

#pragma endregion

#pragma region Persistent Metadata

// Basic counter used to provide some additional metadata in the logs
size_t
SKIF_GamingCollection::MetaDB_CountElements (void)
{
  size_t items = 0;

  for (auto& platform : m_jsonMetaDB)
  {
    items += platform.size();
  }

  return items;
}

// This writes the Json object to the disk
bool
SKIF_GamingCollection::MetaDB_WriteFile (void)
{
  std::scoped_lock jsonLock (m_jsonMetaDB_mutex);

  if (! m_jsonMetaDB.is_discarded())
  {
    // Written to a temporary file that then replaces db.json, so a crash or a kill mid-write cannot leave a truncated
    //   db.json behind (which the next launch would move aside as db.json.bak, losing the user's categories etc.)
    const std::wstring tmp = m_metadataPath + L".tmp";

    std::string content;

    try {
      // Invalid UTF-8 is replaced, as dump ( ) otherwise throws on it
      content = m_jsonMetaDB.dump (2, ' ', false, nlohmann::json::error_handler_t::replace);
    }
    catch (const std::exception& e)
    {
      PLOG_ERROR << "Could not serialize persistent metadata: " << e.what ( );
      return false;
    }

    std::ofstream out_file (tmp, std::ios::binary | std::ios::trunc);

    if (! out_file.is_open ( ))
    {
      PLOG_ERROR << "Could not open JSON file for writing: " << tmp;
      return false;
    }

    out_file << content << '\n';
    out_file.close ( );

    if (out_file.fail ( ))
    {
      PLOG_ERROR << "Could not write JSON file: " << tmp;
      DeleteFileW (tmp.c_str ( ));
      return false;
    }

    if (! MoveFileExW (tmp.c_str ( ), m_metadataPath.c_str ( ), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
      PLOG_ERROR << "Could not replace " << m_metadataPath << ": " << SKIF_Util_GetErrorAsWStr ( );
      DeleteFileW (tmp.c_str ( ));
      return false;
    }

    PLOG_INFO << "Successfully wrote persistent metadata (" << MetaDB_CountElements ( ) << " items) to JSON file.";

    return true;
  }

  else
    PLOG_ERROR << "Could not write metadata to JSON file as the metadata had been discarded.";

  return false;
}

#pragma region User Launch Configs (lc_user.json)

std::wstring
SKIF_UserLaunchConfigs::GetPath (void)
{
  static SKIF_CommonPathsCache& _path_cache = SKIF_CommonPathsCache::GetInstance ( );

  return SK_FormatStringW (LR"(%ws\Assets\lc_user.json)", _path_cache.specialk_userdata);
}

static bool
_UserLaunchConfigs_ReadFile (const std::wstring& path, nlohmann::ordered_json& out)
{
  out = nlohmann::ordered_json::object ( );

  if (! PathFileExistsW (path.c_str ( )))
    return true;

  std::ifstream file (path);

  if (! file.is_open ( ))
    return false;

  std::string content ((std::istreambuf_iterator <char> (file)), std::istreambuf_iterator <char> ( ));
  file.close ( );

  // An empty file is the same as no file
  if (content.find_first_not_of (" \t\r\n") == std::string::npos)
    return true;

  nlohmann::ordered_json jf = nlohmann::ordered_json::parse (content, nullptr, false);

  if (jf.is_discarded ( ) || ! jf.is_object ( ))
    return false;

  out = std::move (jf);

  return true;
}

bool
SKIF_UserLaunchConfigs::Get (const app_record_s& app, std::vector <user_launch_config_s>& out)
{
  out.clear ( );

  nlohmann::ordered_json jf;

  if (! _UserLaunchConfigs_ReadFile (GetPath ( ), jf))
  {
    PLOG_ERROR << "Could not parse " << GetPath ( );
    return false;
  }

  auto store = jf.find (app.store_utf8);

  if (store == jf.end ( ) || ! store->is_object ( ))
    return true;

  auto game  = store->find (app.GetPersistentKey ( ));

  if (game == store->end ( ) || ! game->is_array ( ))
    return true;

  for (const auto& entry : *game)
  {
    user_launch_config_s lc;

    // Entries without a Desc / Exe are kept too, so saving doesn't lose them (Properties reports them as errors)
    FromJson (entry, lc);

    if (entry.is_object ( ))
      out.push_back (lc);
  }

  return true;
}

nlohmann::ordered_json
SKIF_UserLaunchConfigs::ToJson (const user_launch_config_s& lc)
{
  nlohmann::ordered_json entry = (lc.extra.is_object ( )) ? lc.extra : nlohmann::ordered_json::object ( );

  // The loader requires all four keys (lc.json format)
  entry ["Desc"] = lc.desc;
  entry ["Exe"]  = lc.exe;
  entry ["Dir"]  = lc.dir;
  entry ["Args"] = lc.args;

  // Optional, so only written if set (an Env that could not be read stays in extra, unless replaced here)
  if (nlohmann::ordered_json env = SKIF_EnvVars::ToJson (lc.env); ! env.empty ( ))
    entry ["Env"] = env;

  return entry;
}

bool
SKIF_UserLaunchConfigs::FromJson (const nlohmann::ordered_json& entry, user_launch_config_s& out)
{
  out = user_launch_config_s { };

  if (! entry.is_object ( ))
    return false;

  auto _String = [&](const char* name, bool& found) -> std::string
  {
    auto it = entry.find (name);
    found   = (it != entry.end ( ) && it->is_string ( ));
    return (found) ? it->get <std::string> ( ) : "";
  };

  bool hasDesc = false, hasExe = false, unused = false;

  out.desc = _String ("Desc", hasDesc);
  out.exe  = _String ("Exe",  hasExe);
  out.dir  = _String ("Dir",  unused);
  out.args = _String ("Args", unused);

  out.extra = entry;

  static const char* knownKeys [] = { "Desc", "Exe", "Dir", "Args" };

  for (const char* known : knownKeys)
    out.extra.erase (std::string (known));

  // Env is only taken out of extra if it can be read, so one that can't is written back unchanged
  if (auto env = entry.find ("Env"); env != entry.end ( ) && SKIF_EnvVars::FromJson (*env, out.env))
    out.extra.erase ("Env");

  // The loader of the library requires these
  return (hasDesc && hasExe);
}

std::string
SKIF_UserLaunchConfigs::Export (const app_record_s& app, const std::vector <user_launch_config_s>& configs)
{
  nlohmann::ordered_json entries = nlohmann::ordered_json::array ( );

  for (const auto& lc : configs)
    entries.push_back (ToJson (lc));

  nlohmann::ordered_json jf = nlohmann::ordered_json::object ( );
  jf [app.store_utf8] [app.GetPersistentKey ( )] = entries;

  try {
    return jf.dump (2);
  }

  catch (const std::exception& e)
  {
    PLOG_ERROR << "Error occurred when trying to export launch configs: " << e.what ( );
  }

  return "";
}

bool
SKIF_UserLaunchConfigs::Import (const app_record_s& app, const std::string& text, std::vector <user_launch_config_s>& out, std::string& error)
{
  out.clear   ( );
  error.clear ( );

  nlohmann::ordered_json jf = nlohmann::ordered_json::parse (text, nullptr, false);

  if (jf.is_discarded ( ) || (! jf.is_object ( ) && ! jf.is_array ( )))
  {
    error = "The clipboard does not contain any launch options.";
    return false;
  }

  const nlohmann::ordered_json* entries = nullptr;
  nlohmann::ordered_json        single  = nlohmann::ordered_json::array ( );

  // A single entry
  if (jf.is_object ( ) && jf.contains ("Desc"))
  {
    single.push_back (jf);
    entries = &single;
  }

  // An array of entries
  else if (jf.is_array ( ))
    entries = &jf;

  // { "<store>": { "<key>": [ ... ] } }: the entries of this game, else those of the only game in it
  else
  {
    auto store = jf.find (app.store_utf8);

    if (store != jf.end ( ) && store->is_object ( ))
    {
      auto game = store->find (app.GetPersistentKey ( ));

      if (game != store->end ( ) && game->is_array ( ))
        entries = &(*game);
    }

    if (entries == nullptr)
    {
      int games = 0;

      for (const auto& s : jf)
      {
        if (! s.is_object ( ))
          continue;

        for (const auto& g : s)
        {
          if (! g.is_array ( ))
            continue;

          games++;
          entries = &g;
        }
      }

      if (games > 1)
      {
        error   = "The clipboard holds launch options of several games. Copy the ones of this game only.";
        entries = nullptr;
        return false;
      }
    }
  }

  if (entries != nullptr)
  {
    for (const auto& entry : *entries)
    {
      user_launch_config_s lc;

      if (FromJson (entry, lc))
        out.push_back (lc);
    }
  }

  if (out.empty ( ))
  {
    error = "The clipboard does not contain any launch options.";
    return false;
  }

  return true;
}

bool
SKIF_UserLaunchConfigs::Set (const app_record_s& app, const std::vector <user_launch_config_s>& configs)
{
  const std::wstring path = GetPath ( );

  // Read the file again right before writing, so edits made elsewhere in the meantime are kept
  nlohmann::ordered_json jf;

  if (! _UserLaunchConfigs_ReadFile (path, jf))
  {
    PLOG_ERROR << "Refusing to write " << path << " as the existing file could not be parsed";
    return false;
  }

  const std::string key = app.GetPersistentKey ( );

  try {
    if (jf.contains (app.store_utf8) && ! jf [app.store_utf8].is_object ( ))
    {
      PLOG_ERROR << "Refusing to write " << path << " as \"" << app.store_utf8 << "\" is not an object";
      return false;
    }

    if (configs.empty ( ))
    {
      if (jf.contains (app.store_utf8))
      {
        jf [app.store_utf8].erase (key);

        if (jf [app.store_utf8].empty ( ))
          jf.erase (app.store_utf8);
      }
    }

    else
    {
      nlohmann::ordered_json entries = nlohmann::ordered_json::array ( );

      for (const auto& lc : configs)
        entries.push_back (ToJson (lc));

      jf [app.store_utf8] [key] = entries;
    }

    std::error_code ec;
    std::filesystem::create_directories (std::filesystem::path (path).parent_path ( ), ec);

    const std::wstring tmp = path + L".tmp";

    std::ofstream file (tmp, std::ios::binary | std::ios::trunc);

    if (! file.is_open ( ))
    {
      PLOG_ERROR << "Could not open " << tmp << " for writing";
      return false;
    }

    file << jf.dump (2);
    file.close ( );

    if (file.fail ( ))
    {
      PLOG_ERROR << "Could not write " << tmp;
      DeleteFileW (tmp.c_str ( ));
      return false;
    }

    if (! MoveFileExW (tmp.c_str ( ), path.c_str ( ), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
      PLOG_ERROR << "Could not replace " << path << ": " << SKIF_Util_GetErrorAsWStr ( );
      DeleteFileW (tmp.c_str ( ));
      return false;
    }
  }

  catch (const std::exception& e)
  {
    PLOG_ERROR << "Error occurred when trying to write " << path << ": " << e.what ( );
    return false;
  }

  PLOG_INFO << "Wrote " << configs.size ( ) << " user launch config(s) for " << app.store_utf8 << " " << key << " to " << path;

  return true;
}

#pragma endregion

// db.json "DefaultLaunch": the launch config SKIF uses by default (app_record_s::launch_ref_s)
nlohmann::json
SKIF_Library_LaunchRefToJson (const app_record_s::launch_ref_s& ref)
{
  return nlohmann::json {
    { "Source", ref.source },
    { "Exe",    ref.exe    },
    { "Args",   ref.args   },
    { "Desc",   ref.desc   }
  };
}

app_record_s::launch_ref_s
SKIF_Library_LaunchRefFromJson (const nlohmann::json& j)
{
  app_record_s::launch_ref_s ref;

  if (! j.is_object ( ))
    return ref;

  auto _String = [&](const char* name) -> std::string
  {
    auto it = j.find (name);
    return (it != j.end ( ) && it->is_string ( )) ? it->get <std::string> ( ) : "";
  };

  ref.source = _String ("Source");
  ref.exe    = _String ("Exe");
  ref.args   = _String ("Args");
  ref.desc   = _String ("Desc");

  if (ref.source != "Platform" && ref.source != "SKIF" && ref.source != "User")
    ref = app_record_s::launch_ref_s { };

  return ref;
}

// This both updates the metadata and optionally writes the new object to the disk
bool
SKIF_GamingCollection::MetaDB_UpdateApp (app_record_s* pApp, bool bWriteToDisk)
{
  std::scoped_lock jsonLock (m_jsonMetaDB_mutex);

  // Update the db.json file with any new values
  if (! m_jsonMetaDB.is_discarded())
  {
    std::string item = pApp->GetPersistentKey ( );

    try {
      auto& key = m_jsonMetaDB[pApp->store_utf8][item];

      // Kept as they are: the cover misses (MetaDB_SetCoverMiss) are not part of the record
      nlohmann::json coverMisses = (key.is_object ( ) && key.contains ("CoverMisses")) ? key ["CoverMisses"] : nlohmann::json ( );

      // Update the values in the Json object
      // The auto-stop behavior is no longer stored here (see SKIF_LaunchBehaviors), so an old "AutoStop" is dropped
      key = {
        { "Name",     pApp->skif.name      },
        { "CPU",      pApp->skif.cpu_type  },
        { "CPUCached",pApp->skif.cpu_cached},
        { "Hidden",   pApp->skif.hidden    },
        { "Uses",     pApp->skif.uses      },
        { "Used",     pApp->skif.used      },
        { "Category", pApp->skif.category  },
        { "Pin",      pApp->skif.pinned    }
      };

      if (pApp->isInstantPlayCompatible ( ))
        key += { "InstantPlay", pApp->skif.instant_play };

      if (! pApp->skif.default_launch.empty ( ))
        key ["DefaultLaunch"] = SKIF_Library_LaunchRefToJson (pApp->skif.default_launch);

      if (coverMisses.is_object ( ))
        key ["CoverMisses"] = std::move (coverMisses);

      return ! bWriteToDisk || MetaDB_WriteFile ( );
    }
    catch (const std::exception&)
    {
      PLOG_ERROR << "Error occurred when trying to update the JSON metadata for " << item;
    }
  }

  else
    PLOG_ERROR << "Could not write metadata to JSON file as the metadata had been discarded.";

  return false;
}

// This updates the category name of all items in the JSON
bool
SKIF_GamingCollection::MetaDB_SetCategoryName (std::string szOld, std::string szNew)
{
  if (szOld.empty())
    return false;

  std::scoped_lock jsonLock (m_jsonMetaDB_mutex);

  if (! m_jsonMetaDB.is_discarded())
  {
    for (auto& platform : m_jsonMetaDB)
    {
      for (auto& game : platform)
      {
        if (! game.empty() && game.contains("Category") && game.at("Category") == szOld)
          game.at("Category") = szNew;
      }
    }

    return MetaDB_WriteFile ( );
  }

  else
    PLOG_ERROR << "Could not write metadata to JSON file as the metadata had been discarded.";

  return false;
}

// The game's "CoverMisses" object in db.json, or nullptr if it has none (under m_jsonMetaDB_mutex)
static nlohmann::json*
_FindCoverMisses (nlohmann::json& db, const app_record_s* pApp)
{
  if (pApp == nullptr || db.is_discarded ( ) || ! db.is_object ( ))
    return nullptr;

  auto store = db.find (pApp->store_utf8);

  if (store == db.end ( ) || ! store->is_object ( ))
    return nullptr;

  auto entry = store->find (pApp->GetPersistentKey ( ));

  if (entry == store->end ( ) || ! entry->is_object ( ))
    return nullptr;

  auto misses = entry->find ("CoverMisses");

  if (misses == entry->end ( ) || ! misses->is_object ( ))
    return nullptr;

  return &(*misses);
}

// Whether a miss recorded at the given UNIX time is still recent enough to not ask the source again
static bool
_IsRecentCoverMiss (const nlohmann::json& value)
{
  if (! value.is_number_integer ( ))
    return false;

  const long long age = static_cast <long long> (_time64 (nullptr)) - value.get <long long> ( );

  // A time in the future (the clock was changed) counts as recent, but only for as long as a miss would
  return (age < SKIF_GamingCollection::COVER_MISS_RETRY && age > -SKIF_GamingCollection::COVER_MISS_RETRY);
}

bool
SKIF_GamingCollection::MetaDB_IsCoverMiss (const app_record_s* pApp, const char* source, bool quiet)
{
  std::scoped_lock jsonLock (m_jsonMetaDB_mutex);

  nlohmann::json* misses = _FindCoverMisses (m_jsonMetaDB, pApp);

  if (misses == nullptr)
    return false;

  auto miss = misses->find (source);

  if (miss == misses->end ( ) || ! _IsRecentCoverMiss (*miss))
    return false;

  if (! quiet)
    PLOG_VERBOSE << "Not looking up the " << source << " cover of " << pApp->store_utf8 << " game " << pApp->GetPersistentKey ( )
               << ": none was found within the last " << (COVER_MISS_RETRY / (24 * 60 * 60)) << " days.";

  return true;
}

void
SKIF_GamingCollection::MetaDB_SetCoverMiss (const app_record_s* pApp, const char* source)
{
  if (pApp == nullptr)
    return;

  std::scoped_lock jsonLock (m_jsonMetaDB_mutex);

  if (m_jsonMetaDB.is_discarded ( ) || (! m_jsonMetaDB.is_object ( ) && ! m_jsonMetaDB.is_null ( )))
    return;

  try {
    auto& entry = m_jsonMetaDB [pApp->store_utf8][pApp->GetPersistentKey ( )];

    if (! entry.is_object ( ))
      entry = nlohmann::json::object ( );

    auto& misses = entry ["CoverMisses"];

    if (! misses.is_object ( ))
      misses = nlohmann::json::object ( );

    misses [source] = static_cast <long long> (_time64 (nullptr));
  }
  catch (const std::exception& e)
  {
    PLOG_ERROR << "Error occurred when trying to record a cover miss for " << pApp->GetPersistentKey ( ) << ": " << e.what ( );
    return;
  }

  PLOG_INFO << "No " << source << " cover of " << pApp->store_utf8 << " game " << pApp->GetPersistentKey ( )
            << " was found; not looking it up again for " << (COVER_MISS_RETRY / (24 * 60 * 60)) << " days.";

  MetaDB_WriteFile ( );
}

bool
SKIF_GamingCollection::MetaDB_HasCoverMisses (const app_record_s* pApp)
{
  std::scoped_lock jsonLock (m_jsonMetaDB_mutex);

  nlohmann::json* misses = _FindCoverMisses (m_jsonMetaDB, pApp);

  if (misses != nullptr)
    for (auto& miss : *misses)
      if (_IsRecentCoverMiss (miss))
        return true;

  return false;
}

bool
SKIF_GamingCollection::MetaDB_ClearCoverMisses (const app_record_s* pApp)
{
  std::scoped_lock jsonLock (m_jsonMetaDB_mutex);

  nlohmann::json* misses = _FindCoverMisses (m_jsonMetaDB, pApp);

  if (misses == nullptr || misses->empty ( ))
    return false;

  bool recent = false;

  for (auto& miss : *misses)
    recent = (recent || _IsRecentCoverMiss (miss));

  // The game's entry without them
  m_jsonMetaDB [pApp->store_utf8][pApp->GetPersistentKey ( )].erase ("CoverMisses");

  MetaDB_WriteFile ( );

  return recent;
}

#pragma endregion


SKIF_GamingCollection::SKIF_GamingCollection (void)
{
  //static SKIF_RegistrySettings& _registry = SKIF_RegistrySettings::GetInstance ( );


}