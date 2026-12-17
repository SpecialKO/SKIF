#pragma once
#include <vector>
#include <string>
#include <memory>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

typedef unsigned int UpdateFlags;  // -> enum UpdateFlags_

enum UpdateFlags_
{
  UpdateFlags_Unknown           = 0,
  UpdateFlags_Available         = 1 << 0, // Indicate a version is available
  UpdateFlags_Newer             = 1 << 1, // Indicate the found version is newer
  UpdateFlags_Older             = 1 << 2, // Indicate the found version is older
  UpdateFlags_Downloaded        = 1 << 3, // Indicate the found version is available locally
  UpdateFlags_Ignored           = 1 << 4, // Indicate the found version is ignored (registry)
  UpdateFlags_Failed            = 1 << 5, // Indicate the download failed
  UpdateFlags_Forced            = 1 << 6  // Indicate the update check was forced
};

// Singleton struct
struct SKIF_Updater {

  enum class WindowType {
    ChangesFull,
    ChangesAutoUpdate,
    Updater,
  };

  struct version_s {
    std::string version;
    std::string description;
    std::vector <std::string> branches;
    std::string changes;
    std::string url;
    std::string filename;
    std::string checksum;
    bool        is_branch;
    bool        is_current;
    bool        is_newer;
    bool        is_older;
  };

  // Used to hold formatted changes displayed in SKIF
  struct changelog_s {
    std::vector<char> notes;
    float lines         = 0;
    size_t max_length   = 0;

    struct imgui_cache_s {
      float font_size = 0.0f;
      float max_w     = 0.0f;
    } imgui_cache;
  };

  // Public variables

  // Used to contain the results of an update check
  struct results_s {
    UpdateFlags state = UpdateFlags_Unknown;
    std::string  version;
    std::string  sha256;                // Holds the SHA256 of the expected new version's installer (empty if unlisted)
    bool         different_build = false; // The expected new version has the same version number but is a different build
    std::wstring filename;
    std::string  description;           // Holds the expected new version
    std::string  description_latest;    // Holds the very latest verion
    std::string  description_installed; // Holds the installed version
    std::string  release_notes;
    std::string  history;
    std::string  patrons;
    std::vector <std::pair<std::string, std::string>> update_channels; // only ever used on the very first run
    bool rollbackAvailable = false; // Indicates SKIF can roll back
    std::vector <version_s> versions;

    //version_s* ver_local    = nullptr;
    //version_s* ver_next     = nullptr;
    //version_s* ver_previous = nullptr;

    changelog_s release_notes_formatted;
    changelog_s history_formatted;
  };

  // Public functions
  void                                                RefreshResults      (void);
  void                                                CheckForUpdates     (bool _forced = false, bool _rollback = false);
  bool                                                IsRunning           (void);
  bool                                                IsRollbackAvailable (void);
  std::string                                         GetPatrons          (void);
  std::string                                         GetHistory          (void);
  changelog_s                                         GetAutoUpdateNotes  (void);
  std::vector <std::pair <std::string, std::string>>* GetChannels         (void);
               std::pair <std::string, std::string>*  GetChannel          (void);
  void                                                SetChannel          (std::pair <std::string, std::string>* _channel);
  void                                                SetIgnoredUpdate    (std::wstring update);
  void                                                RecordPendingInstall(void); // Call right before launching the downloaded installer
  UpdateFlags                                         GetState            (void);
  results_s&                                          GetResults          (void);
  void                                                Show                (WindowType type);
  void                                                ProcessWindows      (void);

  static SKIF_Updater& GetInstance (void)
  {
      static SKIF_Updater instance;
      return instance;
  }

  SKIF_Updater (SKIF_Updater const&) = delete; // Delete copy constructor
  SKIF_Updater (SKIF_Updater&&)      = delete; // Delete move constructor

private:
  // Triple-buffer updates so we can go lock-free
  struct result_snapshot_s {
    results_s results;
  } snapshots [3];

  results_s&                                         results = snapshots[0].results;
  std::pair<std::string, std::string>                  empty = std::pair("", ""); // dummy (used when there's no match to be found)
  std::pair<std::string, std::string>*               channel = &empty;
  std::vector <std::pair<std::string, std::string>>  channels; // static
  changelog_s                          auto_updater_formatted;
  bool                                               pending = true;

  std::atomic<int> snapshot_idx_reading = 0,
                   snapshot_idx_written = 1,
                   updater_running      = 0; // 0 = No update check has run,            1 = Update check is running,       2 = Update check has completed

  std::atomic<bool> forced   = false; // Only used internally for forced updates
  std::atomic<bool> rollback = false; // Only used internally when triggering a rollback
  std::atomic<bool> awake    = false; // Used to protect against sporadic wake-ups

  struct Window {
    HWND         hwnd = nullptr;
    bool         show = false;
    std:: string label;
  } wndChangesFull, wndChangesAU, wndUpdater;

  // Separate windows
  void         DrawWindowChanges  (Window* wnd, WindowType type);
  void         DrawWindowUpdater  (Window* wnd);

  // Overlay on top of the main window
  void         DrawOverlayChanges (Window* wnd, WindowType type);
  void         DrawOverlayUpdater (Window* wnd);

               SKIF_Updater       (void);
  void         ClearOldUpdates    (void);
  void         PerformUpdateCheck (results_s& _res);
  std::wstring ReadPatronsFile    (void);
  void         ReadChangesFile    (void);
};