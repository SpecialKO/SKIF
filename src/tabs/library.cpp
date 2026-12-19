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

#include <tabs/library.h>

#include <wmsdk.h>
#include <filesystem>
#include <ctime>
#include <SKIF.h>
#include <utility/utility.h>
#include <utility/skif_imgui.h>
#include <ImGuiNotify.hpp>

#include <utility/injection.h>

#include "DirectXTex/DirectXTex.h"

#include <fonts/fa_621.h>
#include <fonts/fa_621b.h>

#include <stores/GOG/gog_library.h>
#include <stores/epic/epic_library.h>
#include <stores/EA/ea_library.h>
#include <stores/itch/itch_library.h>
#include <stores/Ubisoft/ubisoft_library.h>
#include <stores/Xbox/xbox_library.h>
#include <stores/SKIF/custom_library.h>

#include <cwctype>
#include <regex>
#include <iostream>
#include <locale>
#include <codecvt>
#include <fstream>
#include <filesystem>
#include <string>
#include <sstream>
#include <future>
#include <thread>
#include <chrono>
#include <concurrent_queue.h>
#include <utility/fsutil.h>
#include <atlimage.h>
#include <TlHelp32.h>
#include <shared_mutex>

#include <utility/registry.h>
#include <utility/hotkeys.h>
#include <utility/updater.h>
#include <tabs/ini_editor.h>
#include <stores/Steam/steam_library.h>
#include <utility/artwork.h>
#include "library/library_ui.h" // Shared with the other library/*.cpp files

// Last, as it defines short macros such as _ ( )
#include <utility/l10n.h>

bool                   SKIF_STEAM_OWNER  = false;
std::atomic<bool>      modDownloading    = false;
std::atomic<bool>      modInstalling     = false;
std::atomic<bool>      gameWorkerRunning = false;
std::atomic<uint32_t>  modAppId          = 0;
bool                   PopulatedGames    = false;

// Filter field
char                   charFilter    [MAX_PATH + 2] = { };
char                   charFilterTmp [MAX_PATH + 2] = { };
bool                   bFilterActive     = false;

// Recent searches (the 5 latest, stored in the registry), shown below the filter field while it is selected
static void
SKIF_Lib_SaveFilterHistory (const std::vector <std::wstring>& entries)
{
  SKIF_RegistrySettings::GetInstance ( ).regKVLibraryFilterHistory.putDataMultiSZ (entries);
}

bool                   bCategoryMgnt     = false;
bool                   sort_changed      = false;

app_record_s::launch_config_s*
                       launchConfig      = nullptr; // Used to launch games. Defaults to the game's default launch config (GetDefaultLaunchConfig).
bool                   launchGame        = false;   // Respects Instant Play preference
bool                   launchViaPlatform = false;   // Explicitly through the platform client (Play with > platform): ignores the Instant Play setting
bool                   launchInstant     = false;
bool                   launchWithoutSK   = false;


// Support up to 16 running games at once, lol

struct SKIF_Lib_GameWorkerThread_s {
  std::unique_ptr <app_record_s>
                        app        = nullptr; // Copy of the record being refreshed (same record type)
  app_record_s*         target     = nullptr; // The record being refreshed; null once a library swap replaced it
  std::set<std::string> apptickets = std::set<std::string>( );
  HANDLE                hWorker    = NULL;
  bool                  free       = true;
  int                   cpu_pre    = -1;
  long long             cpu_cached_pre = 0; // skif.cpu_cached when the worker was started
  uint32_t              iteration  =  0; // The library iteration the worker was started on
};

#define MAX_GAMEWORKER 3
SKIF_Lib_GameWorkerThread_s aGameWorkers[MAX_GAMEWORKER] = { };

// Increased every time a new library is swapped in, so results of workers started before that can be discarded
static uint32_t uiLibraryIteration = 0;




const float fTintMin     = 0.75f;
      float fTint        = 1.0f;
      float fAlphaList   = 0.0f;

library_fade_in_s fadeLoadingList;  // library_ui.h
library_fade_in_s fadeLoadingCover; // library_ui.h

float
LibraryFadeIn (library_fade_in_s& fade)
{
  static SKIF_RegistrySettings& _registry = SKIF_RegistrySettings::GetInstance ( );

  const int frame = ImGui::GetFrameCount ( );

  // Not shown the frame before: start over
  if (fade.lastFrame != frame && fade.lastFrame != frame - 1)
    fade.alpha = 0.0f;

  fade.lastFrame = frame;

  return (_registry.bFadeCovers) ? fade.alpha : 1.0f;
}

PopupState GameMenu            = PopupState_Closed;
bool       GameMenuOpenUpwards   = false;
ImVec2     GameMenuUpwardsAnchor = ImVec2 (0.0f, 0.0f);
PopupState EmptySpaceMenu      = PopupState_Closed;
PopupState CoverMenu           = PopupState_Closed;
PopupState IconMenu            = PopupState_Closed;
PopupState ServiceMenu         = PopupState_Closed;
PopupState CategoryMenu        = PopupState_Closed;

PopupState AddGamePopup        = PopupState_Closed;
PopupState RemoveGamePopup     = PopupState_Closed;
PopupState ModifyGamePopup     = PopupState_Closed;
PopupState PopupCategoryModify = PopupState_Closed;
PopupState KeyboardHint        = PopupState_Closed;

change_category_s static_category; // library_ui.h

std::wstring dragDroppedFilePath = L"";
POINT        dragDroppedPoint    = { }; // Where it was dropped (screen coordinates; droptarget.hpp)
bool         dragOverActive      = false; // Something is dragged over SKIF (droptarget.hpp) ...
bool         dragOverImage       = false; //   ... that may be an image (not e.g. a game to add) ...
POINT        dragOverPoint       = { };   //   ... here (screen coordinates): the game it would change the cover of is highlighted

// Where the drop targets for images were drawn in the latest frame (the visible part of each): the grid's tiles, the list's
//   rows, the cover panel (RegisterCoverDropTarget). Drawn before drops are handled (SKIF_UI_Tab_DrawLibrary).
struct cover_drop_target_s {
  ImVec2    min;
  ImVec2    max;
  app_key_s game;
};

static std::vector <cover_drop_target_s> s_dropTargets;
static int                               s_dropTargetsFrame = -1;

bool
RegisterCoverDropTarget (ImVec2 min, ImVec2 max, app_key_s game)
{
  // A new frame: those of the previous one are gone
  if (const int frame = ImGui::GetFrameCount ( ); s_dropTargetsFrame != frame)
  {
    s_dropTargets.clear ( );
    s_dropTargetsFrame = frame;
  }

  // Only its visible part: within the window it is drawn in (which may scroll, e.g. the list)
  ImDrawList*  draw_list = ImGui::GetWindowDrawList ( );
  const ImVec2 clipMin   = draw_list->GetClipRectMin ( ),
               clipMax   = draw_list->GetClipRectMax ( );

  min = ImVec2 (std::max (min.x, clipMin.x), std::max (min.y, clipMin.y));
  max = ImVec2 (std::min (max.x, clipMax.x), std::min (max.y, clipMax.y));

  if (min.x >= max.x || min.y >= max.y)
    return false;

  s_dropTargets.push_back ({ min, max, game });

  const ImVec2 drag = ImVec2 (static_cast <float> (dragOverPoint.x), static_cast <float> (dragOverPoint.y));

  return (dragOverActive && dragOverImage &&
          drag.x >= min.x && drag.x < max.x &&
          drag.y >= min.y && drag.y < max.y);
}

bool
GetCoverDropTargetAt (ImVec2 pos, app_key_s& game)
{
  if (s_dropTargetsFrame < ImGui::GetFrameCount ( ) - 1)
    return false;

  for (auto& target : s_dropTargets)
  {
    if (pos.x >= target.min.x && pos.x < target.max.x &&
        pos.y >= target.min.y && pos.y < target.max.y)
    {
      game = target.game;
      return true;
    }
  }

  return false;
}

// While an image is dragged near the top or bottom edge of the current window, it scrolls toward that edge: faster the closer
//   the image is to it. ImGui gets no mouse input during a drag, so this goes by where the drop target says it is.
void
ScrollForCoverDrag (void)
{
  extern bool coverFadeActive; // Keeps the frames coming (SKIF.cpp)

  if (! dragOverActive || ! dragOverImage)
    return;

  const ImRect rect = ImGui::GetCurrentWindowRead ( )->InnerRect;
  const ImVec2 drag = ImVec2 (static_cast <float> (dragOverPoint.x), static_cast <float> (dragOverPoint.y));

  if (! rect.Contains (drag))
    return;

  // The edge zones: up to a quarter of the window each
  const float zone      = std::min (ImFloor (48.0f * SKIF_ImGui_GlobalDPIScale), rect.GetHeight ( ) * 0.25f);
  const float maxSpeed  = 1200.0f * SKIF_ImGui_GlobalDPIScale; // Pixels a second, at the edge
  float       direction = 0.0f;

  if      (drag.y < rect.Min.y + zone)
    direction = -(1.0f - (drag.y - rect.Min.y) / zone);
  else if (drag.y > rect.Max.y - zone)
    direction =  (1.0f - (rect.Max.y - drag.y) / zone);

  if (direction == 0.0f || zone <= 0.0f)
    return;

  // At least a fifth of the speed as soon as it is in a zone
  const float speed  = maxSpeed * std::max (0.2f, std::abs (direction));
  const float dt     = std::clamp (ImGui::GetIO ( ).DeltaTime, 0.0f, 0.05f); // Not a jump after SKIF slept
  const float scroll = std::clamp (ImGui::GetScrollY ( ) + ((direction < 0.0f) ? -speed : speed) * dt, 0.0f, ImGui::GetScrollMaxY ( ));

  if (scroll != ImGui::GetScrollY ( ))
  {
    ImGui::SetScrollY (scroll);
    coverFadeActive = true; // The drop target only wakes SKIF when the image moves
  }
}

// Lightened, in a thick accent border just inside its edge
void
DrawCoverDropHighlight (ImDrawList* draw_list, ImVec2 min, ImVec2 max, float rounding)
{
  const float  border = std::max (3.0f, ImFloor (3.0f * SKIF_ImGui_GlobalDPIScale));
  const ImVec2 half   = ImVec2 (border * 0.5f, border * 0.5f);

  draw_list->AddRectFilled (min, max, IM_COL32 (255, 255, 255, 50), rounding);
  draw_list->AddRect       (min + half, max - half, ImGui::GetColorU32 (ImGuiCol_SKIF_Info), rounding, border, ImDrawFlags_None);
}
std::wstring dragDroppedFilePathGame = L"";

extern ImVec2          SKIF_vecServiceMode;
extern ImVec2          SKIF_vecHorizonMode;
extern std::string     SKIF_StatusBarHelp;
extern std::string     SKIF_StatusBarText;
extern DWORD           invalidatedDevice;
extern bool            GOGGalaxy_Installed;
extern std::wstring    GOGGalaxy_Path;
extern concurrency::concurrent_queue <IUnknown *> SKIF_ResourcesToFree;

// DPI-aware
float tab_scrollbar_width; // Holds the width of the vertical (Y) tab scrollbar (if present)
float lib_column2_width;   // Holds the width of column2 (list + details)

terminate_process_s static_proc; // library_ui.h


// External declaration
extern void SKIF_Shell_AddJumpList (std::wstring name, std::wstring path, std::wstring parameters, std::wstring directory, std::wstring icon_path, bool bService);

// Functions / Structs

std::string
GetEffectiveCategory (const app_record_s* app)
{
  return app->IsFavorite ( )
         ?   "Favorites"
         : (! app->skif.category.empty())
         ?    app->skif.category
         :   "Games";
}

bool
SKIF_Lib_CategoryExists (const std::string& name)
{
  static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( );

  return (std::find_if (_registry.vecCategories.begin ( ), _registry.vecCategories.end ( ),
                         [&](const SKIF_RegistrySettings::category_s& category) { return category.name == name; }) != _registry.vecCategories.end ( ));
}

// Adds a category to the library (sorted) and saves the list in the registry. Shared by the Category menu and Properties.
bool
SKIF_Lib_AddCategory (const std::string& name)
{
  static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( );

  if (name.empty ( ) || SKIF_Lib_CategoryExists (name))
    return false;

  // Add the new category
  _registry.vecCategories.push_back (SKIF_RegistrySettings::category_s { name, false });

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

  return true;
}

#pragma region MultiSelection

PopupState MultiSelectMenu = PopupState_Closed; // library_ui.h

// The games of the multi-selection (a few hundred at most: looked up linearly), and the game a Shift + click selects from
static std::vector <app_key_s> s_multiSelection;
static app_key_s               s_multiAnchor;

bool
SKIF_Lib_IsMultiSelectActive (void)
{
  return ! s_multiSelection.empty ( );
}

bool
SKIF_Lib_IsMultiSelected (const app_key_s& game)
{
  return std::find (s_multiSelection.begin ( ), s_multiSelection.end ( ), game) != s_multiSelection.end ( );
}

void
SKIF_Lib_ClearMultiSelection (void)
{
  s_multiSelection.clear ( );
}

bool
SKIF_Lib_IsMultiSelectModifierDown (void)
{
  const ImGuiIO& io = ImGui::GetIO ( );

  return (io.KeyCtrl || io.KeyShift);
}

std::vector <app_record_s*>
SKIF_Lib_GetMultiSelectedApps (void)
{
  static SKIF_GamingCollection& _games = SKIF_GamingCollection::Get ( );

  std::vector <app_record_s*> apps;

  if (s_multiSelection.empty ( ))
    return apps;

  for (auto& app : _games.GetApps ( ))
    if (app.second->id != 0 && ! app.second->filtered && SKIF_Lib_IsMultiSelected (app.second->GetKey ( ))) // Not those hidden by the filter
      apps.push_back (app.second.get ( ));

  return apps;
}

// Whether a game can be part of the multi-selection, and is shown (not filtered out, nor in a collapsed category)
static bool
SKIF_Lib_IsMultiSelectable (const app_record_s* rec)
{
  static SKIF_RegistrySettings& _registry = SKIF_RegistrySettings::GetInstance ( );

  if (rec == nullptr || rec->id == 0 || rec->filtered || rec->IsSpecialK ( ))
    return false;

  const std::string category = GetEffectiveCategory (rec);

  auto it = std::find_if (_registry.vecCategories.begin ( ), _registry.vecCategories.end ( ),
                          [&](const SKIF_RegistrySettings::category_s& cat) { return cat.name == category; });

  return (it == _registry.vecCategories.end ( ) || it->expanded);
}

bool
SKIF_Lib_HandleMultiSelectClick (app_record_s* rec)
{
  static SKIF_GamingCollection& _games    = SKIF_GamingCollection::Get ( );
  static library_selection_s&   selection = GetLibraryTab ( ).selection;

  const ImGuiIO&  io  = ImGui::GetIO ( );
  const app_key_s key = rec->GetKey ( );

  // A plain click, or one on Special K (never part of it): a regular selection
  if (! SKIF_Lib_IsMultiSelectModifierDown ( ) || ! SKIF_Lib_IsMultiSelectable (rec))
  {
    s_multiSelection.clear ( );
    s_multiAnchor = key;
    return false;
  }

  // Shift (+ Ctrl: added to it): the games shown from the last clicked game to this one
  if (io.KeyShift)
  {
    app_key_s anchor = s_multiAnchor;

    if (anchor == app_key_s { })
      anchor = selection.game;

    if (! io.KeyCtrl)
      s_multiSelection.clear ( );

    int idxAnchor = -1, idxClicked = -1, idx = 0;
    std::vector <app_key_s> shown;

    for (auto& app : _games.GetApps ( ))
    {
      if (! SKIF_Lib_IsMultiSelectable (app.second.get ( )))
        continue;

      const app_key_s appKey = app.second->GetKey ( );

      if (appKey == anchor) idxAnchor  = idx;
      if (appKey == key)    idxClicked = idx;

      shown.push_back (appKey);
      idx++;
    }

    if (idxAnchor < 0)
      idxAnchor = idxClicked;

    if (idxClicked >= 0)
    {
      for (int i = std::min (idxAnchor, idxClicked); i <= std::max (idxAnchor, idxClicked); i++)
        if (! SKIF_Lib_IsMultiSelected (shown [i]))
          s_multiSelection.push_back (shown [i]);
    }

    // The anchor stays, so the range can be changed with another Shift + click
    return false;
  }

  // Ctrl: toggles the game. The first time, the selected game becomes part of it as well
  if (s_multiSelection.empty ( ) && selection.game != key)
  {
    for (auto& app : _games.GetApps ( ))
    {
      if (app.second->GetKey ( ) == selection.game)
      {
        if (SKIF_Lib_IsMultiSelectable (app.second.get ( )))
          s_multiSelection.push_back (selection.game);
        break;
      }
    }
  }

  s_multiAnchor = key;

  auto it = std::find (s_multiSelection.begin ( ), s_multiSelection.end ( ), key);

  if (it != s_multiSelection.end ( ))
  {
    s_multiSelection.erase (it);
    return true; // Keep the selected game
  }

  s_multiSelection.push_back (key);
  return false;
}

bool
SKIF_Lib_HandleMultiSelectRightClick (app_record_s* rec)
{
  if (s_multiSelection.empty ( ))
    return false;

  if (SKIF_Lib_IsMultiSelected (rec->GetKey ( )) && SKIF_Lib_GetMultiSelectedApps ( ).size ( ) >= 2)
  {
    if (MultiSelectMenu == PopupState_Closed)
      MultiSelectMenu = PopupState_Open;

    return true;
  }

  // Another game: its own menu, as a plain click selects it
  s_multiSelection.clear ( );
  s_multiAnchor = rec->GetKey ( );

  return false;
}

#pragma endregion

// This is shared between the Icon menu and the Filter menu
void
ShowLargeIconToggle (void)
{
  static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( );

  bool* pActiveBool = (_registry._TouchDevice) ? &_registry._TouchDevice : &_registry.bUILargeIcons;

  if (_registry._TouchDevice)
  {
    SKIF_ImGui_PushDisableState ( );
  }

  if (SKIF_ImGui_MenuItemEx2 (L_("Large icons"), ICON_FA_ICONS, ImColor(255, 207, 72), spaces, pActiveBool))
    _registry.regKVUILargeIcons.putData (_registry.bUILargeIcons);

  if (_registry._TouchDevice)
  {
    SKIF_ImGui_PopDisableState  ( );
    SKIF_ImGui_SetHoverTip      (_("Currently enforced by touch input mode."), false, true);
  }
}

bool
IsLibraryGridView (void)
{
  static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( );

  return (_registry.iLibraryView == 1);
}

// The view options of the Filter menu (the empty space menu): Cover view / Grid view, Show titles, Show platform and Cover size (grid view), then
//   Show icons and Large icons (the list, shown in both views)
void
ShowLibraryViewToggles (void)
{
  static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( );

  // The view: a choice of two (as the onboarding popup of the tab; library_popups.cpp), the current one checked
  auto SetView = [&](int view)
  {
    _registry.iLibraryView       = view;
    _registry.bLibraryViewChosen = true;
    _registry.regKVLibraryView      .putData (_registry.iLibraryView);
    _registry.regKVLibraryViewChosen.putData (_registry.bLibraryViewChosen);
  };

  bool coverView = ! IsLibraryGridView ( );
  bool gridView  =   IsLibraryGridView ( );

  // Clicking the checked one keeps it (the menu item would otherwise uncheck it)
  if (SKIF_ImGui_MenuItemEx2 (L_("Cover view"), ICON_FA_IMAGE,             ImColor(255, 207, 72), spaces, &coverView))
    SetView (0);

  if (SKIF_ImGui_MenuItemEx2 (L_("Grid view"),  ICON_FA_TABLE_CELLS_LARGE, ImColor(255, 207, 72), spaces, &gridView))
    SetView (1);

  gridView = IsLibraryGridView ( );

  ImGui::Separator ( );

  if (gridView)
  {
    if (SKIF_ImGui_MenuItemEx2 (L_("Show titles"), ICON_FA_HEADING, ImColor(255, 207, 72), spaces, &_registry.bLibraryGridTitles))
      _registry.regKVLibraryGridTitles.putData (_registry.bLibraryGridTitles);

    // The store's logo (or name) in a corner of each cover
    if (SKIF_ImGui_MenuItemEx2 (L_("Show platform"), ICON_FA_STORE, ImColor(255, 207, 72), spaces, &_registry.bLibraryGridPlatform))
      _registry.regKVLibraryGridPlatform.putData (_registry.bLibraryGridPlatform);

    // The size of the covers: the grid follows while dragging, and the registry is written once released
    // TRANSLATORS: {0} is the width of the covers in the library's grid view (in pixels at 100% scale)
    const std::string sizeFormat = SKIF_L10n_PrintfFormat (_("Cover size: {0}"), "%d");

    ImGui::SetNextItemWidth (ImMax (ImGui::GetContentRegionAvail ( ).x, ImFloor (180.0f * SKIF_ImGui_GlobalDPIScale)));
    ImGui::SliderInt        ("###LibraryGridSize", &_registry.iLibraryGridSize, 80, 480, sizeFormat.c_str ( ), ImGuiSliderFlags_AlwaysClamp);

    if (ImGui::IsItemDeactivatedAfterEdit ( ))
      _registry.regKVLibraryGridSize.putData (_registry.iLibraryGridSize);

    // The grid options apart from the list's below
    ImGui::Separator ( );
  }

  // The list is shown in both views
  if (SKIF_ImGui_MenuItemEx2 (L_("Show icons"), ICON_FA_ICONS, ImColor(255, 207, 72), spaces, &_registry.bLibraryShowIcons))
    _registry.regKVLibraryShowIcons.putData (_registry.bLibraryShowIcons);

  // Large icons only matter while the icons are shown
  if (! _registry.bLibraryShowIcons)
    SKIF_ImGui_PushDisableState ( );

  ShowLargeIconToggle ( );

  if (! _registry.bLibraryShowIcons)
    SKIF_ImGui_PopDisableState  ( );
}



#pragma region Trie Keyboard Hint Search

library_search_selection_s search_selection; // library_ui.h

Trie labelsFiltered;

// Whether the search filter hides a game
static bool
IsFilteredOut (const app_entry_t& app)
{
  return (charFilter[0] != '\0' &&
          SKIF_Util_StrStrI (app.first.c_str ( ),                 charFilter) == NULL && // Name
          SKIF_Util_StrStrI (app.second->names.alias.c_str ( ),   charFilter) == NULL && // Alias
          SKIF_Util_StrStrI (app.second->skif.category.c_str ( ), charFilter) == NULL);  // Category
}

static void
SearchAppsList (void)
{
  // A category name is being typed: set each frame its field is active (the Category menus), so it is reset here
  const bool categoryMgnt = bCategoryMgnt;
  bCategoryMgnt = false;

  if (bFilterActive || categoryMgnt)
    return;

  static auto
    constexpr _text_chars =
      { 'A','B','C','D','E','F','G','H',
        'I','J','K','L','M','N','O','P',
        'Q','R','S','T','U','V','W','X',
        'Y','Z','0','1','2','3','4','5',
        '6','7','8','9',' ','-','.' }; // ':', // ???

  static char test_ [1024] = {      };
  char        out   [2]    = { 0, 0 };
  bool        bText        = false;

  const  DWORD dwTimeout    = 850UL; // 425UL
  static DWORD dwLastUpdate = MAXDWORD;

  struct {
    std::string text          = "";
    app_record_s::Store store = app_record_s::Store::Unspecified;
    uint32_t    app_id        = 0;
    std::string category      = "";
    size_t      pos           = 0;
    size_t      len           = 0;
  } static result;

  static SKIF_GamingCollection& _games =
         SKIF_GamingCollection::Get ( );

  // We need to select any match and clear variables before we do a search,
  //   as otherwise SKIF's conditional rendering can cause a search query
  //     to not end within the properly allocated time frame
  if (                           dwLastUpdate != MAXDWORD &&
      SKIF_Util_timeGetTime () - dwLastUpdate >
                                 dwTimeout )
  {
    // If we have a result, select it
    if (result.app_id != 0)
    {
      search_selection.game     = { result.store, result.app_id };
      search_selection.category = result.category;
    }

    // Clear any temp data
    result       = { };      // Found match
    *test_       = '\0';     // Search query
    dwLastUpdate = MAXDWORD; // Timer
  }

  // Check input
  for ( auto c : _text_chars )
  {
    if (ImGui::GetKeyData (SKIF_ImGui_CharToImGuiKey (c))->DownDuration == 0.0f &&
        (c != ' ' || strlen (test_) > 0))
    {
      out [0] = c;
      StrCatA (test_, out);
      bText   = true;
    }
  }

  // Do search
  if (bText)
  {
    dwLastUpdate = SKIF_Util_timeGetTime ();

    Trie* searchLabels = (charFilter[0] != '\0') ? &labelsFiltered : &SKIF_GamingCollection::Get ( ).GetLabels ( );

    // Acquire lock before iterating the global apps list
    std::scoped_lock app_lock (_games.GetMutex());

    bool found = false;

    // Prioritize trie search first
    const bool inTrie = searchLabels->search (test_);

    if (inTrie)
    {
      for (const auto& app : _games.GetApps())
      {
        // Skip invalid/hidden and filtered ones
        if (app.second->id == 0 || app.second->filtered)
          continue;

        if (app.second->names.all_upper_alnum.find (test_) == 0)
        {
          result.text     = app.second->names.normal;
          result.store    = app.second->store;
          result.app_id   = app.second->id;
          result.category = GetEffectiveCategory (app.second.get ( ));
          result.pos      = app.second->names.pre_stripped;
          result.len      = strlen (test_);

          // Handle cases where articles are ignored

          // Add one to the length if the regular all_upper cannot find a match
          // as this indicates a stripped character in the found pattern
          if (app.second->names.all_upper.find (test_) != 0)
            result.len++;

          found = true;

          break;
        }
      }
    }

    // Then the aliases
    if (! found)
    {
      for (const auto& app : _games.GetApps())
      {
        // Skip invalid/hidden and filtered ones
        if (app.second->id == 0 || app.second->filtered)
          continue;

        if (app.second->names.alias.find (test_) == 0)
        {
          // The alias is shown after the name
          result.text     = app.second->names.normal + " (" + app.second->names.alias + ")";
          result.store    = app.second->store;
          result.app_id   = app.second->id;
          result.category = GetEffectiveCategory (app.second.get ( ));
          result.pos      = app.second->names.normal.length ( ) + 2;
          result.len      = strlen (test_);

          found = true;

          break;
        }
      }
    }

    // Fall back to using free text search when the trie fails us
    if (! found && ! inTrie)
    {
      for (auto& app : _games.GetApps())
      {
        // Skip invalid/hidden and filtered ones
        if (app.second->id == 0 || app.second->filtered)
          continue;

        size_t
            pos  = app.second->names.all_upper.find (test_);
        if (pos != std::string::npos ) // == 0
        {
          result.text   = app.second->names.normal;
          result.store  = app.second->store;
          result.app_id = app.second->id;
          result.pos    = pos;
          result.len    = strlen (test_);

          break;
        }
      }
    }
  }

  if (! result.text.empty ())
  {
    size_t len =
        (result.len < result.text.length ( ))
      ? result.len : result.text.length ( );

    std::string preSearch  =  result.text.substr (         0,  result.pos),
                curSearch  =  result.text.substr (result.pos,  len),
                postSearch = (result.pos + len  < result.text.length ( ))
                            ?  result.text.substr (result.pos + len, std::string::npos)
                            :  "";

    KeyboardHint = PopupState_Open;

    // A transient hint while typing, so not blocking (SKIF_ImGui_IsAnyPopupOpen ( ))
    if (SKIF_ImGui_BeginPopup ("###KeyboardHint", nullptr, ImVec2(), ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar, false))
    {
      if (KeyboardHint == PopupState_Open)
      {
        // Set the popup as opened after it has appeared (fixes popup not opening from other tabs)
        ImGuiWindow* window = ImGui::FindWindowByName ("###KeyboardHint");
        if (window != nullptr && ! window->Appearing)
          KeyboardHint = PopupState_Opened;
      }

      if (! preSearch.empty ())
      {
        ImGui::TextDisabled ("%s", preSearch.c_str ());
        ImGui::SameLine     (0.0f, 0.0f);
      }

      ImGui::TextColored ( ImColor::HSV(0.0f, 0.0f, 0.75f), // ImColor(53, 255, 3)
                              "%s", curSearch.c_str ()
      );

      if (! postSearch.empty ())
      {
        ImGui::SameLine     (0.0f, 0.0f);
        ImGui::TextDisabled ("%s", postSearch.c_str ());
      }
    }

    else
      KeyboardHint = PopupState_Closed;

    SKIF_ImGui_EndPopup ( );
  }

  else
    KeyboardHint = PopupState_Closed;
}

#pragma endregion

// Clears the search filter
void
ClearCharFilter (void)
{
  static SKIF_GamingCollection& _games      = SKIF_GamingCollection::Get ( );

  strncpy (charFilter,    "\0", MAX_PATH);
  strncpy (charFilterTmp, "\0", MAX_PATH);

  for (auto& app : _games.GetApps())
    app.second->filtered = false;
}


// Library state shared with library/*.cpp (library_ui.h)
library_tab_s&
GetLibraryTab (void)
{
  static library_tab_s tab;
  return tab;
}

// Launching and custom covers:             library/library_launch.cpp
// Game context menus:                      library/library_menus.cpp
// Details panel and injection strategy:    library/library_details.cpp
// Games list:                              library/library_list.cpp
// Cover / icon / empty-space menus:        library/library_menus.cpp
// Popups:                                  library/library_popups.cpp
// Cover panel, Patreon panel:              library/library_cover.cpp



// The stores' change checks, run before the library is populated, and from then on whenever the library is shown. The first
//   call of each also sets the store up (its libraries, paths, wait objects): the library needs it before its first
//     population, also when it is populated without the library tab (a .skplugin opened without SKIF running).
//   True if a store's installed games changed. Main thread
bool
SKIF_Library_CheckStores (void)
{
  static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( );
  static SKIF_EpicCollection&   _epic       = SKIF_EpicCollection  ::GetInstance ( );

  bool changed = false;

  static DWORD time_preprocessing, time_current;

  SK_RunOnce (
    time_preprocessing = SKIF_Util_timeGetTime1();
    time_current = time_preprocessing;
  )

  // Sets up a wait object on UITab_Library
  if (SKIF_Steam_areLibrariesSignaled () && _registry.bLibrarySteam)
    changed = true;

  SK_RunOnce (
    PLOG_DEBUG << "[Library Pre-Processing] Steam took " << (SKIF_Util_timeGetTime1 ( ) - time_current) << " ms.";
    time_current = SKIF_Util_timeGetTime1 ( );
  )

  // Sets up a wait object on UITab_Library
  if (_epic.isSignaled ( ) && _registry.bLibraryEpic)
    changed = true;

  SK_RunOnce (
    PLOG_DEBUG << "[Library Pre-Processing] Epic took " << (SKIF_Util_timeGetTime1 ( ) - time_current) << " ms.";
    time_current = SKIF_Util_timeGetTime1 ( );
  )

  // Sets up a wait object on UITab_Library
  if (SKIF_GOG_hasInstalledGamesChanged ( ) && _registry.bLibraryGOG)
    changed = true;

  // Does not set up a wait object
  if (SKIF_GOG_hasGalaxySettingsChanged ( ) && _registry.bLibraryGOG)
    SKIF_GOG_UpdateGalaxyUserID ( );

  SK_RunOnce (
    PLOG_DEBUG << "[Library Pre-Processing] GOG took " << (SKIF_Util_timeGetTime1 ( ) - time_current) << " ms.";
    time_current = SKIF_Util_timeGetTime1 ( );
  )

  // Does not set up a wait object; checked only while enabled (it enumerates the Uninstall key when that changes)
  if (_registry.bLibraryEA && SKIF_EA_hasInstalledGamesChanged ( ))
    changed = true;

  SK_RunOnce (
    PLOG_DEBUG << "[Library Pre-Processing] EA took " << (SKIF_Util_timeGetTime1 ( ) - time_current) << " ms.";
    time_current = SKIF_Util_timeGetTime1 ( );
  )

  // Does not set up a wait object; checked only while enabled (it queries butler.db when the database files change)
  if (_registry.bLibraryitch && SKIF_itch_hasInstalledGamesChanged ( ))
    changed = true;

  SK_RunOnce (
    PLOG_DEBUG << "[Library Pre-Processing] itch took " << (SKIF_Util_timeGetTime1 ( ) - time_current) << " ms.";
    time_current = SKIF_Util_timeGetTime1 ( );
  )

  // Does not set up a wait object; checked only while enabled (it reads Launcher\Installs, and re-reads the
  //   configurations cache when that file changes)
  if (_registry.bLibraryUbisoft && SKIF_Ubisoft_hasInstalledGamesChanged ( ))
    changed = true;

  SK_RunOnce (
    PLOG_DEBUG << "[Library Pre-Processing] Ubisoft took " << (SKIF_Util_timeGetTime1 ( ) - time_current) << " ms.";
    time_current = SKIF_Util_timeGetTime1 ( );
  )

  time_current = SKIF_Util_timeGetTime1 ( );

  // Sets up a wait object on UITab_Library
  if (SKIF_Xbox_hasInstalledGamesChanged ( ) && _registry.bLibraryXbox)
    changed = true;

  SK_RunOnce (
    PLOG_DEBUG << "[Library Pre-Processing] Xbox took "          << (SKIF_Util_timeGetTime1 ( ) - time_current)       << " ms.";
    PLOG_DEBUG << "[Library Pre-Processing] Total process took " << (SKIF_Util_timeGetTime1 ( ) - time_preprocessing) << " ms.";
  )

  return changed;
}

void
SKIF_UI_Tab_DrawLibrary (void)
{
  static SKIF_CommonPathsCache& _path_cache = SKIF_CommonPathsCache::GetInstance ( );
  static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( );
  static SKIF_InjectionContext& _inject     = SKIF_InjectionContext::GetInstance ( );
  static SKIF_GamingCollection& _games      = SKIF_GamingCollection::Get ( );
  static SKIF_EpicCollection&   _epic       = SKIF_EpicCollection  ::GetInstance ( );
  static SKIF_LibraryArtwork&   _art        = SKIF_LibraryArtwork  ::Get ( ); // Cover + icon textures and workers

  // Recent searches in the filter field (see SKIF_Lib_SaveFilterHistory). Function-local so the registry settings
  //   are not touched during static initialization
  static SKIF_ImGui_FilterHistory libFilterHistory (&_registry.vecLibraryFilterHistory, SKIF_Lib_SaveFilterHistory);

  static int   activeGameWorkers     = 0; // max: 3
  static int   frameLibraryRefreshed = 0;

#pragma region Initialization

  if (_registry.bLibrarySteam)
  {
    // Set up the registry watch on the Steam ActiveProcess key and ActiveUser value
    SK_RunOnce (
      SKIF_Steam_HasActiveProcessChanged (nullptr, nullptr);
    )
  }

  auto& io =
    ImGui::GetIO ();

  DWORD       current_time = SKIF_Util_timeGetTime ( );
  static bool& update      = GetLibraryTab ( ).update;

  // Shared with the functions in library/*.cpp through GetLibraryTab ( ) (library_ui.h)
  static library_selection_s& selection    = GetLibraryTab ( ).selection;
  static library_selection_s& item_clicked = GetLibraryTab ( ).item_clicked;

  // Check if any monitored platforms have been signaled
  // !!! The signal checks must be before the platform checks,
  //       otherwise SKIF can end up with signaled objects that's never cleared !!!
  if (! ImGui::IsAnyMouseDown ( ) || ! SKIF_ImGui_IsFocused ( ))
  {
    if (SKIF_Library_CheckStores ( ))
      RepopulateGames = true;
  }

  // We cannot manipulate the apps array while the game worker thread is running, nor any active icon workers
  // A request made while the library is being populated waits until that one has been swapped in, as that one does not
  //   include the change (e.g. a platform toggled meanwhile) and would otherwise mark the library as populated
  if (RepopulateGames && _art.GetActiveIconWorkers ( ) == 0 && ! _games.IsPopulating ( )) // ! gameWorkerRunning.load()
  {
    PLOG_VERBOSE << "RepopulateGames && activeIconWorkers == 0";

    RepopulateGames = false;
    //gameWorkerRunning.store(true);

    PopulatedGames = false;
  }

  else if (RepopulateGames)
  {
    PLOG_VERBOSE << "RepopulateGames " << _art.GetActiveIconWorkers ( );
  }


  // Library population is owned by SKIF_GamingCollection; the UI only decides when to (re)populate
  //   and applies UI-side state (selection, filter, pinned counts) once new data has been swapped in.
  bool applyLibrary  = false; // The swapped in library changed: apply the UI-side state below
  bool firstLibrary  = false; // The first library of the session, as opposed to a refresh of the one shown
  bool keepSelection = false; // A refresh still has the selected game, so it stays selected
  bool earlyLibrary  = false; // Only the stores scanned first (SwapInEarlyGames): the full library follows

  if (! PopulatedGames && ! _games.IsPopulating ( ))
    _games.PopulateGames ( );

  // Swapping in frees the old records; a cover / icon worker still using one keeps it alive (FindShared).
  //   The session's first library may come in two steps: an early one with the stores scanned first (while another
  //     takes long), then the full one, which counts as a refresh of the early one (its records are kept).
  else if (! PopulatedGames && (_games.IsPopulateFinished ( ) || _games.IsEarlyLibraryReady ( )))
  {
    earlyLibrary = (! _games.IsPopulateFinished ( ));
    firstLibrary = (! _games.HasPopulatedOnce ( ));

    const app_record_s* pPrevSelected  = _games.Find (selection.game);
    bool                libraryChanged = true;

    if (earlyLibrary)
      _games.SwapInEarlyGames     (&libraryChanged);
    else
      _games.SwapInPopulatedGames (&libraryChanged);

    // Any game worker still running was started on the old library, so its results are outdated,
    //   unless the swap kept the record it was started for (SwapInPopulatedGames keeps unchanged records)
    uiLibraryIteration++;

    for (auto& worker : aGameWorkers)
    {
      if (! worker.free && worker.app != nullptr && _games.Find (worker.app->GetKey ( )) != worker.target)
        worker.target = nullptr;
    }

    frameLibraryRefreshed = ImGui::GetFrameCount ( );

    // Same games, same data, same order: every record was kept, so nothing shown changes
    if (! libraryChanged)
    {
      PopulatedGames = ! earlyLibrary;

      PLOG_VERBOSE << "Swapped in the new library data (unchanged)!";
    }

    else
    {
      applyLibrary  = true;

      // Unless the last selected game changed meanwhile (a custom game was added) and is in the library
      keepSelection = (! firstLibrary && _games.Find (selection.game) != nullptr &&
                        (GetLastSelectedGame ( ) == selection.game || _games.Find (GetLastSelectedGame ( )) == nullptr));

      // The selected game's record was replaced: load its details again
      if (keepSelection && _games.Find (selection.game) != pPrevSelected)
        update = true;
    }
  }

  // The record of the selected game was kept, but its store details could not be read before (Steam: appinfo.vdf was not
  //   available yet, or did not have the game as it was just added): the refresh may have read newer ones
  if (frameLibraryRefreshed == ImGui::GetFrameCount ( ) && ! earlyLibrary)
  {
    const app_record_s* pSelected = _games.Find (selection.game);

    if (pSelected != nullptr && pSelected->HasPendingStoreDetails ( ))
      update = true;
  }

  if (applyLibrary)
  {
    std::scoped_lock app_lock (_games.GetMutex());

    labelsFiltered   = { };

    // Fade in the games list when the library first shows (on refreshes it would blink)
    if (firstLibrary)
      fAlphaList = (_registry.bFadeCovers) ? 0.0f : 1.0f;

    // Reset selection to Special K, but only if set to something else than -1
    //   (a refresh that still has the selected game keeps it, along with the scroll position and the categories)
    if (! keepSelection && selection.game.appid != 0)
      selection.reset();

    // Do other misc stuff
    for (auto& app : _games.GetApps())
    {
      if (app.second->id == 0)
        continue;

      // Set to last selected if it can be found
      if (! keepSelection && app.second->GetKey ( ) == GetLastSelectedGame ( ))
      {
        PLOG_VERBOSE << "Selected app ID " << app.second->id << " from platform ID " << (int)app.second->store << ".";
        selection.game         =    app.second->GetKey ( );
        selection.category     =    GetEffectiveCategory (app.second.get ( ));
        search_selection.game  =    selection.game;
        search_selection.category = selection.category;
        update = true;
      }

      // Prefill all apps with the current version (solves a single frame flicker the first time a game is selected)
      //   Records kept from the previous library already have theirs (possibly a local DLL's)
      if (app.second->specialk.injection.dll.version.empty ( ))
      {
        app.second->specialk.injection.dll.version      = _inject.SKVer32;
        app.second->specialk.injection.dll.version_utf8 = SK_WideCharToUTF8 (app.second->specialk.injection.dll.version);
      }

      // Apply the current filter
      app.second->filtered = IsFilteredOut (app);
    }

    // The keyboard hint search of the games shown
    for (auto& app : _games.GetApps())
    {
      if (app.second->id == 0 || app.second->filtered)
        continue;

      InsertTrieKey (&app, &labelsFiltered);
    }

    // An early library: the full one is swapped in once the worker is done
    PopulatedGames = ! earlyLibrary;

    // Scrolls to the selected game and opens its category (it reselects it, which loads its details again)
    if (! keepSelection)
      sort_changed = true;

    PLOG_VERBOSE << "Swapped in the new library data!";

    // Once per session, with the whole library known: the cover caches (thumbnails, animations) of the asset folders of
    //   games no longer in it are deleted (in the background). Not with an empty library (nothing could be told apart).
    //     Every game the stores reported counts, also those not shown (hidden games, or the others in the hidden view).
    static bool cleanedUpCoverCaches = false;

    if (! cleanedUpCoverCaches && ! _games.IsPopulating ( ))
    {
      const std::vector <std::wstring>& assetDirs = _games.GetKnownAssetDirectories ( );

      if (! assetDirs.empty ( ))
      {
        cleanedUpCoverCaches = true;
        _art.CleanUpOrphanedCoverCaches (assetDirs);
      }
    }
  }

  // Swap in the covers / icons the background workers finished
  _art.ApplyWorkerResults ( );

  // Saved custom covers to notify of (WM_SKIF_REFRESHCOVER): an image dropped on a game, or a save that failed. Shown here,
  //   as a notification needs a frame (and a window) to be made in.
  for (app_key_s game; ; )
  {
    bool success = false;

    if (! _art.PopCoverSavedNotice (game, success))
      break;

    const app_record_s* pGame = _games.Find (game);
    const std::string   name  = (pGame != nullptr) ? pGame->names.normal : "";

    if (success)
      ImGui::InsertNotification ({ ImGuiToastType::Success, 4000, _("Cover changed"),              "%s", name.c_str ( ) });
    else
      ImGui::InsertNotification ({ ImGuiToastType::Error,   6000, _("Could not change the cover"), "%s", name.c_str ( ) });
  }

  extern bool  coverFadeActive;
  static int   tmp_iDimCovers = _registry.iDimCovers;

  static app_record_s*& pApp = GetLibraryTab ( ).pApp;

  pApp = nullptr;

  // Ensure pApp points to the current selected game
  // This should be the only place where pApp changes during the whole frame!
  pApp = _games.Find (selection.game);

  // Default to the game's default launch config (Properties > Launch), else the primary one
  launchConfig = (pApp != nullptr) ? pApp->GetDefaultLaunchConfig ( ) : nullptr;

  bool isSpecialK = (pApp != nullptr && pApp->IsSpecialK ( ));
  bool isBuiltIn  = (pApp != nullptr && pApp->IsBuiltIn  ( )); // Special K, or Special K Image Viewer

  // Update the injection strategy for the selected game
  // Only do this once per frame to prevent data from "leaking" between pApp's
  // Also don't do it while the library worker is processing (to prevent stale data from surviving the refresh)
  // Workers started before the current library was swapped in have their (outdated) results discarded below
  if (pApp != nullptr && ! _games.IsPopulating ( ))
  {
    if (update)
    {
      if (  pApp->install_dir != selection.dir_watch.getPath())
        selection.dir_watch.reset ( );

      if (! pApp->install_dir.empty())
        selection.dir_watch.isSignaled (pApp->install_dir, UITab_None, TRUE);
    }

    // While a store client downloads or updates the selected game (Ubisoft Connect stages the files in the install
    //   folder), the folder changes constantly: those changes are ignored, as they would refresh the game over and over
    //   (the play button flickering between "Loading..." and "Updating..."). The game is refreshed once it is done instead.
    static app_key_s updatingApp        = { };
    bool             refreshAfterUpdate = false;

    if (pApp->_status.updating)
      updatingApp        = pApp->GetKey ( );
    else if (updatingApp == pApp->GetKey ( ))
      refreshAfterUpdate = true; // Until a worker could be started (below)

    int availableWorker = -1;
    int idx             = -1;

    for (auto& worker : aGameWorkers)
    {
      idx++;

      if (worker.free)
      {
        availableWorker = idx;
        continue;
      }

      if (WaitForSingleObject (worker.hWorker, 0) == WAIT_OBJECT_0)
      {
        std::scoped_lock app_lock (_games.GetMutex());

        // The worker was started before the current library was swapped in, so its results are outdated,
        //   unless the swap kept the record it was started for (target)
        const bool outdated = (worker.iteration != uiLibraryIteration && worker.target == nullptr);

        PLOG_VERBOSE_IF (outdated) << "Discarded the outdated results of the game worker for app ID " << worker.app->id;

        for (auto& app : _games.GetApps())
        {
          if (! outdated &&
              app.second->id    == worker.app->id &&
              app.second->store == worker.app->store)
          {
            // Backup the texture data (in particular any active worker data)
            app_record_s::tex_registry_s tex_icon  = app.second->tex_icon;
            app_record_s::tex_registry_s tex_cover = app.second->tex_cover;

            // Copy the results over
            app.second->CopyFrom (*worker.app);

            // Restore the texture data (and worker data)
            app.second->tex_icon  = tex_icon;
            app.second->tex_cover = tex_cover;

            app.second->loading = false;

            int cpu_post = (int)app.second->specialk.injection.injection.bitness;

            // If the CPU has changed, we need to update the metadata as well,
            //   but only if it differs from our cached value...
            const bool cpuChanged = (cpu_post != worker.cpu_pre &&
                                     cpu_post != app.second->skif.cpu_type);

            // ... or if the executable was checked again (the cached value was a week old), to store the new timestamp
            const bool cpuChecked = (app.second->skif.cpu_cached != worker.cpu_cached_pre);

            if (cpuChanged)
            {
              app.second->skif.cpu_type   = cpu_post; // 0 = Common,  1 = x86, 2 = x64, 0xFFFF = Any
              app.second->skif.cpu_cached = (long long)time (nullptr);
            }

            if (cpuChanged || cpuChecked)
            {
              // Update the db.json file with any new values
              SKIF_GamingCollection::Get ( ).MetaDB_UpdateApp (app.second.get ( ), true);
            }
          }
        }

        CloseHandle (worker.hWorker);

        // Reset all values
        worker = SKIF_Lib_GameWorkerThread_s();
      }
    }

    // Only run this block of code if
    if (availableWorker != -1 && ! pApp->loading       && // We require an available worker
        (update                                        ||
        (selection.dir_watch.isSignaled ( ) && ! pApp->_status.updating) || // The install folder with its subfolders, which covers every launch config (they must reside within it)
        refreshAfterUpdate                             || // The store client finished downloading / updating the game
        (_registry.bLibrarySteam && SKIF_Steam_HasActiveProcessChanged (&_games.GetApps(), &_games.GetAppTickets ( ))) || // If Steam user signed in / out
        _inject.libCacheRefresh                       )) // If the global DLL files have been changed
    {
      _inject.libCacheRefresh = false;

      if (refreshAfterUpdate)
        updatingApp = { };

      //PLOG_VERBOSE << "CPU PRE : " << cpu_pre;

      // Parse store data for the current game on the main thread (Steam: appinfo.vdf)
      //   This rebuilds the launch configs of the game, which SKIF_LibRefreshWorker reads under the same lock
      {
        std::scoped_lock app_lock (_games.GetMutex());
        pApp->LoadStoreDetails ( );
      }

      // Only run a worker if we're not dealing with Special K (or its image viewer)
      if (! isBuiltIn)
      {
        pApp->loading = true;

        // Make a copy of pApp that we will use to update all data
        SKIF_Lib_GameWorkerThread_s* worker = &aGameWorkers[availableWorker];
        worker->app        = pApp->Clone ( );
        worker->target     = pApp;
        worker->apptickets = _games.GetAppTickets ( );
        worker->cpu_pre    = (int)pApp->specialk.injection.injection.bitness;
        worker->cpu_cached_pre = pApp->skif.cpu_cached;
        worker->iteration  = uiLibraryIteration;

        HANDLE hWorkerThread = (HANDLE)
        _beginthreadex (nullptr, 0x0, [](void* var) -> unsigned
        {
          SKIF_Util_SetThreadDescription (GetCurrentThread (), L"SKIF_GameWorker");

          // Is this combo really appropriate for this thread?
          //SKIF_Util_SetThreadPowerThrottling (GetCurrentThread (), 1); // Enable EcoQoS for this thread
          //SetThreadPriority (GetCurrentThread (), THREAD_MODE_BACKGROUND_BEGIN);

          //PLOG_VERBOSE << "SKIF_GameWorker thread started!";

          SKIF_Lib_GameWorkerThread_s* _data = static_cast<SKIF_Lib_GameWorkerThread_s*>(var);

          UpdateInjectionStrategy (_data->app.get ( ), _data->apptickets);

          // Force a refresh when the game icons have finished being streamed
          PostMessage (SKIF_Notify_hWnd, WM_SKIF_ICON, 0x0, 0x0);

          //PLOG_VERBOSE << "SKIF_GameWorker thread stopped!";

          //SetThreadPriority (GetCurrentThread (), THREAD_MODE_BACKGROUND_END);

          return 0;
        }, worker, 0x0, nullptr);

        bool threadCreated = (hWorkerThread != NULL);

        if (threadCreated)
        {
          worker->hWorker = hWorkerThread;
          worker->free = false;
        }

        else // Someting went wrong during thread creation
        {
          // Reset all values
          *worker = SKIF_Lib_GameWorkerThread_s();
        }
      }
    }

    // Load a new cover (no-op if it is already the one shown)
    _art.SelectCover (pApp);

    // Release old cover after it has faded away, or instantly if we don't fade covers
    _art.ReleaseOldCoverIfFaded ( );
  }

  // A finished game worker (CopyFrom) or LoadStoreDetails ( ) above may have rebuilt the launch configs of pApp,
  //   which would leave launchConfig pointing to a freed launch config for the rest of the frame
  launchConfig = (pApp != nullptr) ? pApp->GetDefaultLaunchConfig ( ) : nullptr;

  // Apply changes when the selected game changes
  if (update)
    fTint = (_registry.iDimCovers == 0) ? 1.0f : fTintMin;
  // Apply changes when the _registry.iDimCovers var has been changed in the Settings tab
  else if (tmp_iDimCovers != _registry.iDimCovers)
  {
    fTint = (_registry.iDimCovers == 0) ? 1.0f : fTintMin;

    tmp_iDimCovers = _registry.iDimCovers;
  }

  // At this point we're done with the update variable
  update = false;

#pragma endregion

  // DPI-aware, calculate once per frame
  ImVec2 tab_ContentRegionAvail = ImGui::GetContentRegionAvail();
  static ImVec2 tab_ContentRegionAvail_last;

  // These gets calculated anew every time the tab content area changes
  static ImVec2& sizeList = GetLibraryTab ( ).sizeList;
  static ImVec2  sizeDetails;
  static ImVec2& sizeCover      = GetLibraryTab ( ).sizeCover;
  static ImVec2& sizeSK         = GetLibraryTab ( ).sizeSK;
  static ImVec2& sizeSK_small   = GetLibraryTab ( ).sizeSK_small;
  static bool    uiDetailsVisible;
  static bool&   uiCoverVisible = GetLibraryTab ( ).uiCoverVisible;

  // Only calculate new values when the content region has changed
  // All of these calculations are DPI aware

  // SKIF_vecRegularMode is changed on the next frame after the DPI scaling has changed,
  //   so we need to use a change in that value as a trigger to calculate everything anew
  extern ImVec2 SKIF_vecRegularMode;
  static ImVec2 SKIF_vecRegularMode_last;

  if (tab_ContentRegionAvail    != tab_ContentRegionAvail_last    ||
      SKIF_vecRegularMode.x     != SKIF_vecRegularMode_last.x      ) // Only one dimension needs to be checked since both will change when the DPI scaling changes
  {
    tab_ContentRegionAvail_last  = tab_ContentRegionAvail;
    SKIF_vecRegularMode_last     = SKIF_vecRegularMode;

    sizeSK       = ImVec2 (600.0f, 900.0f) * SKIF_ImGui_GlobalDPIScale;
    sizeSK_small = ImVec2 (220.0f, 330.0f) * SKIF_ImGui_GlobalDPIScale;

    static float arCover = 600.0f / 900.0f;

    // Below this height of the tab content (330 px = a 405 px tall window, as the tab bar + status bar take 75 px), the details
    //   panel is hidden (and horizon mode is used when the window is also wide enough)
    float horizon_cutoff_height = 330.0f * SKIF_ImGui_GlobalDPIScale; // 550.0f // 750.0f // 650.0f

    _registry._LibHorizonMode  = (tab_ContentRegionAvail.x > 600.0f * SKIF_ImGui_GlobalDPIScale &&
                                  tab_ContentRegionAvail.y < horizon_cutoff_height);
    _registry._UseLowResCovers = (_registry._LibHorizonMode &&
                                  tab_ContentRegionAvail.y <= SKIF_vecHorizonMode.y);
    // Use the high-res cover when the small cover is drawn taller than the 330 px of the low-res one (any DPI scale above 100%,
    //   unless the window is so short that the cover gets cropped to that size anyway) (true = use high-res; false = use low-res)
    _registry._UseLowResCoversHiDPIBypass = (ImMin (sizeSK_small.y, tab_ContentRegionAvail.y) > 330.0f);

    tab_scrollbar_width    = ImGui::GetCurrentWindowRead()->ScrollbarY ? ImGui::GetStyle().ScrollbarSize : 0.0f;
    lib_column2_width      = 376.0f * SKIF_ImGui_GlobalDPIScale;

    sizeList        = ImFloor ((_registry._LibHorizonMode)  ? (_registry.bUIBorders)
                                                                   ? ImVec2 (lib_column2_width, 334.0f * SKIF_ImGui_GlobalDPIScale)   // Horizon + Borders
                                                                   : ImVec2 (lib_column2_width, 332.0f * SKIF_ImGui_GlobalDPIScale)   // Horizon
                                                                   : ImVec2 (lib_column2_width, 620.0f * SKIF_ImGui_GlobalDPIScale)); // Regular
    sizeDetails     = ImFloor ((_registry._LibHorizonMode)  ? (_registry.bUIBorders)
                                                                   ? ImVec2 (lib_column2_width + 2.0f  * SKIF_ImGui_GlobalDPIScale, 332.0f * SKIF_ImGui_GlobalDPIScale)  // Horizon + Borders
                                                                   : ImVec2 (lib_column2_width, 330.0f * SKIF_ImGui_GlobalDPIScale)   // Horizon
                                                                   : ImVec2 (lib_column2_width, 215.0f * SKIF_ImGui_GlobalDPIScale)); // Regular
    sizeCover    = tab_ContentRegionAvail;
    sizeCover.x -= sizeList.x;

    // Horizontal mode only shows the cover/grid and the games list (no details panel)
    // TODO: Need to rework this (not fully followed atm)
    uiDetailsVisible  = (_registry._LibHorizonMode)
                                  ? false
                                  : (tab_ContentRegionAvail.y >= horizon_cutoff_height); // When in regular mode

    // The cover disappears at the same width regardless of the window height and cover scaling: once less than 75% of the tiny
    //   cover's width is left beside the list. Fit and Stretch scale the cover into that width; Default, Fill and None crop it
    float coverMinWidth = sizeSK_small.x * 0.75f;

    uiCoverVisible    = (_registry._LibHorizonMode)
                                  ?                      (tab_ContentRegionAvail.x > (sizeList.x    + sizeSK_small.x * 0.75f))                       // When in horizontal mode, large enough to allow 75% of the tiny cover to appear
                                  : (uiDetailsVisible) ? (tab_ContentRegionAvail.x > (sizeList.x    + coverMinWidth))             : false; // When in regular mode, large enough for the cover to appear beside the list (see above) // Was SKIF_vecRegularMode.x * 0.75f

    if (! uiCoverVisible)
    {
      float newMaxWidth = tab_ContentRegionAvail.x / ((_registry._LibHorizonMode && uiDetailsVisible) ? 2.0f : 1.0f);
      lib_column2_width = newMaxWidth;
      sizeList.x        = newMaxWidth;
      sizeDetails.x     = newMaxWidth;
    }

    // The details panel shrinks from 215 px below this height, but never below what it is at 550 px (143 px), where its
    //   contents (summary, Play button, launch bar) still fit; the games list gets the rest
    float shrinkDetailsAt  = 825.0f * SKIF_ImGui_GlobalDPIScale; // Was horizon_cutoff_height * 1.5f, when that was 550 px
    float minDetailsHeight = ImFloor (215.0f * (590.0f / 825.0f) * SKIF_ImGui_GlobalDPIScale);

    if (_registry._LibHorizonMode)
    {
      sizeDetails.y  = tab_ContentRegionAvail.y;
    }

    else if (tab_ContentRegionAvail.y <= shrinkDetailsAt)
    {
      float shrinkPercentage = tab_ContentRegionAvail.y / shrinkDetailsAt;
      sizeDetails.y          = ImMax (minDetailsHeight, shrinkPercentage * sizeDetails.y);
    }

    // DPI-aware
    sizeList.y = tab_ContentRegionAvail.y;
    sizeList.y -= (  _registry._LibHorizonMode || ! uiDetailsVisible)   ? 0.0f                             : sizeDetails.y;
  }

  // From now on ImGui UI calls starts being made...

#pragma region Grid/Cover

  // Cover panel (library/library_cover.cpp). Also used further down: isCoverHovered (dimming, Patreon panel),
  //   vecPosCover (Patreon panel)
  bool          isCoverHovered     = false;
  ImVec2        vecPosCover        = ImVec2 (0, 0);

  // The grid view: a grid of covers in place of the selected game's cover (regular and horizon mode), with the same list
  //   and details beside it (library/library_grid.cpp)
  if (IsLibraryGridView ( ) && uiCoverVisible)
  {
    DrawGamesGrid (current_time, sizeCover, (charFilter[0] != '\0'));

    // The same line as the list + details, as the cover
    ImGui::SameLine (0.0f, 3.0f * SKIF_ImGui_GlobalDPIScale);
  }

  else
    DrawGameCover (true, isCoverHovered, vecPosCover);

  // An animated cover (APNG, GIF) plays while hovered: the cover, or its tile in the grid view (whichever was hovered above)
  _art.UpdateAnimatedCover ( );

#pragma endregion

  ImVec2 fTop1 = ImGui::GetCursorPos ( );

  // LIST + DETAILS START
  ImGui::BeginGroup   ( );

#pragma region Top Row
  // Top option: Filter icon + search field

  ImGui::PushStyleVar       (ImGuiStyleVar_FrameBorderSize, 0.0f);
  ImGui::PushStyleVar       (ImGuiStyleVar_ChildBorderSize, 0.0f);

  ImGui::SetCursorPosX   (
    ImFloor (ImGui::GetCursorPosX ( ) + 7.0f * SKIF_ImGui_GlobalDPIScale)
  );

  ImGui::SetCursorPosY   (
    ImFloor (ImGui::GetCursorPosY ( ) + 4.0f * SKIF_ImGui_GlobalDPIScale)
  );


  bool showClearBtn      = (charFilter[0] != '\0');
  // Mirrors what ImGui::ButtonEx() does to calculate the height of buttons
  ImVec2 fTopFilterSize  =                           ImGui::CalcTextSize (ICON_FA_FILTER);
  float fTopZoomX        =                           ImGui::CalcTextSize (ICON_FA_MAGNIFYING_GLASS).x + ImGui::GetStyle().FramePadding.x * 2.0f + ImGui::GetStyle().ItemSpacing.x * 2.0f;
  float fTopClearX       = (! showClearBtn ? 0.0f :  ImGui::CalcTextSize (ICON_FA_XMARK ).x           + ImGui::GetStyle().FramePadding.x * 2.0f + ImGui::GetStyle().ItemSpacing.x);
  float fTopHeight       =                                                 fTopFilterSize.y           + ImGui::GetStyle().FramePadding.y * 2.0f;
  float fTopFilterX      =                                                 fTopFilterSize.x           + ImGui::GetStyle().FramePadding.x * 2.0f + ImGui::GetStyle().ItemSpacing.x * 2.0f;
  float fTopFilterFieldX = lib_column2_width - fTopZoomX - fTopClearX - fTopFilterX;
  //static bool bFilterHovered = false;

  ImGui::BeginChild          ( "###AppListTopRow",
                                ImVec2 (sizeList.x - ImGui::GetStyle().WindowPadding.x / 2.0f, fTopHeight),
                                ImGuiChildFlags_NavFlattened | (_registry.bUIBorders ? ImGuiChildFlags_Borders : ImGuiChildFlags_None),
                                ImGuiWindowFlags_None );

  ImGui::PushStyleColor (ImGuiCol_Button,        ImVec4(0,0,0,0));
  ImGui::PushStyleColor (ImGuiCol_ButtonHovered, ImVec4(0,0,0,0));
  ImGui::PushStyleColor (ImGuiCol_ButtonActive,  ImVec4(0,0,0,0));

  ImGui::PushStyleColor (ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));

  ImGui::PushItemFlag   (ImGuiItemFlags_Disabled, true);
  ImGui::Button         (ICON_FA_MAGNIFYING_GLASS);
  ImGui::PopItemFlag    ( );
  ImGui::SameLine       ( );

  libFilterHistory.InputText ("###AppListFilterField", charFilterTmp, MAX_PATH,
                              ImVec2 (fTopFilterFieldX, 0.0f),
                              ImGuiInputTextFlags_AutoSelectAll);

  ImGui::PopStyleColor  ( ); // ImGuiCol_Text

  // Ctrl+F or F3 should focus filter field (F3 only while SKIF's main window is focused, as INI editor windows have their own)
  if (SKIF_ImGui_IsViewportFocused ( ) &&
     ((io.KeyCtrl && ImGui::GetKeyData (ImGuiKey_F )->DownDuration == 0.0f) ||
     (               ImGui::GetKeyData (ImGuiKey_F3)->DownDuration == 0.0f) ))
  {
    ImGui::ActivateItemByID (ImGui::GetID("###AppListFilterField"));
    ImGui::SetFocusID       (ImGui::GetID("###AppListFilterField"), ImGui::GetCurrentWindow());
  }

  // This is required to prevent the InputTextEx from not being deselected when clicking empty space
  SKIF_ImGui_BlockDragMoveWhenItemActive ( );

  bFilterActive = ImGui::IsItemActive ( );

  if (! bFilterActive && ImGui::IsItemFocused ( ) && ! ImGui::IsItemHovered( ) && ImGui::IsAnyMouseDown( ))
  {
    // Clear highlight from filter box
    ImGuiContext& g = *ImGui::GetCurrentContext();
    g.NavCursorVisible = true;
  }

  ImGui::SameLine ( );


  // Update some stuff if filter query has changed
  if (strncmp (charFilter, charFilterTmp, MAX_PATH) != 0)
  {
    strncpy (charFilter, charFilterTmp, MAX_PATH);

    labelsFiltered = Trie { };

    for (auto& app : _games.GetApps())
    {
      if (app.second->id == 0)
        continue;

      app.second->filtered = IsFilteredOut (app);

      if (app.second->filtered)
        continue;

      InsertTrieKey (&app, &labelsFiltered);
    }
  }

  // Clears the search filter: ClearCharFilter ( ) (library.cpp)

  if (showClearBtn)
  {
    // Needed to stop flickering on the same frame as the field is emptied
    bool justCleared = (charFilter[0] == '\0');
    static bool btnClearHover = false;

    if (justCleared)
      ImGui::PushStyleColor (ImGuiCol_Text, ImVec4(0, 0, 0, 0));
    else if (btnClearHover)
      ImGui::PushStyleColor (ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_SKIF_TextCaption));
    else
      ImGui::PushStyleColor (ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_SKIF_TextBase));

    if (ImGui::Button (ICON_FA_XMARK))
      ClearCharFilter ( );

    ImGui::PopStyleColor ( );

    btnClearHover = ImGui::IsItemHovered() || ImGui::IsItemActive();

    ImGui::SameLine ( );
  }

  static bool btnFilterHover = false;

  if (btnFilterHover)
    ImGui::PushStyleColor (ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_SKIF_TextCaption));
  else
    ImGui::PushStyleColor (ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_SKIF_TextBase));

  if (ImGui::Button (ICON_FA_FILTER))
    EmptySpaceMenu = PopupState_Open;

  ImGui::PopStyleColor  ( ); // ImGuiCol_Text

  ImGui::PopStyleColor  ( ); // ImGuiCol_ButtonActive
  ImGui::PopStyleColor  ( ); // ImGuiCol_ButtonHovered
  ImGui::PopStyleColor  ( ); // ImGuiCol_Button

  btnFilterHover = ImGui::IsItemHovered() || ImGui::IsItemActive();

  ImGui::EndChild ( );

  ImGui::PopStyleVar ( ); // ImGuiStyleVar_ChildBorderSize
  ImGui::PopStyleVar ( ); // ImGuiStyleVar_FrameBorderSize

  // Some additional padding between the filter field and the pinned apps
  ImGui::SetCursorPosY   (
    ImFloor (ImGui::GetCursorPosY ( ) + 3.0f * SKIF_ImGui_GlobalDPIScale)
  );

  ImVec2 fTop2 = ImGui::GetCursorPos ( );

#pragma endregion

#pragma region GamesList

  // Games list (library/library_list.cpp); fTop3 / fTop3ScreenPos: where the list starts
  ImVec2 fTop3, fTop3ScreenPos;

  DrawGamesList (current_time, fTop1, showClearBtn, fTop3, fTop3ScreenPos);

  // Unloads the thumbnails out of view for a while (all of them when the grid is not shown)
  _art.UpdateThumbnails (IsLibraryGridView ( ) && uiCoverVisible);

  // Filter history (drawn after the games list so it overlaps it). The cursor is restored, as the code below positions
  //   itself relative to where the games list ended
  libFilterHistory.DrawList (charFilterTmp, MAX_PATH, true);

  if (_registry._LibHorizonMode)
  {
    ImGui::SetCursorPos (ImFloor (ImVec2 (fTop1.x + sizeList.x - ImGui::GetStyle().WindowPadding.x / 2.0f + 3.0f * SKIF_ImGui_GlobalDPIScale,
                                          fTop1.y)));
  }

  else {
    ImGui::SetCursorPosY (ImFloor (fTop2.y + sizeList.y - (fTop3.y - fTop1.y))); // + ImGui::GetStyle().FrameBorderSize * 2.0f // Technically 1 px off when not using borders
  }

  ImRect gamesList = ImRect (fTop3ScreenPos, ImVec2 (fTop3ScreenPos.x + sizeList.x, ImGui::GetCursorScreenPos().y));

  // Open the Empty Space Menu
  //ImGuiContext& g = *ImGui::GetCurrentContext();
  //if (g.HoveredId == 0) // If nothing hovered so far in the frame (not same as IsAnyItemHovered()!)

  if (SKIF_ImGui_IsViewportFocused ( ) &&
      EmptySpaceMenu == PopupState_Closed              &&
      IconMenu != PopupState_Open                      &&
    ! ImGui::IsAnyItemHovered ( )                      &&
      ImGui::IsMouseClicked   (ImGuiMouseButton_Right) &&
    ! SKIF_ImGui_IsAnyPopupOpen ( )                    &&
      ImGui::IsMouseHoveringRect (gamesList.Min, gamesList.Max, false))
    EmptySpaceMenu = PopupState_Open;

  // This disables OS based drag-move modal on the list of games (required for autoscroll in touch mode)
  if (_registry._TouchDevice && EmptySpaceMenu == PopupState_Closed && ImGui::IsMouseHoveringRect (gamesList.Min, gamesList.Max, false))
  {
    extern bool SKIF_MouseDragMoveAllowed;
    SKIF_MouseDragMoveAllowed = false;
  }

#pragma endregion

#pragma region GameDetails

  if (uiDetailsVisible)
  {
    if (! _registry.bUIBorders && ! _registry._LibHorizonMode)
    {
      ImGui::Separator ( );

      ImGui::SetCursorPosY (ImFloor (
        ImGui::GetCursorPosY ( )
          - ImGui::GetStyle().ItemInnerSpacing.y
          - ImGui::GetStyle().SeparatorSize   // Separator ( ) takes up layout height since ImGui 1.92.7
      ));
    }

    ImGui::BeginChild (
      "###GameDetails",
        ImVec2 ((sizeDetails.x - ImGui::GetStyle().WindowPadding.x / 2.0f),
                 sizeDetails.y),
          ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_NavFlattened | (_registry.bUIBorders ? ImGuiChildFlags_Borders : ImGuiChildFlags_None),
          ImGuiWindowFlags_NoScrollbar       |
          ImGuiWindowFlags_NoScrollWithMouse |
          (_registry.bUIBorders || _registry._LibHorizonMode ? ImGuiChildFlags_None : ImGuiWindowFlags_NoBackground) // ImGuiWindowFlags_NoBackground apparently disables the outside border
    );
    ImGui::BeginGroup ();

    if (_registry.bFadeCovers)
      ImGui::PushStyleVar (ImGuiStyleVar_Alpha, fAlphaList);

    if (pApp != nullptr && ! isSpecialK)
      DrawGameDetails (pApp);
    else
      _inject._GlobalInjectionCtl ( );

    if (_registry.bFadeCovers)
      ImGui::PopStyleVar ( ); // -ImGuiStyleVar_Alpha

    ImGui::EndGroup     ( );
    ImGui::EndChild     ( );
  }

#pragma endregion

  ImGui::EndGroup     ( );
  // LIST + DETAILS STOP

#pragma region SpecialKPatreon

  // Special K's Patreon panel at the bottom of the cover (library/library_cover.cpp)
  if (! IsLibraryGridView ( )) // The grid view has no cover for it to sit on
    DrawSpecialKPatreon (isCoverHovered, vecPosCover);

#pragma endregion

  static HANDLE hRefreshSignal =
    CreateEvent (nullptr, FALSE, FALSE, nullptr);

  static HANDLE hRefreshThread =
    CreateThread (nullptr, 0, [](void*) -> DWORD
    {
      SKIF_Util_SetThreadDescription (GetCurrentThread (), L"SKIF_LibRefreshWorker");

      while (WaitForSingleObject (hRefreshSignal, INFINITE) == WAIT_OBJECT_0)
      {
        SKIF_GamingCollection::RefreshRunningApps (&_games.GetApps());
      }

      return 0;
    }, nullptr, 0, nullptr
  );

  // Refresh running state of SKIF Custom, Epic, GOG, and Xbox titles
  //   The worker does not call into ImGui (not thread-safe), so hand it the mouse state first
  SKIF_GamingCollection::s_bAnyMouseDownUI.store (ImGui::IsAnyMouseDown ( ));
  SetEvent (hRefreshSignal);

  // Context menu for the cover (library/library_menus.cpp)
  DrawCoverMenu ( );

#pragma region GamesList::GameContextMenu

  if (pApp != nullptr)
  {
    // Whether the currently open game menu was opened upwards (e.g. from the Play button, to not cover the status bar)
    static bool s_GameMenuUpwards = false;

    if (s_GameMenuUpwards && ImGui::IsPopupOpen ("###GameContextMenu"))
      ImGui::SetNextWindowPos (GameMenuUpwardsAnchor, ImGuiCond_Always, ImVec2 (0.0f, 1.0f));

    if (ImGui::BeginPopup ("###GameContextMenu", ImGuiWindowFlags_NoMove))
    {
      // Context menu should not have any navigation highlight (white border around items)
      ImGui::PushStyleColor  (ImGuiCol_NavCursor, ImVec4(0,0,0,0));

      // Show a loading label if the data is currently being processed
      if (pApp->loading)
        ImGui::TextDisabled ("%s", _("Loading..."));
      else
      {
        if (pApp->id == SKIF_STEAM_APPID)
          DrawSpecialKContextMenu (pApp);
        else if (pApp->IsSKIV ( ))
          DrawSKIVContextMenu     (pApp);
        else
          DrawGameContextMenu     (pApp);

        // The grid view has no cover panel (and its menu): its cover actions are here. Also for Special K, whose
        //   custom cover is shown behind its logo
        if (IsLibraryGridView ( ) && ! pApp->loading)
        {
          ImGui::Separator ( );

          if (SKIF_ImGui_BeginMenuEx2 (L_("Cover"), ICON_FA_IMAGE))
          {
            // The cover panel knows whether its cover is custom / managed once it has loaded it; a thumbnail loaded from
            //   the cache does not, so it is looked up here: custom if there is a custom cover, and managed (SKIF
            //   downloads it) for the stores with a cover of their own, except GOG (its client provides it)
            bool isCustom  = ! pApp->FindCustomArtwork (LibraryTexture::Cover).empty ( );
            bool isManaged = (pApp->tex_cover.isManaged || pApp->tex_thumb.isManaged ||
                             (pApp->HasStoreCover ( ) && pApp->store != app_record_s::Store::GOG));

            DrawCoverMenuChangeReset (pApp, isCustom, isManaged);

            ImGui::Separator ( );

            if (SKIF_ImGui_MenuItemEx2 (L_("Open SteamGridDB"), ICON_FA_UP_RIGHT_FROM_SQUARE, ImGui::GetStyleColorVec4 (ImGuiCol_SKIF_Info)))
              SKIF_Util_OpenURI (SK_UTF8ToWideChar (pApp->ui.sgdbGrids));
            else
            {
              SKIF_ImGui_SetMouseCursorHand ( );
              SKIF_ImGui_SetHoverText       (pApp->ui.sgdbGrids);
            }

            ImGui::EndMenu ( );
          }
        }
      }

      //else if (! update)
      //  ImGui::CloseCurrentPopup ();

      ImGui::PopStyleColor   ( );
      ImGui::EndPopup ( );
    }

    // This is below the menu because it allows us to open the menu on the next frame,
    //   after the cache and whatnot has been updated.
    if (GameMenu == PopupState_Open)
    {
      ImGui::OpenPopup    ("###GameContextMenu");
      GameMenu = PopupState_Closed;

      // Latch the direction for as long as this menu stays open; openers that do not ask for it (list, grid) open it downwards
      s_GameMenuUpwards   = GameMenuOpenUpwards;
      GameMenuOpenUpwards = false;
    }
  }

#pragma endregion

  // Context menu of the multi-selection (library/library_menus.cpp)
  DrawMultiSelectMenu ( );

  // Escape clears the multi-selection (unless it closes a popup, or text is being typed). ImGui closes a popup on Escape
  //   before this runs, so whether one was open is what it was the frame before
  static bool popupOpenBefore = false;

  if (SKIF_Lib_IsMultiSelectActive ( )              &&
      SKIF_Hotkey_MainWindowFocused ( )             &&
    ! ImGui::GetIO ( ).WantTextInput                &&
    ! popupOpenBefore                               &&
    ! SKIF_ImGui_IsAnyPopupOpen ( )                 &&
      ImGui::IsKeyPressed (ImGuiKey_Escape, false))
    SKIF_Lib_ClearMultiSelection ( );

  popupOpenBefore = SKIF_ImGui_IsAnyPopupOpen ( );

  // Context menu for a game's icon (library/library_menus.cpp)
  DrawIconMenu ( );

  // Context menu for the empty space in the games list (library/library_menus.cpp)
  DrawEmptySpaceMenu (showClearBtn);

#pragma region GameLaunchLogic

  if ((launchGame || launchViaPlatform || launchInstant) &&
       pApp != nullptr && launchConfig != nullptr)
  {
    LaunchGame         (pApp);

    launchConfig      = pApp->GetDefaultLaunchConfig ( ); // Reset to the default launch config
    launchGame        = false;
    launchViaPlatform = false;
    launchInstant     = false;
    launchWithoutSK   = false;
  }

  // A re-sort after a launch waits while the mouse is over the launched game
  SKIF_Lib_UpdateDeferredSort ( );

#pragma endregion

#pragma region SKIF_LibCoverWorker

  // Streams the cover in on a background thread once the cover area is visible (not while a custom cover is being saved for this game).
  //   Not until SKIF has started: the cover can't be created before the hardware device exists (created after the first
  //   present), and starting the worker would only delay the first present.
  //   Not in the grid view: the grid replaces the cover.
  if (SKIF_StartupFinished && uiCoverVisible && ! IsLibraryGridView ( ) && _art.IsCoverRequested ( ) && PopulatedGames && ! _art.IsSavingCover (pApp))
    _art.StartCoverWorker (pApp);

#pragma endregion

#pragma region Popups::KeyboardSearch

  // Not while a popup is shown (ImGui ones, and SKIF's own prompts such as Add Game)
  if (! SKIF_ImGui_IsAnyPopupOpen ( ) &&
      ! io.KeyCtrl)
  {
    // Only while the main window has the focus, so typing in another window (Local Manager, INI editor, ...)
    //   does not change the selected game
    if (SKIF_Hotkey_MainWindowFocused ( ))
      SearchAppsList ( );
  }

#pragma endregion

  // Popups: add / modify / remove game, category management, Steam DLC notice, ... (library/library_popups.cpp)
  DrawLibraryPopups ( );

  auto UpgradeDLL = [&](std::wstring src_path)
  {
    const bool is_64_bit =
      StrStrIW (src_path.c_str (), L"SpecialK64.dll");

    const std::wstring local_path =
      is_64_bit ? L"SpecialK64.dll" :
                  L"SpecialK32.dll";

    const auto orig_ver =
      SK_WideCharToUTF8 (
        SKIF_Util_GetFileVersion (local_path.c_str ())
      );

    const bool bWasRunning =
      (_inject.bHasServlet && _inject.bCurrentState);

    if (bWasRunning) {
      // Open the service hosts before stopping the service, so we can wait for them to actually exit
      //   (and let go of the DLL files) instead of guessing with a fixed delay
      std::vector <HANDLE> hServiceHosts;

      for (int pid : { _inject.pid32, _inject.pid64 })
      {
        if (pid == 0)
          continue;

        if (HANDLE hProcess = OpenProcess (SYNCHRONIZE, FALSE, static_cast<DWORD> (pid)))
          hServiceHosts.push_back (hProcess);
      }

      // Stopping does not depend on the selected game, so do not touch pApp / launchConfig here
      //   (either can be null, e.g. a game without launch configs, or no game selected)
      _inject._StartStopInject (true);

      // Fallback if the service hosts could not be opened (e.g. missing PID files)
      if (hServiceHosts.empty ( ))
        Sleep (500UL);

      else
      {
        if (WaitForMultipleObjects (static_cast<DWORD> (hServiceHosts.size ( )), hServiceHosts.data ( ), TRUE, 500UL) == WAIT_TIMEOUT)
          PLOG_WARNING << "Timed out waiting for the service to stop before replacing " << local_path;

        for (HANDLE hProcess : hServiceHosts)
          CloseHandle (hProcess);
      }
    }

    if (! DeleteFileW (local_path.c_str ()))
    {
      const std::wstring old_file =
        (local_path + L".old");

      if (PathFileExistsW (old_file.c_str ())) {
        if (! DeleteFileW (old_file.c_str ()))
        {
          const std::wstring older_file =
            (old_file + L".old");

          DeleteFileW (older_file.c_str ());
          MoveFileExW (  old_file.c_str (), older_file.c_str (), MOVEFILE_REPLACE_EXISTING);
        }
      }

      MoveFileExW (local_path.c_str (), old_file.c_str (), MOVEFILE_REPLACE_EXISTING);
    }

    if (PathIsURLW (src_path.c_str ()))
    {
      SKIF_Util_GetWebResource (src_path, local_path.c_str ());
    }

    else
    {
      CopyFile (src_path.c_str (),        local_path.c_str (), FALSE);
    }

    const auto new_ver =
      SK_WideCharToUTF8 (
        SKIF_Util_GetFileVersion (local_path.c_str ())
      );

    const char* str32 = _("New 32-bit DLL Installed");
    const char* str64 = _("New 64-bit DLL Installed");

    ImGui::InsertNotification ({
      ImGuiToastType::Success, 5000,
      (is_64_bit ? str64 : str32),
      "%s -> %s",
       orig_ver.c_str(),
        new_ver.c_str()
    });

    _inject._RefreshSKDLLVersions ();
    _inject._RefreshUIQuickToggle (bWasRunning);
  };

  // The game whose cover a dropped image changes: the game it was dropped on (its tile in the grid view, its row in the
  //   list, or the cover of the selected game); none if it was dropped anywhere else
  auto _GetCoverDropTarget = [&](void) -> app_record_s*
  {
    app_key_s game;

    if (GetCoverDropTargetAt (ImVec2 (static_cast <float> (dragDroppedPoint.x), static_cast <float> (dragDroppedPoint.y)), game))
      return _games.Find (game);

    return nullptr;
  };

  if (! dragDroppedFilePath.empty())
  {
    PLOG_VERBOSE << "New drop was given: " << dragDroppedFilePath;

    const std::filesystem::path fsPath (dragDroppedFilePath.data());

    std::wstring ext =
      SKIF_Util_ToLowerW (fsPath.extension ().wstring ());

    if (PathIsURLW (dragDroppedFilePath.c_str ()))
    {
      wchar_t    wszExt [MAX_PATH + 1] = {};
      wcsncpy_s (wszExt, MAX_PATH, ext.c_str (), _TRUNCATE);

      // Strip the ? from the extension
      if (wchar_t* url_args_delim  = StrStrW (wszExt, L"?");
                   url_args_delim != nullptr)
      {
        *url_args_delim = L'\0';
        ext             = wszExt;
      }
    }

    PLOG_VERBOSE << "    File extension: " << ext;

    bool isExecutable =
      (ext == L".exe"  ||
       ext == L".lnk"  ||
       ext == L".bat"  );

    // Executables / Shortcuts
    if (isExecutable)
    {
      dragDroppedFilePathGame = dragDroppedFilePath;

      if (PopupMessageInfo != PopupState_Closed)
        SKIF_ImGui_CloseInfoPopup ( );

      if (AddGamePopup == PopupState_Closed)
        AddGamePopup = PopupState_Open;
    }

    // Special K DLLs
    else if (ext == L".dll" && (StrStrIW (dragDroppedFilePath.c_str (), L"SpecialK64.dll") ||
                                StrStrIW (dragDroppedFilePath.c_str (), L"SpecialK32.dll")))
    {
      UpgradeDLL (dragDroppedFilePath);
    }

    else if (ext == L".zip" && (StrStrIW (dragDroppedFilePath.c_str (), L"SpecialK")))
    {
      CreateDirectoryW (L"Version", nullptr);

      std::wstring destPath = SK_FormatStringW (LR"(%ws\Version\)",                         _path_cache.specialk_userdata);
      std::wstring zipPath  = SK_FormatStringW (LR"(%ws\Version\SpecialK_DropInstall.zip)", _path_cache.specialk_userdata);

      if (PathIsURLW (dragDroppedFilePath.c_str ()))
        SKIF_Util_GetWebResource (dragDroppedFilePath, zipPath);

      else
        CopyFile (dragDroppedFilePath.c_str (),        zipPath.c_str(), false);

      std::vector <std::pair <std::wstring, HRESULT>> targets = {
        { L"SpecialK32.dll", S_OK },
        { L"SpecialK64.dll", S_OK }
      };

      if (SUCCEEDED (SKIF_Util_ExtractFromZip (zipPath.c_str(), destPath.c_str(), &targets)))
      {
        // Wait for up to 5 seconds for the archive to extract and files to flush
        int            retries              = 0;
        constexpr auto retry_interval_in_ms = 50UL;

        retries = 0;

        while (! DeleteFileW (zipPath.c_str()))
        {
          Sleep (retry_interval_in_ms);

          if (++retries > 50)
          {
            PLOG_ERROR << "Failed to delete the ZIP archive: " << SKIF_Util_GetErrorAsWStr ( );
            break;
          }
        }

        bool failed = true;

        for (auto& target : targets)
        {
          if (target.second == S_OK)
          {
            failed = false;
            PLOG_INFO << "Extraction was successful.";
            std::wstring path = LR"(Version\)" + target.first;

            // Swap in the extracted files
            UpgradeDLL  (path);
            DeleteFileW (path.c_str());
          }
        }

        if (failed)
          ImGui::InsertNotification ({
            ImGuiToastType::Error, 5000,
            _("Missing Files"),
            "%s", F_("Unable to extract Special K DLL files from the provided {0} file.", ".zip").c_str ( )
          });
      }
    }

    else if (ext == L".7z" && (StrStrIW (dragDroppedFilePath.c_str (), L"SpecialK")))
    {
      int sk64_year = 0, sk64_month = 0,
          sk64_day  = 0, sk64_rev   = 0;

      std::wstring install_helper_dll =
        L"SpecialK64.dll";
      std::wstring install_helper_ver =
        SKIF_Util_GetFileVersion (install_helper_dll.c_str ());

      std::swscanf (
        install_helper_ver.c_str (), L"%d.%d.%d.%d",
          &sk64_year, &sk64_month, &sk64_day, &sk64_rev
      );

      // Make a backup so that rolling-back to old versions still allows this feature.
      if (sk64_year > 25 || (sk64_year == 25 && sk64_month  > 3) ||
                            (sk64_year == 25 && sk64_month == 3 && sk64_day >= 11))
      {
        CopyFileW (L"SpecialK64.dll", LR"(Version\SpecialK_7ZipHelper.dll)", TRUE);
      }

      install_helper_dll      = LR"(Version\SpecialK_7ZipHelper.dll)";
      install_helper_ver      =
        SKIF_Util_GetFileVersion (install_helper_dll.c_str ());
      std::swscanf (
        install_helper_ver.c_str (), L"%d.%d.%d.%d",
          &sk64_year, &sk64_month, &sk64_day, &sk64_rev
      );

      if (sk64_year > 25 || (sk64_year == 25 && sk64_month  > 3) ||
                            (sk64_year == 25 && sk64_month == 3 && sk64_day >= 11))
      {
        const auto orig_ver32 =
          SKIF_Util_GetFileVersion (L"SpecialK32.dll"),
                   orig_ver64 =
          SKIF_Util_GetFileVersion (L"SpecialK64.dll");

        CreateDirectoryW (L"Version", nullptr);

        if (PathIsURLW (dragDroppedFilePath.c_str ()))
        {
          SKIF_Util_GetWebResource (dragDroppedFilePath, LR"(Version\SpecialK_DropInstall.7z)");
        }

        else
        {
          CopyFile (dragDroppedFilePath.c_str (),        LR"(Version\SpecialK_DropInstall.7z)", false);
        }

        wchar_t              wszRunDLL32 [MAX_PATH + 2] = { };
        GetSystemDirectoryW (wszRunDLL32, MAX_PATH);
        PathAppendW         (wszRunDLL32, L"rundll32.exe");
        static std::wstring wszExtractCall = SK_FormatStringW (
          LR"("%ws\%ws",RunDLL_Extract7Zip SpecialK_DropInstall.7z)",
           _path_cache.specialk_install, install_helper_dll.c_str ()
        );

        SHELLEXECUTEINFOW
          sexi              = { };
          sexi.cbSize       = sizeof (SHELLEXECUTEINFOW);
          sexi.lpVerb       = L"open";
          sexi.lpFile       = wszRunDLL32;
          sexi.lpParameters = wszExtractCall.c_str ();
          sexi.nShow        = SW_HIDE;
          sexi.fMask        = SEE_MASK_NOASYNC | SEE_MASK_NOZONECHECKS;

        SetLastError (NO_ERROR);

        wchar_t                         wszCurrentDir [MAX_PATH] = {};
        wchar_t                         wszInstallDir [MAX_PATH] = {};
        GetCurrentDirectoryW (MAX_PATH, wszCurrentDir);
        GetCurrentDirectoryW (MAX_PATH, wszInstallDir);

        PathAppendW          (wszInstallDir, L"Version");
        CreateDirectoryW     (wszInstallDir, nullptr);
        SetCurrentDirectoryW (wszInstallDir);

        bool ret =
          ShellExecuteExW (&sexi);

        if (! ret)
          PLOG_ERROR << "Failed to start the 7z extraction: " << SKIF_Util_GetErrorAsWStr ( );

        SetCurrentDirectoryW (wszCurrentDir);

        // Wait for up to 5 seconds for the archive to extract and files to flush
        int            retries              = 0;
        constexpr auto retry_interval_in_ms = 50UL;

        if (ret)
        {
          while (! (PathFileExistsW (LR"(Version\SpecialK64.dll)") &&
                    PathFileExistsW (LR"(Version\SpecialK32.dll)")))
          {
            Sleep (retry_interval_in_ms);

            if (++retries > 50)
            {
              PLOG_ERROR << "Timed out waiting for the DLL files to be extracted from the 7z archive.";
              ImGui::InsertNotification ({
                ImGuiToastType::Error, 5000,
                _("Missing Files"),
                "%s", F_("Unable to extract Special K DLL files from the provided {0} file.", ".7z").c_str ( )
              });
              ret = false;
              break;
            }
          }

          retries = 0;

          while (! DeleteFileW (LR"(Version\SpecialK_DropInstall.7z)"))
          {
            Sleep (retry_interval_in_ms);

            if (++retries > 50)
            {
              PLOG_ERROR << "Failed to delete the 7z archive: " << SKIF_Util_GetErrorAsWStr ( );
              ret = false;
              break;
            }
          }
        }

        if (ret)
        {
          PLOG_INFO  << "The operation was successful.";

          UpgradeDLL (LR"(Version\SpecialK64.dll)");
          UpgradeDLL (LR"(Version\SpecialK32.dll)");

          DeleteFileW (LR"(Version\SpecialK64.dll)");
          DeleteFileW (LR"(Version\SpecialK32.dll)");
        }
        else
          PLOG_ERROR << "The operation was unsuccessful.";
      }

      else
      {
        SKIF_ImGui_InfoMessage (_("Unsupported Feature"),
       F_("SKIF cannot perform a drag-n-drop update because Special K {0} or newer is required.", "25.3.11"));
      }
    }

    // Images + URLs dropped anywhere but on a game: no game's cover to change
    else if (_GetCoverDropTarget ( ) == nullptr)
    {
      PLOG_INFO << "The drop was not on a game (its tile, its row, or the cover); nothing was changed.";

      ImGui::InsertNotification ({
        ImGuiToastType::Info, 5000,
        _("Nothing was changed"),
        "%s", _("Drop the image on a game to change its cover: on its cover, its tile, or its row in the list.")
      });
    }

    // Images + URLs: the cover of the game they were dropped on (its tile, its row, or the cover), selected or not
    else if (app_record_s* pTarget = _GetCoverDropTarget ( ); pTarget != nullptr && SaveGameCover (pTarget, dragDroppedFilePath, true))
    {
      // The shown cover: shows the "..." loading dots, and sets up the current cover to be released. Another game's
      //   tile keeps its thumbnail until the new cover is saved (OnCoverSaved reloads it).
      if (pTarget == pApp)
        _art.BeginSavingCover (pApp);

      // A child thread will post WM_SKIF_REFRESHCOVER once done
    }

    else {
      const char*       error_title =
        _("Unsupported file format");
      const std::string error_label =
        std::string (_("Add a game to the library:")) + "\n"
        "   *.exe\n"
        "   *.lnk\n"
        "   *.bat\n"
        "\n"
        "\n"
        + _("Change the cover of a game (drop the image on it):") + "\n"
        "   *.jpg\n"
      //"   *.jxr\n"
        "   *.png\n"
        "   *.webp\n"
      //"   *.tga\n"
        "   *.bmp\n"
        "   *.psd\n"
        "   *.gif\n"
      //"   *.tif\n"
        ;

      SKIF_ImGui_InfoMessage (error_title, error_label);
    }

    dragDroppedFilePath.clear();
  }


  // START FADE/DIM LOGIC

  // Every >15 ms, increase/decrease the cover fade effect (makes it frame rate independent)
  static DWORD timeLastTick;
  bool         incTick = false;

  // Fade in/out transition

  if (_registry.bFadeCovers)
  {
    // Cover cross-fade, and the Special K logo
    if (_art.StepFades (isBuiltIn, (current_time - timeLastTick > 15), incTick))
      coverFadeActive = true;

    // Fade in the games list (but only on the next frame)
    if (fAlphaList < 1.0f)
    {
      if (current_time - timeLastTick > 15)
      {
        fAlphaList += 0.05f;
        incTick     = true;
      }

      coverFadeActive = true;
    }

    // Fade in the loading labels while they are shown ("Loading games...", the cover's "...")
    for (library_fade_in_s* fade : { &fadeLoadingList, &fadeLoadingCover })
    {
      if (fade->lastFrame == ImGui::GetFrameCount ( ) && fade->alpha < 1.0f)
      {
        if (current_time - timeLastTick > 15)
        {
          fade->alpha = ImMin (1.0f, fade->alpha + 0.05f);
          incTick     = true;
        }

        coverFadeActive = true;
      }
    }
  }

  // Dim covers

  if (_registry.iDimCovers == 2)
  {
    if (isCoverHovered && fTint < 1.0f)
    {
      if (current_time - timeLastTick > 15)
      {
        fTint = fTint + 0.01f;
        incTick = true;
      }

      coverFadeActive = true;
    }

    else if (! isCoverHovered && fTint > fTintMin)
    {
      if (current_time - timeLastTick > 15)
      {
        fTint = fTint - 0.01f;
        incTick = true;
      }

      coverFadeActive = true;
    }
  }

  // Increment the tick
  if (incTick)
    timeLastTick = current_time;

  // END FADE/DIM LOGIC

  // A custom cover has been saved, or cover settings changed: reload the cover if it is the one shown
  if (_art.ProcessCoverRefresh ( ))
    update = true;

  // If we have changed mode, we need to reload the cover to ensure the proper resolution of it
  static bool
      lastLowResState  = (_registry._UseLowResCovers && ! _registry._UseLowResCoversHiDPIBypass);
  if (lastLowResState != (_registry._UseLowResCovers && ! _registry._UseLowResCoversHiDPIBypass) && uiCoverVisible && ! ImGui::IsAnyMouseDown ( ))
  {   lastLowResState  = (_registry._UseLowResCovers && ! _registry._UseLowResCoversHiDPIBypass);

    update    = true;
    _art.ForgetCover ( ); // Needed as otherwise SKIF would not reload the cover
  }

  // A game added through the AddGame= command line argument (WM_SKIF_REFRESHGAMES, or at launch): it is selected once
  //   a library that has it is swapped in, by making it the last selected game (as the Add Game popup does). Selecting
  //     it here would not last: it is not in the library shown yet, so the swap-in would reselect the last selected game
  extern uint32_t
      SelectNewSKIFGame;
  if (SelectNewSKIFGame > 0)
  {
    SetLastSelectedGame ({ app_record_s::Store::Custom, SelectNewSKIFGame });

    SelectNewSKIFGame = 0;
  }

  // In case of a device reset, unload all currently loaded textures
  if (invalidatedDevice == 1)
  {   invalidatedDevice  = 2;

    _art.ReleaseTextures   ( ); // Covers and game icons (the icons load again as they are drawn)
    _games.ReleaseTextures ( ); // Patreon and Special K logo
    _games.ReloadTextures  ( ); // Loads the Patreon and Special K logo again, in the background

    // Trigger a refresh of the cover
    _art.ReloadCover ( );
  }

  if (_registry.bLibrarySteam)
  {
    if (steamRunning)
      steamFallback = false;

    // appinfo is created by the library worker and handed over with the library (SwapInPopulatedGames), so on the
    //   first refresh it's null while the library is still empty. An empty library is still evaluated (as when the
    //   reader was created by PopulateGames ( )): LoadStoreDetails ( ) isn't called for it.
    else if (! steamFallback && (appinfo != nullptr || _games.GetApps ( ).empty ( )))
    {
      SK_RunOnce (PLOG_DEBUG << "[AppInfo Processing] Started processing games...");

      bool fallbackAvailable = true;

      for (auto& app : _games.GetApps())
      {
        // Steam: games whose appinfo.vdf data has not been parsed yet
        if (! app.second->HasPendingStoreDetails ( ))
          continue;

        //PLOG_DEBUG << "[AppInfo Processing] " << "[" << ImGui::GetFrameCount ( ) << "] Processing " << app.second.id << "...";
        // This rebuilds the launch configs of the game, which SKIF_LibRefreshWorker reads under the same lock
        {
          std::scoped_lock app_lock (_games.GetMutex());
          app.second->LoadStoreDetails ( );
        }

        fallbackAvailable = false;
        break;
      }

      steamFallback = fallbackAvailable;

      if (steamFallback)
        SK_RunOnce (PLOG_DEBUG << "[AppInfo Processing] Finished processing games!");
    }

#if 0
    if (SKIF_StatusBarHelp.empty() && SKIF_StatusBarText.empty())
    {
      SKIF_StatusBarText = "Debug: ";
      SKIF_StatusBarHelp = (steamRunning) ? "Steam client running" : (steamFallback) ? "Steam process fallback active" : "Steam process fallback disabled";
    }
#endif
  }
}
