#pragma once
#include <stores/generic_library2.h>
#include <stores/Steam/app_record.h>

// Special K Image Viewer (SKIV): its entry in the library, shown if SKIV.exe is in the same folder as SKIF's executable

constexpr const char* SKIF_SKIV_NAME   = "Special K Image Viewer";
constexpr const char* SKIF_SKIV_ALIAS  = "SKIV";
constexpr int         SKIF_SKIV_PINNED = 98; // Favorited by default, right after Special K (99)

bool SKIF_SKIV_IsAvailable (void);             // Whether SKIV.exe is in the same folder as SKIF's executable
bool SKIF_SKIV_HasChanged  (void);             // Whether that is no longer what it was when the library was populated last
std::wstring SKIF_SKIV_GetScreenshotsFolder (void); // The folder SKIV saves screenshots in (which may not exist), as set in SKIV; empty if unknown
void SKIF_SKIV_AddTo       (app_list_t& apps); // Library worker: adds the entry to the library, if it is available

struct app_record_skiv_s : app_record_store_s <app_record_skiv_s, app_record_s::Store::Custom>
{
  using app_record_store_s::app_record_store_s;

  // Always started directly, without Special K
  bool         PrefersInstantLaunch    (bool viaPlatform, launch_config_s* config) const override { UNREFERENCED_PARAMETER (viaPlatform); UNREFERENCED_PARAMETER (config); return true; }
  void         Launch                  (const launch_context_s& ctx) override;

  // Never shown as running, as it can be opened at any time (SKIV itself decides whether that is another instance)
  ProcessMatch MatchProcess            (const wchar_t* wszExeFile, const wchar_t* wszExePath, DWORD dwExePathLen) override { UNREFERENCED_PARAMETER (wszExeFile); UNREFERENCED_PARAMETER (wszExePath); UNREFERENCED_PARAMETER (dwExePathLen); return ProcessMatch::None; }

  // Artwork: the icon of the executable, and Special K's logo as the cover (IsBuiltIn)
  std::wstring GetStoreAssetDirectory  (void) const override;
  bool         HasStoreCover           (void) const override { return false; }

  // The version is read when the library is populated
  bool         HasSameLibraryData      (const app_record_s& other) const override { return (app_record_s::HasSameLibraryData (other) && ui.label_version == other.ui.label_version); }
};
