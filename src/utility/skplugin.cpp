#include <utility/skplugin.h>
#include <utility/sk_utility.h>
#include <utility/fsutil.h>
#include <utility/l10n.h>
#include <utility/games.h>
#include <tabs/library.h>
#include <stores/Steam/app_record.h>
#include <SKIF.h>
#include <utility/skif_imgui.h>
#include <fonts/fa_621.h>

#include <Windows.h>
#include <bcrypt.h>
#include <wincrypt.h>
#include <fstream>
#include <mutex>
#include <condition_variable>
#include <chrono>
#include <set>
#include <sstream>
#include <thread>
#include <deque>
#include <atomic>

#include <nlohmann/json.hpp>
#include <plog/Log.h>

// The LZMA SDK's 7z decoder (public domain)
#include <lzma/7z.h>
#include <lzma/7zAlloc.h>
#include <lzma/7zCrc.h>
#include <lzma/7zFile.h>

#pragma comment (lib, "bcrypt.lib")
#pragma comment (lib, "crypt32.lib")

// SKIF.cpp: set once SKIF is closing
extern std::atomic <bool> SKIF_Shutdown;

// library_details.cpp: resolves how Special K is set up for a game (global or local, its profile)
void UpdateInjectionStrategy (app_record_s* pApp, std::set <std::string> apptickets);


namespace fs = std::filesystem;

namespace
{

  struct manifest_s
  {
    std::wstring name;               // Folder name; letters, digits, _ - . only
    std::wstring title;              // Display name (the name when not given)
    std::wstring publisher;
    std::string  signing_key;        // Base64 of the public key's X and Y; empty: unsigned
    bool         game_scope = false; // "scope": "game"; else it is for every game
    struct game_s {
      std::string platform;          // The store: steam, xbox, epic, gog, ea, ubisoft, itch, custom
      std::string id;                // Its ID of the game (SKIF's persistent key: app ID, package name, AppName, ...)
      std::string exe;               // Or an executable's file name (any store, or with the store)
    };
    std::vector <game_s>
                 games;              // "games": what it is made for
  };

  // A copy of the plug-in's game found on this PC
  struct target_s
  {
    std::wstring game;               // "NieR:Automata (Steam)"
    fs::path     folder;             // <profile>\PlugIns\<name>
  };

  ///////////////////////////////////////////////////////////////////////////
  // Asking and telling the user, in the plug-in's window: the installer's threads post a prompt and wait for the
  //   answer, which the main thread draws
  ///////////////////////////////////////////////////////////////////////////

  struct prompt_s
  {
    enum class Kind { None, Confirm, Info, Warning, Error };

    Kind         kind      = Kind::None;
    std::string  text;                // UTF-8; a message, or (Confirm) the plug-in's title
    std::string  publisher;           // Confirm
    std::string  signing_key;         // Confirm; empty: unsigned
    std::vector <std::pair <std::string, std::string>>
                 targets;             // Confirm: the games, and the folder each goes into
    int          answer    = -1;      // -1 waiting; 0 no (or OK); 1 yes
  };

  std::mutex              prompt_mutex;
  std::condition_variable prompt_answered;
  prompt_s                prompt;     // The one shown; plug-ins are handled one at a time

  void wake_ui (void)
  {
    const HWND hWnd = (SKIF_ImGui_hWnd != NULL) ? SKIF_ImGui_hWnd : SKIF_Notify_hWnd;

    if (hWnd != NULL)
      PostMessage (hWnd, WM_NULL, 0x0, 0x0);
  }

  ///////////////////////////////////////////////////////////////////////////
  // The details: each step of the installer, which the window shows when switched to them, also written to SKIF.log.
  //   In English, as SKIF's log is
  ///////////////////////////////////////////////////////////////////////////

  struct detail_s
  {
    SYSTEMTIME     time  = { };
    plog::Severity level = plog::info;
    std::string    text;              // UTF-8
    int            mono  = -1;        // Whether Consolas has all of its characters (-1: not checked yet; main thread)
  };

  std::mutex              details_mutex;
  std::vector <detail_s>  details;

  bool                    details_shown  = false; // Main thread
  bool                    details_scroll = false; // Main thread: to the last one, once they are shown

  void detail (plog::Severity level, const std::wstring& text)
  {
    PLOG (level) << text;

    detail_s d;
    GetLocalTime (&d.time);
    d.level = level;
    d.text  = SK_WideCharToUTF8 (text);

    {
      std::scoped_lock lock (details_mutex);
      details.push_back (std::move (d));
    }

    wake_ui ( );
  }

  void detail (const std::wstring& text)
  {
    detail (plog::info, text);
  }

  std::wstring bytes (uintmax_t size)
  {
    return SK_FormatStringW (L"%llu bytes", static_cast <unsigned long long> (size));
  }

  // Shows the prompt, and waits for the user (the installer's threads); true if answered yes. Closing SKIF answers no
  bool ask (prompt_s p)
  {
    std::unique_lock lock (prompt_mutex);

    p.answer = -1;
    prompt   = std::move (p);
    wake_ui ( );

    while (prompt.answer < 0 && ! SKIF_Shutdown.load ( ))
      prompt_answered.wait_for (lock, std::chrono::milliseconds (250));

    const bool yes = (prompt.answer == 1);

    prompt = { };
    wake_ui ( );

    return yes;
  }

  void tell (prompt_s::Kind kind, const std::wstring& text)
  {
    prompt_s p;
    p.kind = kind;
    p.text = SK_WideCharToUTF8 (text);

    ask (std::move (p));
  }

  // Its contents, width wide; the caller holds prompt_mutex (main thread)
  void draw_prompt (float width)
  {
    using Kind = prompt_s::Kind;

    auto answer = [] (int value)
    {
      prompt.answer = value;
      prompt_answered.notify_all ( );
    };

    auto button_size = [] (const char* label)
    {
      return ImVec2 (std::max (80.0f * SKIF_ImGui_GlobalDPIScale,
                               ImGui::CalcTextSize (label, nullptr, true).x + ImGui::GetStyle ( ).FramePadding.x * 2.0f), 0.0f);
    };

    const float x0 = ImGui::GetCursorPosX ( );

    ImGui::PushTextWrapPos (x0 + width);

    if (prompt.kind == Kind::Confirm)
    {
      ImGui::PushStyleColor  (ImGuiCol_Text, ImGui::GetStyleColorVec4 (ImGuiCol_SKIF_TextCaption));
      ImGui::TextWrapped     ("%s", SK_FormatString (_("Install %s?"), prompt.text.c_str ( )).c_str ( ));
      ImGui::PopStyleColor   ( );

      SKIF_ImGui_Spacing ( );

      ImGui::TextWrapped     ("%s", SK_FormatString (_("Publisher: %s"), prompt.publisher.empty ( ) ? _("(not given)")
                                                                                                    : prompt.publisher.c_str ( )).c_str ( ));

      if (! prompt.signing_key.empty ( ))
      {
        ImGui::TextColored   (ImGui::GetStyleColorVec4 (ImGuiCol_SKIF_Success), ICON_FA_CIRCLE_CHECK);
        ImGui::SameLine      ( );
        ImGui::TextWrapped   ("%s", _("Signed"));
        SKIF_ImGui_SetHoverTip (SK_FormatString (_("Signing key: %s\nSpecial K only installs updates signed with the same key."),
                                                 prompt.signing_key.c_str ( )));
      }

      else
      {
        ImGui::TextColored   (ImGui::GetStyleColorVec4 (ImGuiCol_SKIF_Warning), ICON_FA_TRIANGLE_EXCLAMATION);
        ImGui::SameLine      ( );
        ImGui::TextWrapped   ("%s", _("Unsigned: nothing ties it to its publisher"));
      }

      SKIF_ImGui_Spacing ( );

      ImGui::TextWrapped     ("%s", _("For:"));

      // A few games fit; more scroll
      const float lines = static_cast <float> (std::min <size_t> (prompt.targets.size ( ), 3));

      ImGui::BeginChild ("###PlugInTargets", ImVec2 (width, lines * ImGui::GetTextLineHeightWithSpacing ( )), ImGuiChildFlags_None,
                         ImGuiWindowFlags_NoBackground);

      for (const auto& [game, folder] : prompt.targets)
      {
        ImGui::TextColored     (ImGui::GetStyleColorVec4 (ImGuiCol_SKIF_Info), ICON_FA_PUZZLE_PIECE);
        ImGui::SameLine        ( );
        ImGui::TextUnformatted (game.c_str ( ));
        SKIF_ImGui_SetHoverTip (SK_FormatString (_("Installs into %s"), folder.c_str ( )));
      }

      ImGui::EndChild ( );

      SKIF_ImGui_Spacing ( );

      const ImVec2 install = button_size (_("Install")),
                   cancel  = button_size (_("Cancel"));

      ImGui::SetCursorPosX (x0 + (width - install.x - cancel.x - ImGui::GetStyle ( ).ItemSpacing.x) / 2.0f);

      if (ImGui::Button (_("Install"), install))
        answer (1);

      ImGui::SameLine ( );

      if (ImGui::Button (_("Cancel"), cancel))
        answer (0);
    }

    else
    {
      const ImGuiCol color = (prompt.kind == Kind::Error)   ? ImGuiCol_SKIF_Failure :
                             (prompt.kind == Kind::Warning) ? ImGuiCol_SKIF_Warning :
                                                              ImGuiCol_SKIF_Success;
      const char*    icon  = (prompt.kind == Kind::Error)   ? ICON_FA_CIRCLE_XMARK  :
                             (prompt.kind == Kind::Warning) ? ICON_FA_TRIANGLE_EXCLAMATION :
                                                              ICON_FA_CIRCLE_CHECK;

      ImGui::TextColored   (ImGui::GetStyleColorVec4 (color), icon);
      ImGui::SameLine      ( );
      ImGui::TextWrapped   ("%s", prompt.text.c_str ( ));

      SKIF_ImGui_Spacing ( );

      const ImVec2 ok = button_size (_("OK"));

      ImGui::SetCursorPosX (x0 + (width - ok.x) / 2.0f);

      if (ImGui::Button (_("OK"), ok))
        answer (0);
    }

    ImGui::PopTextWrapPos ( );
  }

  ///////////////////////////////////////////////////////////////////////////
  // Files and hashes
  ///////////////////////////////////////////////////////////////////////////

  bool read_bytes (const fs::path& path, std::string& out)
  {
    std::ifstream f (path, std::ios::binary);

    if (! f)
      return false;

    std::stringstream ss;
    ss << f.rdbuf ( );
    out = ss.str ( );

    return true;
  }

  std::string trim (const std::string& s)
  {
    const size_t first = s.find_first_not_of (" \t\r\n");
    const size_t last  = s.find_last_not_of  (" \t\r\n");

    return (first == std::string::npos) ? std::string ( ) : s.substr (first, last - first + 1);
  }

  bool sha256 (const void* data, size_t len, uint8_t hash [32])
  {
    BCRYPT_ALG_HANDLE  hAlg  = nullptr;
    BCRYPT_HASH_HANDLE hHash = nullptr;

    bool ok =
      BCRYPT_SUCCESS (BCryptOpenAlgorithmProvider (&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0)) &&
      BCRYPT_SUCCESS (BCryptCreateHash            ( hAlg, &hHash, nullptr, 0, nullptr, 0, 0));

    // In pieces: BCryptHashData takes a ULONG length
    const auto* p    = static_cast <const UCHAR *> (data);
    size_t      left = len;

    while (ok && left > 0)
    {
      const ULONG chunk = static_cast <ULONG> (std::min <size_t> (left, 1u << 30));

      ok    = BCRYPT_SUCCESS (BCryptHashData (hHash, const_cast <PUCHAR> (p), chunk, 0));
      p    += chunk;
      left -= chunk;
    }

    ok = ok && BCRYPT_SUCCESS (BCryptFinishHash (hHash, hash, 32, 0));

    if (hHash != nullptr) BCryptDestroyHash            (hHash);
    if (hAlg  != nullptr) BCryptCloseAlgorithmProvider (hAlg, 0);

    return ok;
  }

  std::string to_hex (const uint8_t* bytes, size_t len)
  {
    static const char digits [] = "0123456789abcdef";

    std::string out;

    for (size_t i = 0; i < len; i++)
    {
      out += digits [bytes [i] >> 4];
      out += digits [bytes [i] & 0xF];
    }

    return out;
  }

  bool from_base64 (const std::string& in, std::vector <BYTE>& out)
  {
    DWORD len = 0;

    if (! CryptStringToBinaryA (in.c_str ( ), static_cast <DWORD> (in.length ( )), CRYPT_STRING_BASE64, nullptr, &len, nullptr, nullptr))
      return false;

    out.resize (len);

    return CryptStringToBinaryA (in.c_str ( ), static_cast <DWORD> (in.length ( )), CRYPT_STRING_BASE64, out.data ( ), &len, nullptr, nullptr) != FALSE;
  }

  // ECDSA P-256, as Special K checks it. public_key_b64: the key's X and Y (32 bytes each); signature_b64: r and s
  bool verify (const uint8_t hash [32], const std::string& signature_b64, const std::string& public_key_b64)
  {
    std::vector <BYTE> key, sig;

    if (! from_base64 (trim (public_key_b64), key) || key.size ( ) != 64 ||
        ! from_base64 (trim (signature_b64),  sig) || sig.size ( ) != 64)
      return false;

    std::vector <BYTE> blob (sizeof (BCRYPT_ECCKEY_BLOB) + 64);

    auto* header = reinterpret_cast <BCRYPT_ECCKEY_BLOB *> (blob.data ( ));
    header->dwMagic = BCRYPT_ECDSA_PUBLIC_P256_MAGIC;
    header->cbKey   = 32;

    memcpy (blob.data ( ) + sizeof (BCRYPT_ECCKEY_BLOB), key.data ( ), 64);

    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_KEY_HANDLE hKey = nullptr;

    bool ok =
      BCRYPT_SUCCESS (BCryptOpenAlgorithmProvider (&hAlg, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0)) &&
      BCRYPT_SUCCESS (BCryptImportKeyPair ( hAlg, nullptr, BCRYPT_ECCPUBLIC_BLOB, &hKey,
                                              blob.data ( ), static_cast <ULONG> (blob.size ( )), 0 ));

    ok = ok &&
      BCRYPT_SUCCESS (BCryptVerifySignature ( hKey, nullptr, const_cast <PUCHAR> (hash), 32,
                                                sig.data ( ), static_cast <ULONG> (sig.size ( )), 0 ));

    if (hKey != nullptr) BCryptDestroyKey             (hKey);
    if (hAlg != nullptr) BCryptCloseAlgorithmProvider (hAlg, 0);

    return ok;
  }

  ///////////////////////////////////////////////////////////////////////////
  // The package
  ///////////////////////////////////////////////////////////////////////////

  bool is_7z (const std::string& data)
  {
    static const char sevenzip [] = { '7', 'z', '\xBC', '\xAF', '\x27', '\x1C' };

    return data.size ( ) > 6 && memcmp (data.data ( ), sevenzip, 6) == 0;
  }

  // Unpacks a 7z into a new folder; refuses names that would land outside it. verbose: each file goes to the details
  bool unpack (const fs::path& archive, const fs::path& to, std::wstring& why, bool verbose = false)
  {
    static std::once_flag crc_table;
    std::call_once (crc_table, [] { CrcGenerateTable ( ); });

    ISzAlloc      alloc      = { SzAlloc,     SzFree     },
                  alloc_temp = { SzAllocTemp, SzFreeTemp };
    CFileInStream arc_stream = { };
    CLookToRead   look       = { };

    FileInStream_CreateVTable (&arc_stream);
    LookToRead_CreateVTable   (&look, False);

    look.realStream = &arc_stream.s;
    LookToRead_Init (&look);

    if (InFile_OpenW (&arc_stream.file, archive.c_str ( )) != 0)
    {
      why = L"The file cannot be opened.";
      return false;
    }

    CSzArEx arc;
    SzArEx_Init (&arc);

    bool ok = (SzArEx_Open (&arc, &look.s, &alloc, &alloc_temp) == SZ_OK);

    if (! ok)
      why = L"It is not a valid 7z archive.";

    else if (verbose)
      detail (SK_FormatStringW (L"The package holds %u entries:", arc.NumFiles));

    UInt32 block_index = 0xFFFFFFFF; // Kept between extractions, as the SDK wants
    Byte*  out_buffer  = nullptr;
    size_t out_size    = 0;

    std::error_code ec;

    for (UInt32 i = 0; ok && i < arc.NumFiles; i++)
    {
      std::vector <UInt16> name_buf (SzArEx_GetFileNameUtf16 (&arc, i, nullptr) + 1, 0);
      SzArEx_GetFileNameUtf16 (&arc, i, name_buf.data ( ));

      const fs::path name = fs::path (reinterpret_cast <const wchar_t*> (name_buf.data ( ))).lexically_normal ( );

      // Any root counts, not only a drive: to / "\x" (or "/x", as an archive made on Linux holds it) is x at the root
      //   of the drive the folder is on
      if (name.empty ( ) || name.has_root_path ( ) || *name.begin ( ) == L"..")
      {
        why = L"The package holds a file outside its own folder: " + name.wstring ( );
        ok  = false;
        break;
      }

      const fs::path path = to / name;

      if (SzArEx_IsDir (&arc, i))
      {
        fs::create_directories (path, ec);
        continue;
      }

      size_t offset = 0, size = 0;

      if (SzArEx_Extract (&arc, &look.s, i, &block_index, &out_buffer, &out_size,
                          &offset, &size, &alloc, &alloc_temp) != SZ_OK)
      {
        why = L"The package cannot be unpacked: " + name.wstring ( );
        ok  = false;
        break;
      }

      fs::create_directories (path.parent_path ( ), ec);

      std::ofstream f (path, std::ios::binary);

      if (! f || ! f.write (reinterpret_cast <const char*> (out_buffer + offset), size))
      {
        why = L"Cannot write " + path.wstring ( );
        ok  = false;
      }

      else if (verbose)
        detail (L"  " + name.wstring ( ) + L" (" + bytes (size) + L")");
    }

    IAlloc_Free (&alloc, out_buffer);
    SzArEx_Free (&arc, &alloc);
    File_Close  (&arc_stream.file);

    return ok;
  }

  bool valid_name (const std::wstring& name)
  {
    if (name.empty ( ) || name.length ( ) > 64)
      return false;

    for (const wchar_t ch : name)
    {
      if (! (iswalnum (ch) || ch == L'_' || ch == L'-' || ch == L'.'))
        return false;
    }

    return true;
  }

  bool read_manifest (const std::string& text, manifest_s& m)
  {
    const nlohmann::json j = nlohmann::json::parse (text, nullptr, false);

    if (j.is_discarded ( ) || ! j.is_object ( ))
      return false;

    auto string_of = [] (const nlohmann::json& o, const char* key) -> std::string
    {
      const auto it = o.find (key);
      return (it != o.end ( ) && it->is_string ( )) ? it->get <std::string> ( ) : std::string ( );
    };

    m.name       = SK_UTF8ToWideChar (string_of (j, "name"));
    m.title      = SK_UTF8ToWideChar (string_of (j, "title"));
    m.publisher  = SK_UTF8ToWideChar (string_of (j, "publisher"));
    m.game_scope = (_stricmp (string_of (j, "scope").c_str ( ), "game") == 0);

    if (const auto update = j.find ("update"); update != j.end ( ) && update->is_object ( ))
      m.signing_key = string_of (*update, "signing_key");

    if (const auto games = j.find ("games"); games != j.end ( ) && games->is_array ( ))
    {
      for (const auto& game : *games)
      {
        if (game.is_object ( ))
          m.games.push_back ({ string_of (game, "platform"), string_of (game, "id"), string_of (game, "exe") });
      }
    }

    if (! valid_name (m.name))
      return false;

    if (m.title.empty ( ))
      m.title = m.name;

    return true;
  }

  // What plugin.json says, to the details
  void detail_manifest (const manifest_s& m)
  {
    detail (L"plugin.json: " + m.title + L" (" + m.name + L"), " + (m.publisher.empty ( ) ? L"no publisher given"
                                                                                          : L"published by " + m.publisher));

    if (! m.game_scope)
      detail (L"It is made for every game.");

    else
    {
      detail (m.games.empty ( ) ? L"It is made for a game, but names none." : L"It is made for:");

      for (const auto& game : m.games)
      {
        std::wstring what;

        if (! game.platform.empty ( )) what += L"store "      + SK_UTF8ToWideChar (game.platform);
        if (! game.id      .empty ( )) what += (what.empty ( ) ? L"" : L", ") + std::wstring (L"ID ")         + SK_UTF8ToWideChar (game.id);
        if (! game.exe     .empty ( )) what += (what.empty ( ) ? L"" : L", ") + std::wstring (L"executable ") + SK_UTF8ToWideChar (game.exe);

        detail (L"  " + (what.empty ( ) ? std::wstring (L"(an entry that names nothing)") : what));
      }
    }

    if (m.signing_key.empty ( ))
      detail (plog::warning, L"It is unsigned: nothing ties it to its publisher, and its files are not checked.");
    else
      detail (L"Its signing key: " + SK_UTF8ToWideChar (m.signing_key));
  }

  // files.sha256 lists every file of the package, and files.sig signs that list
  bool verify_package (const fs::path& dir, const std::string& key, std::wstring& why)
  {
    std::string list, sig;

    if (! read_bytes (dir / L"files.sha256", list) || ! read_bytes (dir / L"files.sig", sig))
    {
      why = L"The package has no files.sha256 / files.sig.";
      return false;
    }

    uint8_t hash [32];
    sha256 (list.data ( ), list.size ( ), hash);

    if (! verify (hash, sig, key))
    {
      why = L"The package's signature does not match its signing key.";
      return false;
    }

    detail (L"files.sig: the signature of files.sha256 matches the signing key.");

    std::istringstream lines (list);
    std::string        line;
    size_t             listed = 0;

    while (std::getline (lines, line))
    {
      line = trim (line);

      if (line.empty ( ))
        continue;

      const size_t sp = line.find (' ');

      if (sp == std::string::npos)
        continue;

      std::string file = trim (line.substr (sp + 1));

      if (! file.empty ( ) && file [0] == '*')
        file.erase (0, 1);

      std::string data;
      uint8_t     file_hash [32];

      if (! read_bytes (dir / SK_UTF8ToWideChar (file), data) || ! sha256 (data.data ( ), data.size ( ), file_hash) ||
          _stricmp (to_hex (file_hash, 32).c_str ( ), line.substr (0, sp).c_str ( )) != 0)
      {
        why = L"The package's file " + SK_UTF8ToWideChar (file) + L" does not match files.sha256.";
        return false;
      }

      detail (L"  " + SK_UTF8ToWideChar (file) + L": matches files.sha256");

      ++listed;
    }

    // Everything in the package must be listed (and so signed)
    std::error_code ec;
    size_t          present = 0;

    for (const auto& e : fs::recursive_directory_iterator (dir, ec))
    {
      if (e.is_regular_file (ec) && e.path ( ).filename ( ) != L"files.sha256" && e.path ( ).filename ( ) != L"files.sig")
        ++present;
    }

    if (present != listed)
    {
      why = L"The package holds files that files.sha256 does not list.";
      return false;
    }

    detail (SK_FormatStringW (L"All %zu files of the package are listed in files.sha256, and match it.", listed));

    return true;
  }

  ///////////////////////////////////////////////////////////////////////////
  // Where the plug-in goes: SKIF's library
  ///////////////////////////////////////////////////////////////////////////

  std::wstring lower (std::wstring s)
  {
    for (auto& ch : s) ch = towlower (ch);
    return s;
  }

  // plugin.json's store against the record's (SKIF's names: Steam, Xbox, Epic, GOG, EA, Ubisoft, itch.io, Custom)
  bool same_store (const std::string& platform, const app_record_s& app)
  {
    if (_stricmp (platform.c_str ( ), app.store_utf8.c_str ( )) == 0)
      return true;

    return (_stricmp (platform.c_str ( ), "itch") == 0 && app.store == app_record_s::Store::itch);
  }

  bool has_executable (const app_record_s& app, const std::string& exe)
  {
    const std::wstring wexe = SK_UTF8ToWideChar (exe);

    for (const auto& [_, lc] : app.launch_configs)
    {
      if (_wcsicmp (fs::path (lc.getExecutableFullPath ( )).filename ( ).c_str ( ), wexe.c_str ( )) == 0)
        return true;
    }

    return false;
  }

  // A game of the library the plug-in is made for: its store and ID (as SKIF keys the game), and/or an executable.
  //   by_exe false: only the store and ID (whether the game may be one, before its launch configs are read)
  bool made_for (const manifest_s& m, const app_record_s& app, bool by_exe = true)
  {
    if (app.id == 0 || ! app._status.installed || app.IsBuiltIn ( ))
      return false;

    for (const auto& game : m.games)
    {
      if (game.id.empty ( ) && game.exe.empty ( ))
        continue;

      if (! game.platform.empty ( ) && ! same_store (game.platform, app))
        continue;

      if (! game.id.empty ( ) && _stricmp (game.id.c_str ( ), app.GetPersistentKey ( ).c_str ( )) != 0)
        continue;

      if (by_exe && ! game.exe.empty ( ) && ! has_executable (app, game.exe))
        continue;

      return true;
    }

    return false;
  }

  // Where Special K loads a game's plug-ins from, as SKIF sets the game up (UpdateInjectionStrategy, as the library
  //   shows it): the profile of a global (or centralized) install, and the game's folder of a local one; any launch
  //   config may have its own. Run on a copy of the record
  void add_targets (app_record_s& app, const manifest_s& m, const std::set <std::string>& apptickets,
                    std::vector <target_s>& targets)
  {
    static SKIF_CommonPathsCache& _path_cache = SKIF_CommonPathsCache::GetInstance ( );

    UpdateInjectionStrategy (&app, apptickets);

    const std::wstring name  = SK_UTF8ToWideChar (app.names.normal);
    const std::wstring store = SK_UTF8ToWideChar (app.store_utf8);

    const fs::path profile =
      app.specialk.profile_dir.empty ( ) ? fs::path ( )
                                         : fs::path (_path_cache.specialk_userdata) / L"Profiles" / app.specialk.profile_dir;

    auto add = [&] (const app_record_s::sk_install_state_s& state)
    {
      const bool local = (state.config.type == ConfigType::Localized && ! state.config.root_dir.empty ( ));

      const fs::path root = local ? fs::path (state.config.root_dir) : profile;

      if (root.empty ( ))
      {
        detail (plog::warning, L"No profile folder of Special K for " + name + L" (" + store + L"), so it cannot be installed for it.");
        return;
      }

      const fs::path folder = root / L"PlugIns" / m.name;

      for (const auto& target : targets)
      {
        if (_wcsicmp (target.folder.lexically_normal ( ).c_str ( ), folder.lexically_normal ( ).c_str ( )) == 0)
          return;
      }

      targets.push_back ({ local ? SK_FormatStringW (W_("%ws (%ws, local Special K)"), name.c_str ( ), store.c_str ( ))
                                 : name + L" (" + store + L")",
                           folder });
    };

    add (app.specialk.injection);

    for (const auto& [_, lc] : app.launch_configs)
      add (lc.injection);
  }

  ///////////////////////////////////////////////////////////////////////////
  // Installing
  ///////////////////////////////////////////////////////////////////////////

  // The signing key of the copy already installed in a folder; empty if none, or unsigned
  std::string installed_key (const fs::path& folder)
  {
    std::string text;
    manifest_s  m;

    if (read_bytes (folder / L"plugin.json", text) && read_manifest (text, m))
      return m.signing_key;

    return { };
  }

  // Copies an unpacked package over the plug-in's folder (as Special K does)
  bool install_files (const fs::path& from, const fs::path& to, std::wstring& why)
  {
    std::error_code ec;
    fs::create_directories (to, ec);

    for (const auto& e : fs::recursive_directory_iterator (from, ec))
    {
      if (! e.is_regular_file (ec))
        continue;

      const fs::path rel = e.path ( ).lexically_relative (from);

      if (rel == L"files.sha256" || rel == L"files.sig")
        continue;

      fs::create_directories ((to / rel).parent_path ( ), ec);

      if (! fs::copy_file (e.path ( ), to / rel, fs::copy_options::overwrite_existing, ec))
      {
        why = L"Cannot write " + (to / rel).wstring ( ) + L": " + SK_UTF8ToWideChar (ec.message ( ));
        return false;
      }

      detail (L"  Copied " + rel.wstring ( ));
    }

    return true;
  }

  // Copies of the plug-in still waiting in the Inbox: installed now, so Special K would otherwise ask about them again
  void remove_queued (const fs::path& inbox, const std::wstring& name)
  {
    std::error_code ec;

    for (const auto& e : fs::directory_iterator (inbox, ec))
    {
      if (! e.is_regular_file (ec) || _wcsicmp (e.path ( ).extension ( ).c_str ( ), L".skplugin") != 0)
        continue;

      std::string data, text;
      manifest_s  m;

      if (! read_bytes (e.path ( ), data))
        continue;

      bool same = false;

      if (is_7z (data))
      {
        const fs::path tmp = fs::temp_directory_path (ec) / SK_FormatStringW (L"SKIF-PlugIn-%u-q", GetCurrentProcessId ( ));
        std::wstring   why;

        same = unpack (e.path ( ), tmp, why) && read_bytes (tmp / L"plugin.json", text) && read_manifest (text, m) &&
               _wcsicmp (m.name.c_str ( ), name.c_str ( )) == 0;

        fs::remove_all (tmp, ec);
      }

      else
        same = read_manifest (data, m) && _wcsicmp (m.name.c_str ( ), name.c_str ( )) == 0;

      if (same)
      {
        detail (L"Removing the copy that waited in the inbox for Special K: " + e.path ( ).wstring ( ));
        fs::remove (e.path ( ), ec);
      }
    }
  }

  // Leaves the file for Special K: the old way, for what SKIF cannot install itself
  UINT queue (const fs::path& file, const fs::path& inbox, const manifest_s* m, const std::wstring& note)
  {
    std::error_code ec;
    fs::create_directories (inbox, ec);

    const std::wstring title = (m != nullptr) ? m->title : file.filename ( ).wstring ( );

    // Named after the plug-in, not the downloaded file ("FAR (1).skplugin"), so opening a newer
    //   download of it replaces the one still waiting
    const fs::path target =
      inbox / ((m != nullptr) ? m->name + L".skplugin" : file.filename ( ).wstring ( ));

    detail (L"Leaving it for Special K: copying it into its plug-in inbox, as " + target.wstring ( ));

    if (! fs::copy_file (file, target, fs::copy_options::overwrite_existing, ec))
    {
      detail (plog::error, L"Could not copy it: " + SK_UTF8ToWideChar (ec.message ( )));

      tell (prompt_s::Kind::Error, SK_FormatStringW (W_("%ws could not be copied to\n%ws"), title.c_str ( ), inbox.c_str ( )));
      return 1;
    }

    detail (L"Done: Special K asks whether to install it the next time a game it is made for starts.");

    std::wstring message =
      SK_FormatStringW (W_("%ws is ready to install.\n\n"
                           "Special K asks whether to install it the next time you start a game it is made for."),
                        title.c_str ( ));

    if (! note.empty ( ))
      message = note + L"\n\n" + message;

    tell (note.empty ( ) ? prompt_s::Kind::Info : prompt_s::Kind::Warning, message);

    return 0;
  }
}

namespace
{
  // An opened .skplugin, on its way through the steps below
  struct request_s
  {
    fs::path                 file;
    fs::path                 unpacked;           // Temporary
    manifest_s               m;
    std::vector <std::shared_ptr <app_record_s>>
                             games;              // Copies of the library's records of the games it is for
    std::set <std::string>   apptickets;
    std::atomic <int>        state = 0;          // 0 queued, 1 checking, 2 checked (a package), 3 installing; done: removed
    bool                     waiting = false;    // For the library (main thread)

   ~request_s (void) { std::error_code ec; if (! unpacked.empty ( )) fs::remove_all (unpacked, ec); }
  };

  const fs::path inbox_folder (void)
  {
    static SKIF_CommonPathsCache& _path_cache = SKIF_CommonPathsCache::GetInstance ( );

    return fs::path (_path_cache.specialk_userdata) / LR"(PlugIns\Inbox)";
  }

  // Step 1 (any thread): a package is unpacked and checked; a pointer, which downloads the plug-in, is left to
  //   Special K. False if done with it
  bool check (request_s& r)
  {
    std::string data;

    if (! read_bytes (r.file, data) || data.empty ( ))
    {
      detail (plog::error, L"The file cannot be read, or is empty.");

      tell (prompt_s::Kind::Error, W_("The Special K plug-in file could not be found."));
      return false;
    }

    detail (L"Read the file: " + bytes (data.size ( )));

    if (! is_7z (data))
    {
      detail (L"It is not a 7z package, so it is a pointer: a plugin.json that names where the plug-in downloads from.");

      const bool known = read_manifest (data, r.m);

      if (known)
        detail_manifest (r.m);
      else
        detail (plog::warning, L"It is not a valid plugin.json.");

      queue (r.file, inbox_folder ( ), known ? &r.m : nullptr, L"");
      return false;
    }

    std::error_code ec;
    std::wstring    why;
    std::string     text;

    r.unpacked = fs::temp_directory_path (ec) / SK_FormatStringW (L"SKIF-PlugIn-%u-%llu", GetCurrentProcessId ( ), GetTickCount64 ( ));

    detail (L"It is a 7z package. Unpacking it into " + r.unpacked.wstring ( ));

    if (! unpack (r.file, r.unpacked, why, true) || ! read_bytes (r.unpacked / L"plugin.json", text) || ! read_manifest (text, r.m))
    {
      detail (plog::error, L"Cannot install it: " + (why.empty ( ) ? std::wstring (L"it has no valid plugin.json.") : why));

      tell (prompt_s::Kind::Error, SK_FormatStringW (W_("This plug-in package cannot be installed.\n\n%ws\n\n%ws"),
                                                     r.file.c_str ( ), why.empty ( ) ? W_("It has no valid plugin.json.") : why.c_str ( )));
      return false;
    }

    detail_manifest (r.m);

    if (! r.m.signing_key.empty ( ) && ! verify_package (r.unpacked, r.m.signing_key, why))
    {
      detail (plog::error, L"Not installing it: " + why);

      tell (prompt_s::Kind::Error, SK_FormatStringW (W_("%ws was not installed.\n\n%ws"), r.m.title.c_str ( ), why.c_str ( )));
      return false;
    }

    return true;
  }

  // Step 2 (main thread, once the library is in): copies of the records of the games it is for
  void find_games (request_s& r)
  {
    static SKIF_GamingCollection& _games = SKIF_GamingCollection::Get ( );

    r.apptickets = _games.GetAppTickets ( );

    if (! r.m.game_scope)
      return;

    detail (SK_FormatStringW (L"The library is in, with %zu entries. Looking for the games it is made for:", _games.GetApps ( ).size ( )));

    for (const auto& [_, app] : _games.GetApps ( ))
    {
      if (app == nullptr || ! made_for (r.m, *app, false))
        continue;

      const std::wstring game = SK_UTF8ToWideChar (app->names.normal + " (" + app->store_utf8 + ", " + app->GetPersistentKey ( ) + ")");

      // Its launch configs, which the library tab reads for a game once it is shown (Steam: from appinfo.vdf): the
      //   executables, and where Special K is installed locally
      if (app->HasPendingStoreDetails ( ))
      {
        std::scoped_lock app_lock (_games.GetMutex ( ));
        app->LoadStoreDetails ( );
      }

      if (made_for (r.m, *app))
      {
        detail (L"  Found " + game);
        r.games.push_back (std::shared_ptr <app_record_s> (app->Clone ( )));
      }

      else
        detail (L"  Not " + game + L": it has none of the executables the plug-in is made for");
    }

    detail (SK_FormatStringW (L"Found %zu of its games in the library.", r.games.size ( )));
  }

  // Step 3 (any thread): where it goes, asking once, and installing
  void install (request_s& r)
  {
    std::vector <target_s> targets;

    if (! r.m.game_scope)
    {
      static SKIF_CommonPathsCache& _path_cache = SKIF_CommonPathsCache::GetInstance ( );

      targets.push_back ({ W_("every game"), fs::path (_path_cache.specialk_userdata) / LR"(PlugIns\ThirdParty)" / r.m.name });
    }

    else
    {
      for (auto& game : r.games)
        add_targets (*game, r.m, r.apptickets, targets);

      // Not in the library: Special K installs it when a game it is made for starts
      if (targets.empty ( ))
      {
        detail (plog::warning, L"It cannot be installed for any game of the library.");

        queue (r.file, inbox_folder ( ), &r.m, r.m.games.empty ( ) ? L""
                 : SK_FormatStringW (W_("SKIF found none of the games %ws is made for in its library."), r.m.title.c_str ( )));
        return;
      }
    }

    detail (L"Where it goes:");

    for (const auto& target : targets)
      detail (L"  " + target.game + L": " + target.folder.wstring ( ));

    // A different signing key than the copy already installed: Special K would no longer trust its updates
    for (const auto& target : targets)
    {
      std::error_code ec;

      if (! fs::exists (target.folder / L"plugin.json", ec))
        continue;

      const std::string old_key = installed_key (target.folder);

      if (! old_key.empty ( ) && old_key != r.m.signing_key)
      {
        detail (plog::error, L"Not installing it: the copy installed in " + target.folder.wstring ( ) +
                             L" is signed with another key (" + SK_UTF8ToWideChar (old_key) + L").");

        tell (prompt_s::Kind::Error, SK_FormatStringW (W_("%ws was not installed.\n\n"
                                                          "The copy installed in\n%ws\nis signed with another key, so this one might not come from the same publisher."),
                                                       r.m.title.c_str ( ), target.folder.c_str ( )));
        return;
      }

      detail (L"Already installed in " + target.folder.wstring ( ) + (old_key.empty ( ) ? L" (unsigned): replacing it."
                                                                                       : L", signed with the same key: replacing it."));
    }

    // Ask once
    prompt_s confirm;
    confirm.kind        = prompt_s::Kind::Confirm;
    confirm.text        = SK_WideCharToUTF8 (r.m.title);
    confirm.publisher   = SK_WideCharToUTF8 (r.m.publisher);
    confirm.signing_key = r.m.signing_key;

    for (const auto& target : targets)
      confirm.targets.emplace_back (SK_WideCharToUTF8 (target.game), SK_WideCharToUTF8 (target.folder.wstring ( )));

    detail (L"Asking whether to install it...");

    if (! ask (std::move (confirm)))
    {
      detail (L"Not installing it: the answer was no (or the window was closed).");
      return;
    }

    detail (L"The answer was yes.");

    std::wstring why;

    for (const auto& target : targets)
    {
      detail (L"Installing it into " + target.folder.wstring ( ));

      if (! install_files (r.unpacked, target.folder, why))
      {
        detail (plog::error, L"Could not install it: " + why);

        tell (prompt_s::Kind::Error, SK_FormatStringW (W_("%ws was not installed.\n\n%ws\n\nIf the game is running, close it and open the file again."),
                                                       r.m.title.c_str ( ), why.c_str ( )));
        return;
      }
    }

    remove_queued (inbox_folder ( ), r.m.name);

    detail (SK_FormatStringW (L"Installed %ws from %ws.", r.m.title.c_str ( ), r.file.c_str ( )));

    tell (prompt_s::Kind::Info, r.m.game_scope
                                  ? SK_FormatStringW (W_("%ws is installed. It loads the next time you start the game."), r.m.title.c_str ( ))
                                  : SK_FormatStringW (W_("%ws is installed for every game.\n\n"
                                                         "Turn it on for a game in Special K's control panel, under Plug-Ins."), r.m.title.c_str ( )));
  }

  // The plug-ins opened; main thread
  std::deque <std::shared_ptr <request_s>> pending;

  // The library is in (the full one, not only the stores scanned first): start it, and swap it in, if nothing has
  //   yet (the library tab does that when it is shown). Main thread
  bool library_ready (void)
  {
    static SKIF_GamingCollection& _games = SKIF_GamingCollection::Get ( );

    if (_games.HasPopulatedOnce ( ) && ! _games.IsPopulating ( ))
      return true;

    if (! _games.HasPopulatedOnce ( ))
    {
      if (! _games.IsPopulating ( ))
      {
        SKIF_Library_CheckStores ( ); // Sets the stores up, as the library tab does first
        _games.PopulateGames     ( );
      }

      else if (_games.IsPopulateFinished ( ))
        _games.SwapInPopulatedGames ( );
    }

    return false;
  }
}

void
SKIF_PlugIn_Queue (const fs::path& file)
{
  detail (L"Opening the Special K plug-in " + file.wstring ( ));

  auto r  = std::make_shared <request_s> ( );
  r->file = file;

  pending.push_back (r);
}

void
SKIF_PlugIn_ProcessPending (void)
{
  if (pending.empty ( ))
    return;

  auto r = pending.front ( );

  switch (r->state.load ( ))
  {
    case 0: // Checked on a thread of its own, as it unpacks the package
      r->state = 1;

      std::thread ([r] {
        SKIF_Util_SetThreadDescription (GetCurrentThread ( ), L"SKIF_PlugIn_Check");

        if (check (*r))
          r->state = 2;
        else
          r->state = 4;

        wake_ui ( ); // Wakes the main loop
      }).detach ( );
      break;

    case 2: // Checked: its games, once the library is in, then installing on a thread of its own (it asks)
      if (! library_ready ( ))
      {
        if (! r->waiting && r->m.game_scope)
          detail (L"Waiting for the library to load, to find its games in...");

        r->waiting = true;
        break;
      }

      find_games (*r);
      r->state = 3;

      std::thread ([r] {
        SKIF_Util_SetThreadDescription (GetCurrentThread ( ), L"SKIF_PlugIn_Install");

        install (*r);
        r->state = 4;

        wake_ui ( );
      }).detach ( );
      break;

    case 4: // Done: the next one
      pending.pop_front ( );
      break;

    default: // Being checked or installed
      break;
  }
}

bool
SKIF_PlugIn_IsPending (void)
{
  return ! pending.empty ( );
}

void
SKIF_PlugIn_Shutdown (void)
{
  if (pending.empty ( ))
    return;

  PLOG_INFO << "Exiting while a plug-in is handled: waiting for its threads to let go of it, so what was unpacked is removed...";

  // What is asked is answered no once SKIF_Shutdown is set (see ask); an install that was answered yes finishes copying
  prompt_answered.notify_all ( );

  const auto deadline = std::chrono::steady_clock::now ( ) + std::chrono::seconds (5);

  while (! pending.empty ( ))
  {
    // A thread of its own still holds it: wait for it (letting go of it there could leave the process ended first)
    if (pending.front ( ).use_count ( ) > 1)
    {
      if (std::chrono::steady_clock::now ( ) > deadline)
      {
        PLOG_WARNING << "A plug-in's threads did not finish in time; what it unpacked may be left in the temporary folder.";
        break;
      }

      Sleep (25);
      continue;
    }

    pending.pop_front ( ); // Its destructor removes what it unpacked
  }
}

namespace
{
  // The details of each step, as a list that follows the last one (while scrolled to the end), with what the installer
  //   asks (or tells) one click away, and a button that copies them all. Main thread
  // Whether Consolas has every character of text (UTF-8); if not (e.g. a Japanese name), SKIF's own font draws it
  bool in_consolas (const std::string& text)
  {
    if (fontConsolas == nullptr)
      return false;

    const char* s   = text.c_str ( );
    const char* end = s + text.size ( );

    while (s < end)
    {
      unsigned int c = 0;
      s += ImTextCharFromUtf8 (&c, s, end);

      if (c >= 0x80 && (c > IM_UNICODE_CODEPOINT_MAX || ! fontConsolas->IsGlyphInFont (static_cast <ImWchar> (c))))
        return false;
    }

    return true;
  }

  void draw_details (void)
  {
    const ImGuiStyle& style = ImGui::GetStyle ( );

    // Consolas, as the changelog: at its own size, rounded down to whole pixels at the current DPI scale
    const float fontScale        = style.FontScaleMain * style.FontScaleDpi;
    const float fontConsolasSize = (fontConsolas != nullptr && fontScale > 0.0f) ? ImFloor (fontConsolas->LegacySize * fontScale) / fontScale : 0.0f;

    bool waiting = false;

    {
      std::scoped_lock lock (prompt_mutex);
      waiting = (prompt.kind != prompt_s::Kind::None && prompt.answer < 0);
    }

    std::scoped_lock lock (details_mutex);

    static size_t
        shown = 0;   // How many there were last frame

    // Always with its scrollbar: else the lines are wrapped wider until the list outgrows the view, and re-wrapped (taller)
    //   once the scrollbar appears, which leaves scrolling to the end a few lines short of it
    ImGui::BeginChild ("###PlugInDetails", ImVec2 (0.0f, -ImGui::GetFrameHeightWithSpacing ( )),
                       ImGuiChildFlags_FrameStyle, ImGuiWindowFlags_AlwaysVerticalScrollbar);

    const bool at_end = (ImGui::GetScrollY ( ) >= ImGui::GetScrollMaxY ( ) - 1.0f);

    for (auto& d : details)
    {
      const ImGuiCol color = (d.level <= plog::error)   ? ImGuiCol_SKIF_Failure :
                             (d.level == plog::warning) ? ImGuiCol_SKIF_Warning :
                                                          ImGuiCol_SKIF_TextBase;

      // The whole line in one font, so the time and the text share a baseline
      if (d.mono < 0)
          d.mono = in_consolas (d.text) ? 1 : 0;

      if (d.mono)
        ImGui::PushFont (fontConsolas, fontConsolasSize);

      ImGui::TextColored (ImGui::GetStyleColorVec4 (ImGuiCol_TextDisabled), "%02u:%02u:%02u.%03u",
                          d.time.wHour, d.time.wMinute, d.time.wSecond, d.time.wMilliseconds);
      ImGui::SameLine    ( );

      // Wrapped lines start below the first one, not below the time
      ImGui::PushStyleColor (ImGuiCol_Text, ImGui::GetStyleColorVec4 (color));
      ImGui::TextWrapped    ("%s", d.text.c_str ( ));
      ImGui::PopStyleColor  ( );

      if (d.mono)
        ImGui::PopFont ( );
    }

    if (details.size ( ) != shown || details_scroll)
    {
      if (at_end || details_scroll)
        ImGui::SetScrollHereY (1.0f);

      shown          = details.size ( );
      details_scroll = false;
    }

    ImGui::EndChild ( );

    // What the installer asks (or tells) waits for an answer: back to it
    if (waiting)
    {
      ImGui::PushStyleColor (ImGuiCol_Text, ImGui::GetStyleColorVec4 (ImGuiCol_SKIF_Warning));

      if (ImGui::Button (LI_(ICON_FA_CIRCLE_QUESTION, "Waiting for your answer###PlugInAnswer")))
        details_shown = false;

      ImGui::PopStyleColor  ( );

      SKIF_ImGui_SetHoverTip (_("Back to the question"));

      ImGui::SameLine ( );
    }

    // Copies them all, as text (e.g. for a report)
    const char* copy = LI_(ICON_FA_COPY, "Copy###PlugInCopyDetails");

    ImGui::SetCursorPosX (ImGui::GetCursorPosX ( ) + ImMax (0.0f, ImGui::GetContentRegionAvail ( ).x -
                          (ImGui::CalcTextSize (copy, nullptr, true).x + style.FramePadding.x * 2.0f)));

    if (ImGui::Button (copy))
    {
      std::string text;

      for (const auto& d : details)
        text += SK_FormatString ("%02u:%02u:%02u.%03u %-7s %s\n", d.time.wHour, d.time.wMinute, d.time.wSecond,
                                 d.time.wMilliseconds, plog::severityToString (d.level), d.text.c_str ( ));

      ImGui::SetClipboardText (text.c_str ( ));
    }

    SKIF_ImGui_SetHoverTip (_("Copies the details to the clipboard"));
  }
}

bool
SKIF_PlugIn_IsShowingDetails (void)
{
  return details_shown;
}

void
SKIF_PlugIn_ShowDetails (bool show)
{
  details_shown  = show;
  details_scroll = show;
}

void
SKIF_PlugIn_DrawStatus (void)
{
  if (details_shown)
  {
    draw_details ( );
    return;
  }

  SKIF_ImGui_Spacing ( );

  // Asking or telling the user something: here, in place of how far it got
  {
    std::scoped_lock lock (prompt_mutex);

    if (prompt.kind != prompt_s::Kind::None && prompt.answer < 0)
    {
      draw_prompt (ImGui::GetContentRegionAvail ( ).x - ImGui::GetStyle ( ).WindowPadding.x);
      return;
    }
  }

  if (pending.empty ( ))
    return;

  const auto& r = pending.front ( );

  // The plug-in's title is known once its package is checked; until then, the file's name
  const int state = r->state.load ( );

  const std::string what =
    SK_WideCharToUTF8 ((state >= 2 && ! r->m.title.empty ( )) ? r->m.title : r->file.filename ( ).wstring ( ));

  ImGui::PushTextWrapPos (ImGui::GetContentRegionAvail ( ).x);
  ImGui::TextUnformatted (what.c_str ( ));
  ImGui::PopTextWrapPos ( );

  ImGui::Spacing ( );

  const char* status =
    (state <  2)                    ? _("Checking the package...")                   :
    (state == 2 && r->m.game_scope) ? _("Looking for its games in the library...")   :
    (state == 3)                    ? _("Installing...")                             :
                                      _("Done.");

  ImGui::PushStyleColor (ImGuiCol_Text, ImGui::GetStyleColorVec4 (ImGuiCol_SKIF_TextBase));
  ImGui::TextUnformatted (status);
  ImGui::PopStyleColor ( );
}
