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

#include "library_ui.h"
#include <utility/file_detection.h>

// Last, as it defines short macros such as _ ( )
#include <utility/l10n.h>

#pragma region LaunchGame

// A launch that waits for the first scan of its game's folder (anti-cheat, see utility/file_detection.h): LaunchGame ( )
//   stores it and returns, DrawLaunchScanPopup ( ) shows "Scanning game folder..." and launches it once the scan is done
struct pending_launch_s {
  bool         active      = false;
  app_key_s    game        = { };
  int          configId    = -1;    // launch_config_s::id (the map key may change, see UpdateInjectionStrategy ( )), as the record may be replaced meanwhile
  bool         viaPlatform = false; // launchViaPlatform
  bool         instant     = false; // launchInstant
  std::wstring folder;
  DWORD        started     = 0;     // SKIF_Util_timeGetTime ( )
  bool         popupOpened = false;
};

static pending_launch_s s_pendingLaunch;
static bool             s_launchAfterScan = false; // LaunchGame ( ) is called by DrawLaunchScanPopup ( ): don't wait again

// Gives up waiting after this long (ms): the game is then launched as if no anti-cheat was found
static constexpr DWORD  LAUNCH_SCAN_TIMEOUT = 30000;

// The game whose row (list) or tile (grid) the mouse is over, and the frame it was last seen there
static app_key_s        s_mouseHoveredGame  = { };
static int              s_mouseHoveredFrame = -1;

// A launch updates the game's Uses / Used values, which moves it in the library when sorted by them. While the mouse is
//   over the launched game, the re-sort waits until it no longer is: another game would otherwise take its place under
//     the mouse right away (e.g. between the clicks of a double-click). Launches by keyboard / gamepad re-sort at once.
static app_key_s        s_sortDeferredFor   = { };
static bool             s_sortDeferred      = false;

void
SKIF_Lib_TrackMouseHover (const app_key_s& game)
{
  ImGuiContext& g = *GImGui;

  // While navigating by keyboard / gamepad, IsItemHovered ( ) reports the focused item instead of the mouse
  if (g.NavHighlightItemUnderNav && g.NavCursorVisible)
    return;

  if (ImGui::IsItemHovered (ImGuiHoveredFlags_NoNavOverride))
  {
    s_mouseHoveredGame  = game;
    s_mouseHoveredFrame = ImGui::GetFrameCount ( );
  }
}

static bool
SKIF_Lib_IsMouseHovering (const app_key_s& game)
{
  // The list and grid are drawn before the launch logic runs, but allow the previous frame as well for launches that
  //   happen earlier in the frame (e.g. DrawLaunchScanPopup ( ))
  return (s_mouseHoveredFrame >= ImGui::GetFrameCount ( ) - 1 && s_mouseHoveredGame == game);
}

void
SKIF_Lib_UpdateDeferredSort (void)
{
  static SKIF_GamingCollection& _games      = SKIF_GamingCollection::Get ( );

  if (! s_sortDeferred || SKIF_Lib_IsMouseHovering (s_sortDeferredFor))
    return;

  s_sortDeferred    = false;
  s_sortDeferredFor = { };

  SKIF_GamingCollection::SortApps (&_games.GetApps());
  sort_changed = true;
}

void
LaunchGame (app_record_s* pApp)
{
  static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( );
  static SKIF_InjectionContext& _inject     = SKIF_InjectionContext::GetInstance ( );
  static SKIF_GamingCollection& _games      = SKIF_GamingCollection::Get ( );

  if (launchConfig == nullptr)
    return;

  DWORD current_time = SKIF_Util_timeGetTime ( );

  if ( pApp->RequiresValidExecutable ( ) &&
      ! launchConfig->isExecutableFullPathValid ( ))
  {
    SKIF_ImGui_InfoMessage (_("Missing executable"), std::string (_("Could not launch game due to missing executable:")) + "\n\n" + launchConfig->getExecutableFullPathUTF8 ( ));
  }

  else {
    // Special K Image Viewer is not a game: it has nothing to do with the injection service, which is left as it is
    const bool isSKIV          = pApp->IsSKIV ( );

    // The state of the launch config being launched (a local install may be next to only one of the executables), else
    //   of the game (launch configs that were not resolved, e.g. without a valid executable)
    const InjectionType lcType = launchConfig->injection.injection.type;
    bool localInjection        = (lcType != InjectionType::Unknown) ? (lcType                                   == InjectionType::Local)
                                                                    : (pApp->specialk.injection.injection.type == InjectionType::Local);
    bool usingSK               = localInjection;

    // Special K is disabled by default for games with anti-cheat, so a game whose folder is still being scanned for the
    //   first time (usually done already, as selecting the game queues it) is launched once the scan is done. Not needed
    //     without Special K, or with a local install (which the anti-cheat default does not apply to).
    if (! isSKIV && ! s_launchAfterScan && ! launchWithoutSK && ! localInjection && ! launchConfig->install_dir.empty ( ) &&
        SKIF_FileDetection::Get (launchConfig->install_dir)->state == SKIF_FileDetection::result_s::State::Pending)
    {
      PLOG_INFO << "Waiting for the first scan of the game's folder before launching: " << launchConfig->install_dir;

      s_pendingLaunch             = { };
      s_pendingLaunch.active      = true;
      s_pendingLaunch.game        = pApp->GetKey ( );
      s_pendingLaunch.configId    = launchConfig->id;
      s_pendingLaunch.viaPlatform = launchViaPlatform;
      s_pendingLaunch.instant     = launchInstant;
      s_pendingLaunch.folder      = launchConfig->install_dir;
      s_pendingLaunch.started     = SKIF_Util_timeGetTime ( );

      return;
    }

    // Increment the uses count and used timestamp
    time_t ltime;
    time (&ltime);
    pApp->skif.used           = std::to_string(ltime);
    pApp->skif.used_formatted = SK_WideCharToUTF8 (SKIF_Util_timeGetTimeAsWStr (ltime));
    pApp->skif.uses++;


    // SERVICE PREPARATIONS


    if (isSKIV)
    { }

    // Check if the injection service should be used
    else if (! usingSK)
    {
      PLOG_INFO_IF (launchConfig->isDisabledForAntiCheat ( )) << "Special K is disabled by default as the game uses anti-cheat.";

      bool isLocalBlacklisted  = launchConfig->isBlacklisted ( ),
           isGlobalBlacklisted = _inject._TestUserList (launchConfig->getExecutableFullPathUTF8 ( ).c_str (), false),
           isBlacklisted       = (isLocalBlacklisted || isGlobalBlacklisted);

      // The launch behaviors (Properties) allows a blacklisted game to still use the service if Ignore Blacklist is set
      usingSK = ! launchWithoutSK       &&
              (! isBlacklisted || launchConfig->isIgnoringBlacklist ( ));

      if (usingSK)
      {
        // Whitelist the game if it hasn't been already (store-specific; Steam needs none)
        if (! isBlacklisted)
          pApp->WhitelistForInjection (launchConfig);

        // Ignore Blacklist only starts the service: make sure Special K stays inactive in the executable itself, also
        //   without a SpecialK.deny file (e.g. it is disabled by default as the game uses anti-cheat)
        else if (isLocalBlacklisted)
          _inject.BlacklistExecutable (launchConfig->getExecutableFullPath ( ));

        // Disable the first service notification
        if (_registry.bMinimizeOnGameLaunch)
          _registry._SuppressServiceNotification = true;
      }

      if (_inject.bHasServlet)
      {
        // Kickstart service if it is currently not running
        if (usingSK && ! _inject.bCurrentState)
          _inject._StartStopInject (false, true, launchConfig->isElevated( ), static_cast <int> (SKIF_LaunchBehaviors::Resolve (launchConfig->getExecutableFullPath ( )).autoStop));

        // Stop the service if the user attempts to launch without SK
        else if (! usingSK && _inject.bCurrentState)
          _inject._StartStopInject (true);
      }

      PLOG_ERROR_IF (! _inject.bHasServlet) << "The injection service could not be started due to missing critical files! Please reinstall Special K using the latest installer.";
    }

    // Create the injection acknowledge events in case of a local injection
    else {
      _inject.SetInjectAckEx     (true);
      _inject.SetInjectExitAckEx (true);
    }


    // LAUNCH PREPARATIONS


    // Some stores and situations always or preferably use an instant launch (but Play with > platform is always explicit)
    if (! launchInstant && pApp->PrefersInstantLaunch (launchViaPlatform, launchConfig))
      launchInstant = true;


    // LAUNCH PROCEDURES

    pApp->launch_failed = false;

    app_record_s::launch_context_s
      ctx                = { };
      ctx.config         = launchConfig;
      ctx.instant        = launchInstant;
      ctx.usingSK        = usingSK;
      ctx.localInjection = localInjection;
      ctx.timeNow        = current_time;

    // Store-specific launch (store client, or an instant launch of the executable)
    pApp->Launch (ctx);

    // Fallback for minimizing SKIF when not using SK if configured as such
    if (_registry.bMinimizeOnGameLaunch && ! usingSK && ! isSKIV && SKIF_ImGui_hWnd != NULL)
      ShowWindowAsync (SKIF_ImGui_hWnd, SW_SHOWMINNOACTIVE);

    // Update the db.json file with the new Uses/Used values
    SKIF_GamingCollection::Get ( ).MetaDB_UpdateApp (pApp, true);

    // Ensure the sort order is updated as well; not while the mouse is over the game (see SKIF_Lib_UpdateDeferredSort ( ))
    if (SKIF_Lib_IsMouseHovering (pApp->GetKey ( )))
    {
      s_sortDeferred    = true;
      s_sortDeferredFor = pApp->GetKey ( );
    }

    else
    {
      s_sortDeferred    = false;
      s_sortDeferredFor = { };

      SKIF_GamingCollection::SortApps (&_games.GetApps());
      sort_changed = true;
    }
  }
}


// Popup: "Scanning game folder..." while a launch waits for the first scan of its game's folder (see LaunchGame ( )).
//   Launches the game once the scan is done (or failed), or after LAUNCH_SCAN_TIMEOUT; Cancel drops the launch.
void
DrawLaunchScanPopup (void)
{
  static SKIF_GamingCollection& _games      = SKIF_GamingCollection::Get ( );

  if (! s_pendingLaunch.active)
    return;

  constexpr const char* popupId = "###PopupLaunchScan";

  const SKIF_FileDetection::result_ptr detection = SKIF_FileDetection::Get (s_pendingLaunch.folder, false);
  const DWORD elapsed  = SKIF_Util_timeGetTime ( ) - s_pendingLaunch.started;
  const bool  timedOut = (elapsed >= LAUNCH_SCAN_TIMEOUT);
  const bool  finished = (detection->state != SKIF_FileDetection::result_s::State::Pending);
  bool        cancel   = false;

  if (! finished && ! timedOut)
  {
    if (! s_pendingLaunch.popupOpened)
    {
      ImGui::OpenPopup (popupId);
      s_pendingLaunch.popupOpened = true;
    }

    ImGui::SetNextWindowSize (ImVec2 (0.0f, 0.0f));
    ImGui::SetNextWindowPos  (ImGui::GetCurrentWindowRead ( )->Viewport->GetMainRect ( ).GetCenter ( ), ImGuiCond_Always, ImVec2 (0.5f, 0.5f));

    if (ImGui::BeginPopupModal (L_("Scanning game folder...###PopupLaunchScan"), nullptr,
                                  ImGuiWindowFlags_NoResize |
                                  ImGuiWindowFlags_NoMove   |
                                  ImGuiWindowFlags_AlwaysAutoResize))
    {
      SKIF_ImGui_Spacing ( );

      // A simple progress indicator, as the scan does not know how many files there are
      static constexpr const char* dots [] = { "", ".", "..", "..." };

      ImGui::TextUnformatted (_("Checking the game for anti-cheat before it is launched."));
      ImGui::TextColored     (ImGui::GetStyleColorVec4 (ImGuiCol_TextDisabled), "%s%s", _("Scanning the game's files"), dots [(elapsed / 400) % 4]);

      SKIF_ImGui_Spacing ( );

      if (ImGui::Button (L_("Cancel###PopupLaunchScanCancel"), ImVec2 (100.0f * SKIF_ImGui_GlobalDPIScale, 25.0f * SKIF_ImGui_GlobalDPIScale)))
        cancel = true;

      if (ImGui::IsKeyPressed (ImGuiKey_Escape))
        cancel = true;

      if (cancel)
        ImGui::CloseCurrentPopup ( );

      ImGui::EndPopup ( );
    }

    // Closed some other way (e.g. by another popup)
    else if (s_pendingLaunch.popupOpened)
      cancel = true;

    if (cancel)
    {
      PLOG_INFO << "The launch was cancelled while the game's folder was being scanned.";
      s_pendingLaunch = { };
      return;
    }

    // Keep drawing frames for the indicator and the timeout (the end of the scan also wakes SKIF: WM_SKIF_FILEDETECTION)
    extern int addAdditionalFrames;
    addAdditionalFrames += 1;

    return;
  }

  // Done (or given up): close the popup and launch
  if (s_pendingLaunch.popupOpened && ImGui::BeginPopupModal (popupId))
  {
    ImGui::CloseCurrentPopup ( );
    ImGui::EndPopup          ( );
  }

  PLOG_WARNING_IF (timedOut && ! finished) << "Gave up waiting for the scan of the game's folder; launching anyway.";

  const pending_launch_s pending = s_pendingLaunch;
  s_pendingLaunch = { };

  app_record_s* pApp = _games.Find (pending.game);

  if (pApp == nullptr)
    return;

  auto it = std::find_if (pApp->launch_configs.begin ( ), pApp->launch_configs.end ( ),
    [&](const auto& cfg) { return cfg.second.id == pending.configId; });

  if (it == pApp->launch_configs.end ( ))
    return;

  // As the library tab's launch logic (library.cpp), with the request that was waiting
  launchConfig      = &it->second;
  launchViaPlatform = pending.viaPlatform;
  launchInstant     = pending.instant;
  launchWithoutSK   = false;

  s_launchAfterScan = true;
  LaunchGame (pApp);
  s_launchAfterScan = false;

  launchConfig      = pApp->GetDefaultLaunchConfig ( );
  launchGame        = false;
  launchViaPlatform = false;
  launchInstant     = false;
  launchWithoutSK   = false;
}

#pragma endregion


#pragma region UpdateGameCover

// The file extension to keep a saved cover image as, based on its file signature:
//   .jpg or .png, or empty for any other format (which then needs to be converted to PNG)
static std::wstring
SKIF_Lib_GetCoverExtension (const std::wstring& path)
{
  static constexpr unsigned char sigPNG [8] = { 0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A };
                   unsigned char sig    [8] = { };

  std::ifstream file (path, std::ios::binary);

  if (! file.read (reinterpret_cast <char*> (sig), sizeof (sig)))
    return L"";

  if (sig [0] == 0xFF && sig [1] == 0xD8) // JPEG (SOI; Start of Image)
    return L".jpg";

  if (memcmp (sig, sigPNG, sizeof (sigPNG)) == 0)
    return L".png"; // Also animated PNGs (APNG), which play while hovered

  if (memcmp (sig, "GIF8", 4) == 0)
    return L".gif"; // Kept as it is, as it may be animated

  if (memcmp (sig, "RIFF", 4) == 0 && IsAnimatedImageFile (path))
    return L".webp"; // An animated WebP is kept as it is (a still one is converted to PNG)

  return L"";
}

// The extensions a custom cover can have (FindCustomArtwork), and the previous custom cover: <asset folder>previous-cover.<ext>,
//   the custom cover replaced (SaveGameCover) or reset last. Named so it is no cover ("cover*") to the rest of SKIF.
static const wchar_t* const s_coverExts [] = { L".png", L".jpg", L".gif", L".webp" };

static void
_DeletePreviousCover (const std::wstring& assetDir)
{
  for (const wchar_t* ext : s_coverExts)
    DeleteFileW ((assetDir + L"previous-cover" + ext).c_str ( ));
}

std::wstring
SKIF_Lib_FindPreviousCover (app_record_s* pApp)
{
  const std::wstring assetDir = (pApp != nullptr) ? pApp->GetAssetDirectory ( ) : L"";

  if (! assetDir.empty ( ))
    for (const wchar_t* ext : s_coverExts)
      if (PathFileExistsW ((assetDir + L"previous-cover" + ext).c_str ( )))
        return assetDir + L"previous-cover" + ext;

  return L"";
}

bool
SKIF_Lib_KeepPreviousCover (const std::wstring& assetDir)
{
  bool kept    = false;
  bool cleared = false;

  for (const wchar_t* ext : s_coverExts)
  {
    const std::wstring current = assetDir + L"cover" + ext;

    if (! PathFileExistsW (current.c_str ( )))
      continue;

    // The one kept before goes (once there is one to keep)
    if (! cleared)
    {
      _DeletePreviousCover (assetDir);
      cleared = true;
    }

    if (MoveFileExW (current.c_str ( ), (assetDir + L"previous-cover" + ext).c_str ( ), MOVEFILE_REPLACE_EXISTING))
      kept = true;
  }

  return kept;
}

bool
SKIF_Lib_RestorePreviousCover (app_record_s* pApp)
{
  const std::wstring previous = SKIF_Lib_FindPreviousCover (pApp);

  if (previous.empty ( ))
    return false;

  const std::wstring assetDir = pApp->GetAssetDirectory ( );
  const std::wstring ext      = std::filesystem::path (previous).extension ( ).wstring ( );

  // The current custom cover (if any) steps aside first
  std::vector <std::wstring> current;

  for (const wchar_t* cur : s_coverExts)
  {
    if (MoveFileExW ((assetDir + L"cover" + cur).c_str ( ), (assetDir + L"cover" + cur + L".swap").c_str ( ), MOVEFILE_REPLACE_EXISTING))
      current.push_back (cur);
  }

  // The previous one becomes the cover
  if (! MoveFileExW (previous.c_str ( ), (assetDir + L"cover" + ext).c_str ( ), MOVEFILE_REPLACE_EXISTING))
  {
    PLOG_ERROR << "Could not restore the previous cover: " << previous;

    for (auto& cur : current)
      MoveFileExW ((assetDir + L"cover" + cur + L".swap").c_str ( ), (assetDir + L"cover" + cur).c_str ( ), MOVEFILE_REPLACE_EXISTING);

    return false;
  }

  // ... and the one it replaced becomes the previous one, so restoring again brings it back
  for (auto& cur : current)
    MoveFileExW ((assetDir + L"cover" + cur + L".swap").c_str ( ), (assetDir + L"previous-cover" + cur).c_str ( ), MOVEFILE_REPLACE_EXISTING);

  PLOG_INFO << "Restored the previous cover: " << previous;

  return true;
}

bool
SaveGameCover (app_record_s* pApp, std::wstring_view path, bool notify)
{
  static SKIF_CommonPathsCache& _path_cache = SKIF_CommonPathsCache::GetInstance ( );

  if (path.empty())
    return false;

  std::error_code ec;
  const std::filesystem::path fsPath (path.data());
  std::wstring targetPath = L"";
  std::wstring ext        = SKIF_Util_ToLowerW (fsPath.extension().wstring());
  bool         isURL      = PathIsURL (path.data());
  bool isImage = false;

  if (! isURL)
  {
    // For local files, check if they do. in fact, exist and are local files
    if (! std::filesystem::is_regular_file (fsPath, ec))
      return false;

    // Identify file type by reading the file signature
    static const auto types =
    {
      FileSignature { L"image/jpeg",                L".jpg",  { 0xFF, 0xD8, 0x00, 0x00 },   // JPEG (SOI; Start of Image)
                                                              { 0xFF, 0xFF, 0x00, 0x00 } }, // JPEG App Markers are masked as they can be all over the place (e.g. 0xFF 0xD8 0xFF 0xED)
      FileSignature { L"image/png",                 L".png",  { 0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A } },
      FileSignature { L"image/webp",                L".webp", { 0x52, 0x49, 0x46, 0x46, 0x00, 0x00, 0x00, 0x00, 0x57, 0x45, 0x42, 0x50 },     // 52 49 46 46 ?? ?? ?? ?? 57 45 42 50
                                                              { 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF } }, // mask
      FileSignature { L"image/gif",                 L".gif",  { 0x47, 0x49, 0x46, 0x38 } }, // GIF8 (GIF87a, GIF89a)
      FileSignature { L"image/bmp",                 L".bmp",  { 0x42, 0x4D } },
      FileSignature { L"image/vnd.adobe.photoshop", L".psd",  { 0x38, 0x42, 0x50, 0x53 } }
    };

    static size_t
        maxLength  = 0;
    if (maxLength == 0)
    {
      for (auto& type : types)
        if (type.signature.size() > maxLength)
          maxLength = type.signature.size();
    }

    std::ifstream file(fsPath, std::ios::binary);

    if (file)
    {
      std::vector<char> buffer (maxLength);
      file.read (buffer.data(), maxLength);
      file.close();

      for (auto& type : types)
      {
        if (SKIF_Util_HasFileSignature (buffer, type))
        {
          PLOG_INFO << "Detected an " << type.mime_type << " image";

          isImage   = true;

          // The saved file gets its extension from the image itself (see SKIF_Lib_GetCoverExtension)
          break;
        }
      }

      PLOG_ERROR_IF(! isImage) << "Unknown file type!";
    }

    else
      PLOG_ERROR << "Failed to open file!";
  }

  // Unsupported file format
  if (! isImage && ! isURL)
    return false;

  targetPath = pApp->GetAssetDirectory ( );

  if (targetPath == L"")
  {
    PLOG_ERROR << "Could not resolve target path?!";
    return false;
  }

  struct thread_s {
    std::wstring source        = L"";
    std::wstring destination   = L"";
    std::wstring ext_original  = L"";
    bool         is_url        = false;
    bool         notify        = false; // A notification once it is saved (it always shows one if it fails)
    uint32_t     appid         = 0;
    int          store         = 0;
  };

  thread_s* data = new thread_s;

  data->source        = path;
  data->destination   = targetPath;
  data->ext_original  = ext;
  data->is_url        = isURL;
  data->notify        = notify;
  data->appid         = pApp->id;
  data->store         = (int)pApp->store;

  HANDLE hWorkerThread = (HANDLE)
  _beginthreadex (nullptr, 0x0, [](void* var) -> unsigned
  {
    SKIF_Util_SetThreadDescription (GetCurrentThread (), L"SKIF_UpdateCoverWorker");

    // Is this combo really appropriate for this thread?
    SKIF_Util_SetThreadPowerThrottling (GetCurrentThread (), 1); // Enable EcoQoS for this thread
    SetThreadPriority (GetCurrentThread (), THREAD_MODE_BACKGROUND_BEGIN);

    PLOG_VERBOSE << "SKIF_UpdateCoverWorker thread started!";

    thread_s* _data = static_cast<thread_s*>(var);

    CoInitializeEx (nullptr, 0x0);

    PLOG_INFO  << "Updating game cover asynchronously...";

    std::error_code ec;
    // Create any missing directories
    if (! std::filesystem::exists (            _data->destination, ec))
          std::filesystem::create_directories (_data->destination, ec);

    _data->destination += L"cover";

    // We store the new file in .tmp first
    std::wstring tmpPath = _data->destination + L".tmp";

    bool success = false;
    bool backup  = false;

    if (_data->source == (_data->destination + _data->ext_original))
    {
      PLOG_WARNING << "Source image and destination image is the same!";
    }

    else
    {
      // Backup any existing copies (all of them: SKIF prefers .png over .jpg over .gif over .webp, so none may be left behind)
      for (const wchar_t* ext_old : { L".jpg", L".png", L".gif", L".webp" })
        if (MoveFileEx((_data->destination + ext_old).c_str(), (_data->destination + ext_old + L".old").c_str(), MOVEFILE_REPLACE_EXISTING))
          backup = true;

      // This both downloads a new image from the internet as well as copies a local file to the destination
      // BMP files are downloaded to .tmp, while all others are downloaded to their intended path
      success = (_data->is_url) ? SKIF_Util_GetWebResource (_data->source,         tmpPath)
                                :                 CopyFile (_data->source.c_str(), tmpPath.c_str(), false);

      // If the file was copied successfully, we also need to ensure it's not marked as read-only
      if (success)
        SetFileAttributes (tmpPath.c_str(),
                GetFileAttributes (tmpPath.c_str()) & ~FILE_ATTRIBUTE_READONLY);

      else
      {
        PLOG_ERROR << "Could not save the source image to the destination path!";
        PLOG_ERROR << "Source:      " << _data->source;
        PLOG_ERROR << "Destination: " << tmpPath;
      }
    }

    DirectX::TexMetadata  meta = { };
    DirectX::ScratchImage  img = { };

    // Try and load the image
    if (success)
    {
      success = FastTextureLoading (tmpPath, meta, img);

      if (! success)
      {
        PLOG_ERROR << "The saved image could not be loaded! It is either corrupt or in an unsupported format.";
        PLOG_ERROR << "Source: " << _data->source;
      }
    }

    // Swap it in
    if (success)
    {
      // SKIF only looks for cover.png, cover.jpg, cover.gif and cover.webp, so JPEG, PNG (APNG too), GIF and animated WebP
      //   images are kept as they are, while anything else (still WebP, BMP, PSD, ...) is converted to PNG. This goes by
      //     the file's signature, so it also covers URLs and files with a misleading file extension.
      const std::wstring ext_saved =
        SKIF_Lib_GetCoverExtension (tmpPath);

      if (ext_saved.empty ( ))
      {
        PLOG_DEBUG << "Converting the image to PNG...";
        success =
          SUCCEEDED (
              DirectX::SaveToWICFile (
                img.GetImages(),
                img.GetImageCount(),
                DirectX::WIC_FLAGS_FORCE_SRGB,
                GetWICCodec (DirectX::WIC_CODEC_PNG),
                (_data->destination + L".png").c_str()
              )
          );
      }

      else
      {
        PLOG_DEBUG << "Swapping in the new file...";
        success =
          MoveFileEx((_data->destination + L".tmp").c_str(), (_data->destination + ext_saved).c_str(), MOVEFILE_REPLACE_EXISTING);
      }
    }

    // If everything checks out, the cover it replaced is kept as the previous cover (Restore previous cover, in the cover
    //   menu), in place of the one kept before. Without one (there was no custom cover), the one kept before goes too, as
    //     restoring it would not lead back to what was shown before (the store's cover; Reset does that).
    if (success)
    {
      const std::wstring assetDir = _data->destination.substr (0, _data->destination.size ( ) - 5); // Without "cover"

      _DeletePreviousCover (assetDir);

      for (const wchar_t* ext : s_coverExts)
        MoveFileExW ((_data->destination + ext + L".old").c_str ( ), (assetDir + L"previous-cover" + ext).c_str ( ), MOVEFILE_REPLACE_EXISTING);
    }

    // If something failed, restore the backups
    else if (backup)
    {
      PLOG_INFO << "Restoring the original cover...";
      MoveFile((_data->destination + L".jpg.old").c_str(), (_data->destination + L".jpg").c_str());
      MoveFile((_data->destination + L".png.old").c_str(), (_data->destination + L".png").c_str());
      MoveFile((_data->destination + L".gif.old").c_str(), (_data->destination + L".gif").c_str());
      MoveFile((_data->destination + L".webp.old").c_str(), (_data->destination + L".webp").c_str());
    }

    // Delete the temporary file after we are done with it
    DeleteFile(tmpPath.c_str());

    PLOG_ERROR_IF(! success) << "Failed to process the new cover image!";

    // Force a refresh when the cover has been swapped in, and a notification of how it went (WM_SKIF_REFRESHCOVER)
    PostMessage (SKIF_Notify_hWnd, WM_SKIF_REFRESHCOVER, _data->appid, _data->store | ((_data->notify) ? SKIF_RefreshCover_Notify  : 0)
                                                                                    | ((success)       ? SKIF_RefreshCover_Success : 0));

    PLOG_INFO  << "Finished updating game cover asynchronously...";

    // Free up the memory we allocated
    delete _data;

    PLOG_VERBOSE << "SKIF_UpdateCoverWorker thread stopped!";

    SetThreadPriority (GetCurrentThread (), THREAD_MODE_BACKGROUND_END);

    return 0;
  }, data, 0x0, nullptr);

  bool threadCreated = (hWorkerThread != NULL);

  if (threadCreated) // We don't care about how it goes so the handle is unneeded
    CloseHandle (hWorkerThread);
  else // Someting went wrong during thread creation, so free up the memory we allocated earlier
    delete data;

  return threadCreated;
}

#pragma endregion
