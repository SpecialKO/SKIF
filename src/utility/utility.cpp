#include <utility/utility.h>
#include <utility/sk_utility.h>
#include <comdef.h>
#include <Psapi.h>
#include <cwctype>
#include <cctype>
#include <type_traits>
#include <unordered_set>
#include <ShlObj.h>
#include <strsafe.h>
#include <filesystem>
#include <gdiplus.h>
#include <regex>
#include <random>

#ifndef SECURITY_WIN32
#define SECURITY_WIN32
#endif

#include <Security.h>
#include <secext.h>
#include <userenv.h>

#pragma comment(lib, "Secur32.lib")
#pragma comment(lib, "Userenv.lib")
#pragma comment(lib, "Gdiplus.lib")

#include <SKIF.h>
#include <utility/fsutil.h>
#include <utility/registry.h>
#include <utility/injection.h>
#include <nlohmann/json.hpp>
#include <HybridDetect.h>

#include <atlbase.h>

#pragma comment(lib, "wininet.lib")

#include <processthreadsapi.h>
#include <thread>
#include <vector>
#include <stdexcept>


std::vector<HANDLE> vWatchHandles[UITab_ALL];
INT64               SKIF_TimeInMilliseconds = 0;
INT64               SKIF_TimeInMicroseconds = 0;

bool bHotKeyHDR = false,
     bHotKeySVC = false;

struct SKIF_Util_Monitor_s {
  HMONITOR     handle         = NULL;
  RECT         display_rect   = { };
  std::wstring gdi_devicename = L"";
  std::wstring friendly_name  = L""; // For the log (not localized)
  float        sdr_whitelevel = 80.0f;

  struct {
    bool supported = false;
    bool active    = false;
  } hdr, wcg;

  // A subset of DISPLAYCONFIG_PATH_TARGET_INFO
  struct {
    UINT32 id        =  0 ;
    LUID   adapterId = { };
  } path_targetInfo;
};

std::vector <SKIF_Util_Monitor_s> g_Monitors           = {  };
bool                              g_WantUpdateMonitors = true;
HMONITOR                          g_MissingMonitor     = NULL; // Last monitor SKIF_Util_GetSDRWhiteLevel ( ) could not find

// Generic Utilities

// Companion variant of SK_FormatString
// Not safe to use in scenarios such as:
//   - Recursion (calling itself)
//   - Multiple as part of a single expression
// since the static memory buffer gets overwritten
// Basically only keep to using this in ImGui label scenarios
const char *
__cdecl
SKIF_Util_FormatStringRaw (char const* const _Format, ...)
{
  if (_Format == NULL)
    return "";

  size_t len      = 0;

  va_list   _ArgList;
  va_start (_ArgList, _Format);
  {
    len =
      vsnprintf ( nullptr, 0, _Format, _ArgList ) + 1ui64;
  }
  va_end   (_ArgList);

  static thread_local size_t s_alloc_size = 0;
  static thread_local std::unique_ptr <char[]> s_pData;

  size_t alloc_size = sizeof (char) * (len + 2);

  // Only grow the buffer, as this is called for ImGui labels every frame
  if (s_alloc_size < alloc_size)
  {
    s_pData      = std::make_unique <char []> (alloc_size);
    s_alloc_size = alloc_size;
  }

  if (! s_pData)
    return "";
  s_pData.get ()[0] = '\0';

  va_start (_ArgList, _Format);
  {
    len =
      vsnprintf ( s_pData.get (), len + 1, _Format, _ArgList );
  }
  va_end   (_ArgList);

  return
    s_pData.get ();
}

// Shared implementations of the narrow (UTF-8) and wide string helpers below. The public functions keep their own names
//   and signatures and only forward to these, so overload resolution at the call sites is unaffected.
//
// The narrow versions work on UTF-8 bytes. That is safe for the delimiters used here (\0, \r, \n, whitespace and literal
//   substrings), as those byte values never occur inside a multi-byte UTF-8 sequence. Character classification and case
//     mapping stay specific to each string type (isspace/tolower for char, iswspace/towlower for wchar_t), as before.

template <typename CharT>
static bool
SKIF_UtilInt_IsSpace (CharT ch)
{
  if constexpr (std::is_same_v <CharT, char>)
    return (std::isspace  (static_cast <unsigned char> (ch)) != 0); // The cast avoids undefined behaviour for bytes above 0x7F
  else
    return (std::iswspace (ch) != 0);
}

template <typename CharT>
static CharT
SKIF_UtilInt_ToLowerChar (CharT ch)
{
  if constexpr (std::is_same_v <CharT, char>)
    return static_cast <char>    (std::tolower  (static_cast <unsigned char> (ch)));
  else
    return static_cast <wchar_t> (std::towlower (ch));
}

template <typename CharT>
static CharT
SKIF_UtilInt_ToUpperChar (CharT ch)
{
  if constexpr (std::is_same_v <CharT, char>)
    return static_cast <char>    (std::toupper  (static_cast <unsigned char> (ch)));
  else
    return static_cast <wchar_t> (std::towupper (ch));
}

template <typename CharT>
static std::basic_string <CharT>
SKIF_UtilInt_ToLower (std::basic_string_view <CharT> input)
{
  std::basic_string <CharT> copy (input);
  std::transform (copy.begin (), copy.end (), copy.begin (), SKIF_UtilInt_ToLowerChar <CharT>);
  return copy;
}

template <typename CharT>
static std::basic_string <CharT>
SKIF_UtilInt_ToUpper (std::basic_string_view <CharT> input)
{
  std::basic_string <CharT> copy (input);
  std::transform (copy.begin (), copy.end (), copy.begin (), SKIF_UtilInt_ToUpperChar <CharT>);
  return copy;
}

// Truncates the string at the first null terminator
template <typename CharT>
static void
SKIF_UtilInt_StripNulls (std::basic_string <CharT>& input)
{
  input.erase (std::find (input.begin (), input.end (), CharT ('\0')), input.end ());
}

template <typename CharT>
static void
SKIF_UtilInt_StripCarriageReturns (std::basic_string <CharT>& input)
{
  input.erase (std::remove (input.begin (), input.end (), CharT ('\r')), input.end ());
}

template <typename CharT>
static void
SKIF_UtilInt_TrimLeadingSpaces (std::basic_string <CharT>& input)
{
  input.erase (input.begin (), std::find_if (input.begin (), input.end (), [](CharT ch) { return ! SKIF_UtilInt_IsSpace (ch); }));
}

template <typename CharT>
static void
SKIF_UtilInt_TrimTrailingSpaces (std::basic_string <CharT>& input)
{
  input.erase (std::find_if (input.rbegin (), input.rend (), [](CharT ch) { return ! SKIF_UtilInt_IsSpace (ch); }).base (), input.end ());
}

template <typename CharT>
static void
SKIF_UtilInt_TrimLeadingNewlines (std::basic_string <CharT>& input)
{
  input.erase (input.begin (), std::find_if (input.begin (), input.end (), [](CharT ch) { return (ch != CharT ('\n')); }));
}

template <typename CharT>
static void
SKIF_UtilInt_TrimTrailingNewlines (std::basic_string <CharT>& input)
{
  input.erase (std::find_if (input.rbegin (), input.rend (), [](CharT ch) { return (ch != CharT ('\n')); }).base (), input.end ());
}

template <typename CharT>
static void
SKIF_UtilInt_TrimSpaces (std::basic_string <CharT>& input)
{
  SKIF_UtilInt_TrimLeadingSpaces     (input);
  SKIF_UtilInt_TrimTrailingSpaces    (input);
}

template <typename CharT>
static void
SKIF_UtilInt_TrimNewLines (std::basic_string <CharT>& input)
{
  SKIF_UtilInt_TrimLeadingNewlines   (input);
  SKIF_UtilInt_TrimTrailingNewlines  (input);
}

template <typename CharT>
static void
SKIF_UtilInt_CleanString (std::basic_string <CharT>& input)
{
  SKIF_UtilInt_StripNulls            (input);
  SKIF_UtilInt_StripCarriageReturns  (input);
  SKIF_UtilInt_TrimNewLines          (input);
  SKIF_UtilInt_TrimSpaces            (input);
}

// Replaces every occurrence of a literal character sequence (std::regex would compile a pattern per call,
//    and constructing one takes a process-wide locale lock that the game threads contend on)
template <typename CharT>
static void
SKIF_UtilInt_ReplaceAll (std::basic_string <CharT>& input, std::basic_string_view <CharT> from, std::basic_string_view <CharT> to)
{
  if (from.empty ())
    return;

  for (size_t pos = input.find (from); pos != std::basic_string <CharT>::npos; pos = input.find (from, pos + to.length ( )))
    input.replace (pos, from.length ( ), to);
}

std::string  SKIF_Util_ToLower                (std:: string_view input) { return SKIF_UtilInt_ToLower (input); }
std::wstring SKIF_Util_ToLowerW               (std::wstring_view input) { return SKIF_UtilInt_ToLower (input); }
std::string  SKIF_Util_ToUpper                (std:: string_view input) { return SKIF_UtilInt_ToUpper (input); }
std::wstring SKIF_Util_ToUpperW               (std::wstring_view input) { return SKIF_UtilInt_ToUpper (input); }

// Only A-Z are folded: UTF-8 multi-byte sequences consist of bytes >= 0x80 that are compared as-is,
//   so a match can never start or end in the middle of a character
static inline unsigned char
SKIF_UtilInt_FoldASCII (unsigned char c)
{
  return (c >= 'A' && c <= 'Z') ? static_cast <unsigned char> (c + ('a' - 'A')) : c;
}

const char*
SKIF_Util_StrStrI (const char* haystack, const char* needle)
{
  if (haystack == nullptr || needle == nullptr)
    return nullptr;

  if (*needle == '\0')
    return haystack;

  for (; *haystack != '\0'; ++haystack)
  {
    const unsigned char* h = reinterpret_cast <const unsigned char*> (haystack);
    const unsigned char* n = reinterpret_cast <const unsigned char*> (needle);

    while (*n != '\0' && SKIF_UtilInt_FoldASCII (*h) == SKIF_UtilInt_FoldASCII (*n))
      ++h, ++n;

    if (*n == '\0')
      return haystack;

    if (*h == '\0') // The rest of the haystack is shorter than the needle
      break;
  }

  return nullptr;
}

bool
SKIF_Util_StrEqualsI (std::string_view a, std::string_view b)
{
  if (a.size ( ) != b.size ( ))
    return false;

  for (size_t i = 0; i < a.size ( ); ++i)
    if (SKIF_UtilInt_FoldASCII (static_cast <unsigned char> (a [i])) != SKIF_UtilInt_FoldASCII (static_cast <unsigned char> (b [i])))
      return false;

  return true;
}

void SKIF_Util_CleanString                    (std:: string&     input) { SKIF_UtilInt_CleanString            (input); }
void SKIF_Util_CleanStringW                   (std::wstring&     input) { SKIF_UtilInt_CleanString            (input); }
void SKIF_Util_StripNulls                     (std:: string&     input) { SKIF_UtilInt_StripNulls             (input); }
void SKIF_Util_StripNullsW                    (std::wstring&     input) { SKIF_UtilInt_StripNulls             (input); }
void SKIF_Util_StripCarriageReturns           (std:: string&     input) { SKIF_UtilInt_StripCarriageReturns   (input); }
void SKIF_Util_StripCarriageReturnsW          (std::wstring&     input) { SKIF_UtilInt_StripCarriageReturns   (input); }
void SKIF_Util_TrimSpaces                     (std:: string&     input) { SKIF_UtilInt_TrimSpaces             (input); }
void SKIF_Util_TrimSpacesW                    (std::wstring&     input) { SKIF_UtilInt_TrimSpaces             (input); }
void SKIF_Util_TrimLeadingSpaces              (std:: string&     input) { SKIF_UtilInt_TrimLeadingSpaces      (input); }
void SKIF_Util_TrimLeadingSpacesW             (std::wstring&     input) { SKIF_UtilInt_TrimLeadingSpaces      (input); }
void SKIF_Util_TrimTrailingSpaces             (std:: string&     input) { SKIF_UtilInt_TrimTrailingSpaces     (input); }
void SKIF_Util_TrimTrailingSpacesW            (std::wstring&     input) { SKIF_UtilInt_TrimTrailingSpaces     (input); }
void SKIF_Util_TrimNewLines                   (std:: string&     input) { SKIF_UtilInt_TrimNewLines           (input); }
void SKIF_Util_TrimNewLinesW                  (std::wstring&     input) { SKIF_UtilInt_TrimNewLines           (input); }
void SKIF_Util_TrimLeadingNewlines            (std:: string&     input) { SKIF_UtilInt_TrimLeadingNewlines    (input); }
void SKIF_Util_TrimLeadingNewlinesW           (std::wstring&     input) { SKIF_UtilInt_TrimLeadingNewlines    (input); }
void SKIF_Util_TrimTrailingNewlines           (std:: string&     input) { SKIF_UtilInt_TrimTrailingNewlines   (input); }
void SKIF_Util_TrimTrailingNewlinesW          (std::wstring&     input) { SKIF_UtilInt_TrimTrailingNewlines   (input); }

// Case sensitive Replace All functions
void SKIF_Util_ReplaceAll  (std:: string& input, std:: string_view from, std:: string_view to) { SKIF_UtilInt_ReplaceAll (input, from, to); }
void SKIF_Util_ReplaceAllW (std::wstring& input, std::wstring_view from, std::wstring_view to) { SKIF_UtilInt_ReplaceAll (input, from, to); }

// Case insensitive Replace All function for std::string
//
// Only ASCII letters are matched case-insensitively; other bytes (such as UTF-8 sequences) must match exactly
void
SKIF_Util_ReplaceAllI (std::string& input, std::string_view from, std::string_view to)
{
  if (from.empty ())
    return;

  auto _EqualsNoCase = [](char a, char b)
  {
    return (std::tolower (static_cast<unsigned char> (a)) ==
            std::tolower (static_cast<unsigned char> (b)));
  };

  size_t pos = 0;

  while (true)
  {
    auto it = std::search (input.begin () + pos, input.end (), from.begin (), from.end (), _EqualsNoCase);

    if (it == input.end ())
      break;

    pos = static_cast<size_t> (it - input.begin ());
    input.replace (pos, from.length ( ), to);
    pos += to.length ( );
  }
}

// Case insensitive Replace All function for std::wstring
//
// Uses ordinal case-insensitive matching (each character uppercased on its own), the same rules
//   Windows uses for file and user names, so non-ASCII letters (e.g. "Å" / "å") match as well
void
SKIF_Util_ReplaceAllIW (std::wstring& input, std::wstring_view from, std::wstring_view to)
{
  if (from.empty () || from.length () > INT_MAX)
    return;

  size_t pos = 0;

  while (pos < input.length () && (input.length () - pos) <= INT_MAX)
  {
    const int found =
      FindStringOrdinal (FIND_FROMSTART, input.c_str () + pos, static_cast<int> (input.length () - pos),
                                          from.data (),        static_cast<int> (from.length ()), TRUE);

    if (found < 0)
      break;

    // Ordinal matching compares one character to one character, so the match is exactly from.length ( ) long
    pos += static_cast<size_t> (found);
    input.replace (pos, from.length ( ), to);
    pos += to.length ( );
  }
}


// Handles System Error Codes, https://learn.microsoft.com/en-us/windows/win32/debug/system-error-codes#system-error-codes
//                             https://learn.microsoft.com/en-us/windows/win32/wininet/appendix-c-handling-errors
std::wstring
SKIF_Util_GetErrorAsWStr (DWORD error, HMODULE module)
{
  LPWSTR messageBuffer = nullptr;

  size_t size = FormatMessageW (FORMAT_MESSAGE_ALLOCATE_BUFFER |
                                FORMAT_MESSAGE_FROM_SYSTEM     |
                                FORMAT_MESSAGE_IGNORE_INSERTS  |
              (module != NULL ? FORMAT_MESSAGE_FROM_HMODULE    : 0x0),
                                module, error, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), (LPWSTR)&messageBuffer, 0, NULL);

  std::wstring message (messageBuffer, size);
  LocalFree (messageBuffer);

  SKIF_Util_CleanStringW (message);

  message = L"[" + std::to_wstring(error) + L"] " + message;

  return message;
}

void
SKIF_Util_GetErrorAsMsgBox (std::wstring winTitle, std::wstring preMsg, DWORD error, HMODULE module)
{
  std::wstring message = SKIF_Util_GetErrorAsWStr (error, module);

  if (! preMsg.empty())
    preMsg += L"\n\n";

  message = preMsg + message;

  MessageBox (NULL, message.c_str(),
                    winTitle.c_str(), MB_OK | MB_ICONERROR);
}

// Get the time that the current frame started processing, updated by ImGui_ImplWin32_NewFrame()
// Original non-cached function was moved over to SKIF_Util_timeGetTime1
DWORD
SKIF_Util_timeGetTime (void)
{
  return static_cast<DWORD>
          ( SKIF_TimeInMilliseconds & 0xFFFFFFFFLL );
}

// The same, in microseconds (never wraps)
uint64_t
SKIF_Util_timeGetTimeUs (void)
{
  return static_cast<uint64_t> (SKIF_TimeInMicroseconds);
}

DWORD
SKIF_Util_timeGetTime1 (void)
{
  static LARGE_INTEGER qpcFreq = { };
         LARGE_INTEGER li      = { };

  if ( qpcFreq.QuadPart == 1)
  {
    return timeGetTime ();
  }

  if (QueryPerformanceCounter (&li))
  {
    if (qpcFreq.QuadPart == 0 && QueryPerformanceFrequency (&qpcFreq) == FALSE)
    {   qpcFreq.QuadPart  = 1;

      return rand ();
    }

    return
      static_cast <DWORD> ( li.QuadPart /
                      (qpcFreq.QuadPart / 1000ULL) );
  }

  return static_cast <DWORD> (-1);
}

// Converts Unix timestamp to a given human-friendly format (UTC)
std::wstring
SKIF_Util_timeGetTimeAsWStr (time_t time)
{
  wchar_t    wszSystemTime [64]  = { };
  wchar_t    wszSystemDate [64]  = { };
  wchar_t    wszFormatTime [128] = { };
  SYSTEMTIME  stFormatTime       = { };
  FILETIME    ftFormatTime       =
    SK_Win32_time_t_to_FILETIME (time);

  FileTimeToSystemTime ( &ftFormatTime, &stFormatTime );

  // Uses Ex functions since Microsoft recommends this
  // DATE_SHORTDATE solves | character in the date format caused by LTR / RTL markers that ImGui cannot handle properly
  GetDateFormatEx (LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE,
    &stFormatTime, NULL, wszSystemDate, 63, NULL);
  GetTimeFormatEx (LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS,
    &stFormatTime, NULL, wszSystemTime, 63);

  StringCchCatW (wszFormatTime, 127, wszSystemDate);
  StringCchCatW (wszFormatTime, 127, L" ");
  StringCchCatW (wszFormatTime, 127, wszSystemTime);

  return std::wstring (wszFormatTime);
}

// A function that returns the current time as a string in a custom format
// Not really necessary since PLOG can output to Visual Studio's debug output stream
std::wstring
SKIF_Util_timeGetTimeAsWStr (const std::wstring& format)
{
  std::wostringstream woss;

  // Get current time
  auto now_tp = std::chrono::system_clock::now();

  // Milliseconds
  auto ms     = std::chrono::duration_cast<std::chrono::milliseconds>(now_tp.time_since_epoch()) % 1000;

  // Hours, Minutes, Seconds
  std::time_t t       = std::chrono::system_clock::to_time_t(now_tp);
  std::tm* local_now  = std::localtime(&t);

  for (wchar_t c : format)
  {
    switch (c) {
      case L'H':
        woss << std::setfill(L'0') << std::setw(2) << local_now->tm_hour;
        break;
      case L'M':
        woss << std::setfill(L'0') << std::setw(2) << local_now->tm_min;
        break;
      case L's':
        woss << std::setfill(L'0') << std::setw(2) << local_now->tm_sec;
        break;
      case L'm':
        woss << std::setfill(L'0') << std::setw(3) << ms.count();
        break;
      default: // Append the rest as is (e.g. separator)
        woss << c;
    }
  }

  return woss.str();
}


// Compares two version strings part by part, split between dots (e.g. "24.10.25.1")
//
// Outputs:
//  1 = if string1 is more than string2
//  0 = if both strings are equal
// -1 = if string1 is less than string2
//
// Missing parts count as 0 ("1.2" == "1.2.0"). Only the leading digits of each part are compared,
//   so suffixes such as "-rc1" are ignored, and overly long parts saturate instead of overflowing.
template <typename CharT>
static int
SKIF_UtilInt_CompareVersionStrings (std::basic_string_view <CharT> string1, std::basic_string_view <CharT> string2)
{
  // Parses the leading digits of the part that starts at pos, and moves pos past the next dot
  auto _NextPart = [](std::basic_string_view <CharT> str, size_t& pos) -> uint64_t
  {
    constexpr uint64_t saturation = 1'000'000'000'000'000'000ULL; // Stops well before uint64_t would overflow

    uint64_t value  = 0;
    bool     digits = true;

    for (; pos < str.length () && str [pos] != CharT ('.'); ++pos)
    {
      if (digits && str [pos] >= CharT ('0') && str [pos] <= CharT ('9'))
      {
        if (value < saturation)
          value = value * 10 + static_cast <uint64_t> (str [pos] - CharT ('0'));
      }

      else
        digits = false; // Ignore everything after the leading digits (e.g. "-rc1")
    }

    ++pos; // Skip the dot

    return value;
  };

  size_t i = 0, j = 0;

  while (i < string1.length () || j < string2.length ())
  {
    const uint64_t part1 = _NextPart (string1, i);
    const uint64_t part2 = _NextPart (string2, j);

    // If string1 is higher than string2, return 1
    if (part1 > part2) return  1;

    // If string2 is higher than string1, return -1
    if (part1 < part2) return -1;
  }

  // If both strings are equal, return 0
  return 0;
}

int
SKIF_Util_CompareVersionStrings (std::string_view string1, std::string_view string2)
{
  return SKIF_UtilInt_CompareVersionStrings (string1, string2);
}

int
SKIF_Util_CompareVersionStrings (std::wstring_view string1, std::wstring_view string2)
{
  return SKIF_UtilInt_CompareVersionStrings (string1, string2);
}

int
SKIF_Util_RandomInteger (int low, int high)
{
  static thread_local std::mt19937 gen { std::random_device { }( ) }; // Not shared, as std::mt19937 is not thread-safe
  std::uniform_int_distribution<int> dist (low, high);
  return dist (gen);
}



// Filenames



// Characters that are removed from (or replaced in) names used as file or folder names
template <typename CharT>
static constexpr bool
SKIF_UtilInt_IsInvalidFilenameChar (CharT tval)
{
  switch (tval)
  {
    case CharT ('\\'): case CharT ('/'): case CharT (':'):
    case CharT ('*'):  case CharT ('?'): case CharT ('\"'):
    case CharT ('<'):  case CharT ('>'): case CharT ('|'):
  //case CharT ('&'):

    //
    // Obviously a period is not an invalid character,
    //   but three of them in a row messes with
    //     Windows Explorer and some Steam games use
    //       ellipsis in their titles.
    //
    case CharT ('.'):
      return true;

    default:
      return false;
  }
}

std::string
SKIF_Util_StripInvalidFilenameChars (std::string name)
{
  // Non-trivial name = custom path, remove the old-style <program.exe>
  if (! name.empty())
  {
    name.erase (std::remove_if (name.begin (), name.end (), SKIF_UtilInt_IsInvalidFilenameChar <char>), name.end ());

    // Strip trailing spaces from name, these are usually the result of
    //   deleting one of the non-useable characters above.
    name.erase (name.find_last_not_of (' ') + 1);
  }

  return name;
}

std::wstring
SKIF_Util_StripInvalidFilenameChars (std::wstring name)
{
  // Non-trivial name = custom path, remove the old-style <program.exe>
  if (! name.empty())
  {
    name.erase (std::remove_if (name.begin (), name.end (), SKIF_UtilInt_IsInvalidFilenameChar <wchar_t>), name.end ());

    // Strip trailing spaces from name, these are usually the result of
    //   deleting one of the non-useable characters above.
    name.erase (name.find_last_not_of (L' ') + 1);
  }

  return name;
}

std::string
SKIF_Util_ReplaceInvalidFilenameChars (std::string name, char replacement)
{
  std::replace_if (name.begin (), name.end (), SKIF_UtilInt_IsInvalidFilenameChar <char>, replacement);

  return name;
}

std::wstring
SKIF_Util_ReplaceInvalidFilenameChars (std::wstring name, wchar_t replacement)
{
  std::replace_if (name.begin (), name.end (), SKIF_UtilInt_IsInvalidFilenameChar <wchar_t>, replacement);

  return name;
}

// Normalizes a path: converts forward slashes to backslashes, collapses repeated backslashes,
//   and resolves \.\ and \..\ segments, while keeping the leading \\ of UNC (\\server\share) and \\?\ paths intact
std::string
SKIF_Util_NormalizeFullPath (std::string path)
{
  // Narrow method would assume ANSI code page and break shit, so just use the wide variant instead
  return
    SK_WideCharToUTF8 (
      SKIF_Util_NormalizeFullPath (
        SK_UTF8ToWideChar (path)
      )
    );
}

std::wstring
SKIF_Util_NormalizeFullPath (std::wstring path)
{
  // Are we dealing with a UNC (\\server\share) or \\?\ path?
  const bool isUNCpath = path.starts_with (LR"(\\)");

  path = std::filesystem::path (path).lexically_normal ();

  // lexically_normal ( ) can collapse the leading \\ to a single backslash, so restore it
  if (isUNCpath && ! path.starts_with (LR"(\\)"))
    path.insert (0, 1, L'\\');

  return path;
}

bool
SKIF_Util_HasFileSignature (const std::vector<char>& header, const FileSignature& signature)
{
  if (header.size() >= signature.signature.size())
  {
    for (size_t i = 0; i < signature.signature.size(); ++i)
    {
      // Need to perform a reinterpret to prevent C's integer promotion from screwing with the comparison
      const unsigned char h = reinterpret_cast<const unsigned char&> (header[i]);

      // Only the bits set in the mask are compared (0xFF = the whole byte, 0x00 = ignored)
      if ((signature.signature[i] & signature.mask[i]) != (h & signature.mask[i]))
        return false;
    }

    return true;
  }

  return false;
}


// Usernames / Machine Name

std::wstring userProfile;
std:: string userProfileUTF8;
std::wstring userSamName;
std:: string userSamNameUTF8;
std::wstring userDisName;
std:: string userDisNameUTF8;
std::wstring machineName;
std:: string machineNameUTF8;

// Just a bunch of wildcards (*)
std::wstring replProfile;
std:: string replProfileUTF8;
std::wstring replSamName;
std:: string replSamNameUTF8;
std::wstring replDisName;
std:: string replDisNameUTF8;
std::wstring replMacName;
std:: string replMacNameUTF8;

void
SKIF_UtilInt_IniUserMachineStrip (void)
{
  // Thread-safe one-time initialization (magic static), as logging may call this from several threads at once
  static const bool initialized = [](void) -> bool
  {
    DWORD   dwLen     =     MAX_PATH;
    wchar_t wszUserProfile [MAX_PATH] = { };
    wchar_t wszUserSamName [MAX_PATH] = { };
    wchar_t wszUserDisName [MAX_PATH] = { };
    wchar_t wszMachineName [MAX_PATH] = { };

    if (GetUserProfileDirectoryW (SKIF_Util_GetCurrentUserToken ( ), wszUserProfile, &dwLen))
    {
      PathStripPathW                   (wszUserProfile);
      userProfile     = std::wstring   (wszUserProfile);
      userProfileUTF8 = SK_WideCharToUTF8 (userProfile);

      replProfile     = std::wstring      (userProfile.length(), L'*');
      replProfileUTF8 = SK_WideCharToUTF8 (replProfile);
    }

    dwLen             = MAX_PATH;

    if (GetUserNameExW (NameSamCompatible, wszUserSamName, &dwLen))
    {
      wcscpy_s (wszMachineName, MAX_PATH, wszUserSamName);
      PathStripPathW                     (wszUserSamName); // Strip machine name
      PathRemoveFileSpecW                (wszMachineName); // Strip username

      userSamName     = std::wstring     (wszUserSamName);
      userSamNameUTF8 = SK_WideCharToUTF8   (userSamName);

      replSamName     = std::wstring        (userSamName.length(), L'*');
      replSamNameUTF8 = SK_WideCharToUTF8   (replSamName);

      machineName     = std::wstring     (wszMachineName);
      machineNameUTF8 = SK_WideCharToUTF8   (machineName);

      replMacName     = std::wstring        (machineName.length(), L'*');
      replMacNameUTF8 = SK_WideCharToUTF8   (replMacName);
    }

    dwLen             = MAX_PATH;

    if (GetUserNameExW (NameDisplay,    wszUserDisName, &dwLen))
    {
      userDisName     = std::wstring   (wszUserDisName,  dwLen);
      userDisNameUTF8 = SK_WideCharToUTF8 (userDisName);

      replDisName     = std::wstring      (userDisName.length(), L'*');
      replDisNameUTF8 = SK_WideCharToUTF8 (replDisName);
    }

    return true;
  } ( );

  UNREFERENCED_PARAMETER (initialized);
}

std::string
SKIF_Util_StripPersonalData (std::string input)
{
  SKIF_UtilInt_IniUserMachineStrip ( );

  // Strip Display Name first, as it is most likely to include the profile/SAM account name
  SKIF_Util_ReplaceAllI (input, userDisNameUTF8, replDisNameUTF8);
  SKIF_Util_ReplaceAllI (input, userProfileUTF8, replProfileUTF8);
  SKIF_Util_ReplaceAllI (input, userSamNameUTF8, replSamNameUTF8);
  SKIF_Util_ReplaceAllI (input, machineNameUTF8, replMacNameUTF8);

  // Trim a single trailing newline
  if (! input.empty () && input.back () == '\n')
    input.pop_back ();

  return input;
}

std::wstring
SKIF_Util_StripPersonalData (std::wstring input)
{
  SKIF_UtilInt_IniUserMachineStrip ( );

  // Strip Display Name first, as it is most likely to include the profile/SAM account name
  SKIF_Util_ReplaceAllIW (input, userDisName, replDisName);
  SKIF_Util_ReplaceAllIW (input, userProfile, replProfile);
  SKIF_Util_ReplaceAllIW (input, userSamName, replSamName);
  SKIF_Util_ReplaceAllIW (input, machineName, replMacName);

  // Trim a single trailing newline
  if (! input.empty () && input.back () == L'\n')
    input.pop_back ();

  return input;
}

void
SKIF_Util_Debug_LogUserNames (void)
{
  SKIF_UtilInt_IniUserMachineStrip ( );

  std::wstring names      = SK_FormatStringW   (L"ProfileName: %s, UserName: %s, DisplayName: %s, MachineName: %s", userProfile    .c_str(), userSamName    .c_str(), userDisName    .c_str(), machineName    .c_str());
  std:: string names_utf8 = SKIF_Util_FormatStringRaw ( "ProfileName: %s, UserName: %s, DisplayName: %s, MachineName: %s", userProfileUTF8.c_str(), userSamNameUTF8.c_str(), userDisNameUTF8.c_str(), machineNameUTF8.c_str());

  PLOG_VERBOSE << names;
  PLOG_VERBOSE << names_utf8;
}

void
SKIF_Util_GenerateInstallGUID (void)
{
  static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( );

  // Only generate an install GUID if diagnostics are enabled
  if (0 < _registry.iDiagnostics && _registry.wsInstallGUID.empty())
  {
    GUID guid = { };

    if (S_OK == CoCreateGuid (&guid))
    {
      constexpr int len = 39;
      wchar_t szGUID[len] = { 0 };

      if (0 < StringFromGUID2 (guid, szGUID, len)) // 39 characters (38 + null terminator)
      {
        _registry.wsInstallGUID = szGUID;
        if (_registry.regKVInstallGUID.putData (_registry.wsInstallGUID))
        {
          PLOG_VERBOSE << "Successfully generated an install GUID !";
        }
      }
    }
  }
}


// ShellExecute

// Process environment

static std::recursive_mutex&
SKIF_UtilInt_EnvironmentMutex (void)
{
  // Recursive, as a thread that holds it (e.g. during a ShellExecuteEx ( ) call that pumps messages) may need it again
  static std::recursive_mutex mutex;
  return mutex;
}

// Returns the current value of a variable of the SKIF process, or std::nullopt if it does not exist
static std::optional <std::wstring>
SKIF_UtilInt_GetEnvironmentVariable (const std::wstring& name)
{
  std::wstring value;
  DWORD        size = 256;

  // Retried in case the value grows between the size query and the read
  for (int attempt = 0; attempt < 4; ++attempt)
  {
    value.resize (size);

    SetLastError (NO_ERROR);

    const DWORD len =
      GetEnvironmentVariableW (name.c_str ( ), value.data ( ), size);

    // 0 is returned both for a missing variable and for one with an empty value
    if (len == 0)
    {
      if (GetLastError ( ) == ERROR_ENVVAR_NOT_FOUND)
        return std::nullopt;

      return std::wstring ( );
    }

    // It fit: len is the number of characters, excluding the null terminator
    if (len < size)
    {
      value.resize (len);
      return value;
    }

    // Too small: len is the required size, including the null terminator
    size = len;
  }

  return std::nullopt;
}

std::unique_lock <std::recursive_mutex>
SKIF_Util_LockEnvironment (void)
{
  return std::unique_lock <std::recursive_mutex> (SKIF_UtilInt_EnvironmentMutex ( ));
}

bool
SKIF_Util_SetEnvironmentVariable (const wchar_t* name, const wchar_t* value)
{
  std::lock_guard <std::recursive_mutex> lock (SKIF_UtilInt_EnvironmentMutex ( ));

  return (SetEnvironmentVariableW (name, value) != FALSE);
}

SKIF_Util_ScopedEnvironment::SKIF_Util_ScopedEnvironment (const std::map <std::wstring, std::wstring>& overrides)
  : _lock (SKIF_UtilInt_EnvironmentMutex ( ))
{
  _previous.reserve (overrides.size ( ));

  for (const auto& [name, value] : overrides)
  {
    if (name.empty ( ))
      continue;

    _previous.emplace_back (name, SKIF_UtilInt_GetEnvironmentVariable (name));

    SetEnvironmentVariableW (name.c_str ( ), (value.empty ( )) ? nullptr : value.c_str ( ));
  }
}

SKIF_Util_ScopedEnvironment::~SKIF_Util_ScopedEnvironment (void)
{
  // Restored in reverse order, so a variable listed twice (e.g. with different casing) ends up with its original value
  for (auto it = _previous.rbegin ( ); it != _previous.rend ( ); ++it)
    SetEnvironmentVariableW (it->first.c_str ( ), (it->second.has_value ( )) ? it->second->c_str ( ) : nullptr);
}


HINSTANCE
SKIF_Util_ExplorePath (std::wstring path )
{
  if (! path.ends_with (LR"(\)"))
    path += LR"(\)";

  SHELLEXECUTEINFOW
    sexi              = { };
    sexi.cbSize       = sizeof (SHELLEXECUTEINFOW);
    sexi.lpVerb       = L"EXPLORE";
    sexi.lpFile       = path.data ();
    sexi.nShow        = SW_SHOWNORMAL;
    sexi.fMask        = SEE_MASK_NOZONECHECKS;

  if (ShellExecuteExW (&sexi))
    return sexi.hInstApp;

  return 0;
}

HINSTANCE
SKIF_Util_OpenURI (
    const std::wstring&    path,
               int         nShow,
               LPCWSTR     verb,
               LPCWSTR     parameters,
               LPCWSTR     directory,
               UINT        flags)
{
  static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( );

  HINSTANCE ret   = 0;

  if ((flags & SEE_MASK_NOASYNC) == 0x0 &&
      (flags & SEE_MASK_ASYNCOK) == 0x0)
    flags |=
      ((_registry._LoadedSteamOverlay) ? SEE_MASK_NOASYNC    //  Synchronous - Required for the SetEnvironmentVariable() calls to be respected
                                       : SEE_MASK_ASYNCOK ); // Asynchronous - It is fine to defer loading the new process until later

  //UINT flags =   SEE_MASK_FLAG_NO_UI | SEE_MASK_NOZONECHECKS

  PLOG_INFO                           << "Performing a ShellExecuteEx call...";
  PLOG_INFO_IF(! path.empty())        << "File      : " << path;
  PLOG_INFO_IF(verb       != nullptr) << "Verb      : " << std::wstring(verb);
  PLOG_INFO_IF(parameters != nullptr) << "Parameters: " << std::wstring(parameters);
  PLOG_INFO_IF(directory  != nullptr) << "Directory : " << std::wstring(directory);
//PLOG_INFO                           << "Flags     : " << flags;

  // The new process inherits SKIF's own environment, so hold the environment lock during the call (so it cannot
  //   pick up the variables of a launch in progress on another thread), and remove SteamNoOverlayUIDrawing if SKIF
  //     set it for itself. The previous value is restored when this function returns.
  SKIF_Util_ScopedEnvironment scopedEnv (
    (_registry._LoadedSteamOverlay) ? std::map <std::wstring, std::wstring> { { L"SteamNoOverlayUIDrawing", L"" } }
                                    : std::map <std::wstring, std::wstring> { }
  );

  SHELLEXECUTEINFOW
    sexi              = { };
    sexi.cbSize       = sizeof (SHELLEXECUTEINFOW);
    sexi.lpVerb       = verb;
    sexi.lpFile       = path.c_str ();
    sexi.lpParameters = parameters;
    sexi.lpDirectory  = directory;
    sexi.nShow        = nShow;
    sexi.fMask        = flags;
    // Note that any new process will inherit SKIF's environment variables

  if (ShellExecuteExW (&sexi))
  {
    PLOG_INFO << "The operation was successful.";
    ret = sexi.hInstApp;
  }

  else {
    PLOG_ERROR << "The operation failed!";
  }

  return ret; // scopedEnv restores the environment variables
}

// Make an unelevated ShellExecute call through Explorer.
// Allows elevated processes to spawn unelevated processes.
// https://devblogs.microsoft.com/oldnewthing/20131118-00/?p=2643
bool
SKIF_Util_ShellExecuteUnelevated (
    const std::wstring&    path,
               int         nShow,
               LPCWSTR     verb,
               LPCWSTR     parameters,
               LPCWSTR     directory)
{
  // Every step below can fail (Explorer not running, a replacement shell, COM not initialized
  //   on this thread, etc.), so each result is checked instead of dereferencing a null pointer
  auto _FindDesktopFolderView = [&](REFIID riid, void **ppv) -> HRESULT
  {
    CComPtr<IShellWindows> spShellWindows;

    HRESULT hr = spShellWindows.CoCreateInstance(CLSID_ShellWindows);
    if (FAILED (hr) || spShellWindows == nullptr)
      return FAILED (hr) ? hr : E_NOINTERFACE;

    CComVariant vtLoc(CSIDL_DESKTOP);
    CComVariant vtEmpty;
    long lhwnd = 0;
    CComPtr<IDispatch> spdisp;

    hr = spShellWindows->FindWindowSW(
        &vtLoc, &vtEmpty,
        SWC_DESKTOP, &lhwnd, SWFO_NEEDDISPATCH, &spdisp);
    if (hr != S_OK || spdisp == nullptr) // S_FALSE = no desktop window was found
      return FAILED (hr) ? hr : E_FAIL;

    CComQIPtr<IServiceProvider> spProvider (spdisp);
    if (spProvider == nullptr)
      return E_NOINTERFACE;

    CComPtr<IShellBrowser> spBrowser;
    hr = spProvider->QueryService(SID_STopLevelBrowser,
                                  IID_PPV_ARGS(&spBrowser));
    if (FAILED (hr) || spBrowser == nullptr)
      return FAILED (hr) ? hr : E_NOINTERFACE;

    CComPtr<IShellView> spView;
    hr = spBrowser->QueryActiveShellView(&spView);
    if (FAILED (hr) || spView == nullptr)
      return FAILED (hr) ? hr : E_NOINTERFACE;

    return spView->QueryInterface(riid, ppv);
  };

  auto _GetDesktopAutomationObject = [&](REFIID riid, void **ppv) -> HRESULT
  {
    CComPtr<IShellView> spsv;
    HRESULT hr = _FindDesktopFolderView (IID_PPV_ARGS(&spsv));
    if (FAILED (hr) || spsv == nullptr)
      return FAILED (hr) ? hr : E_NOINTERFACE;

    CComPtr<IDispatch> spdispView;
    hr = spsv->GetItemObject(SVGIO_BACKGROUND, IID_PPV_ARGS(&spdispView));
    if (FAILED (hr) || spdispView == nullptr)
      return FAILED (hr) ? hr : E_NOINTERFACE;

    return spdispView->QueryInterface(riid, ppv);
  };

  CComPtr<IShellFolderViewDual> spFolderView;
  HRESULT hr = _GetDesktopAutomationObject (IID_PPV_ARGS(&spFolderView));

  CComPtr<IDispatch> spdispShell;
  if (SUCCEEDED (hr) && spFolderView != nullptr)
    hr = spFolderView->get_Application(&spdispShell);

  CComQIPtr<IShellDispatch2> shell (spdispShell); // Stays null if spdispShell is null

  if (shell != nullptr)
  {
    PLOG_INFO                           << "Performing a ShellExecuteUnelevated call...";
    PLOG_INFO_IF(! path.empty())        << "File      : " << path;
    PLOG_INFO_IF(verb       != nullptr) << "Verb      : " << std::wstring(verb);
    PLOG_INFO_IF(parameters != nullptr) << "Parameters: " << std::wstring(parameters);
    PLOG_INFO_IF(directory  != nullptr) << "Directory : " << std::wstring(directory);

    hr = shell->ShellExecuteW (
                   CComBSTR    (path.c_str()),
                   CComVariant (parameters != nullptr ? parameters : L""),
                   CComVariant (directory  != nullptr ? directory  : L""),
                   CComVariant (verb       != nullptr ? verb       : L""),
                   CComVariant (nShow)
    );
  }

  else
  {
    if (SUCCEEDED (hr))
      hr = E_NOINTERFACE;

    PLOG_ERROR << "Failed to retrieve the shell automation object of the desktop: " << SKIF_Util_GetErrorAsWStr (HRESULT_CODE (hr));
  }

  return SUCCEEDED (hr);
}

// This stupid API doesn't support automatic elevation through e.g. "Run as administrator" registry flags etc
bool
SKIF_Util_CreateProcess (
                         const std::wstring&  path,
                         const std::wstring&  parameters,
                         const std::wstring&  directory,
        std::map<std::wstring, std::wstring>* env,
                   SKIF_Util_CreateProcess_s* proc)
{
  // We need a path at least!
  //if (path.empty())
  //  return false;

  struct thread_s {
    std::wstring path              = L"";
    std::wstring parameters        = L""; // First token (argv[0]) is expected to be the module name
    std::wstring parameters_actual = L"";
    std::wstring directory         = L"";
    std::map<std::wstring, std::wstring> env;
    SKIF_Util_CreateProcess_s* proc;
  };

  thread_s* data = new thread_s {};

  data->proc = proc;

  if (! path.empty ())
    data->path = path;

  if (! parameters.empty())
    data->parameters = parameters;

  // We use a custom combination of <"path" parameter> because many apps expects the module name as the first arg (argv[0]),
  //   and as such ignores it when processing command line arguments, so not doing that could cause unexpected behaviour.
  if (! path.empty ())
  {
    data->parameters_actual = (LR"(")" + std::wstring(path) + LR"(")");

    if (! parameters.empty())
      data->parameters_actual += (LR"( )" + std::wstring(parameters));
  }
  // If we have no path, forward the given parameters straight away
  else if (! parameters.empty())
    data->parameters_actual = data->parameters;

  // If a directory is not provided, retrieve the folder of the application we are about to launch
  data->directory = ! directory.empty() ? directory : std::filesystem::path (path).parent_path ().wstring ();

  if (env != nullptr)
    data->env = *env;

  HANDLE hWorkerThread = (HANDLE)
  _beginthreadex (nullptr, 0x0, [](void* var) -> unsigned
  {
    SKIF_Util_SetThreadDescription (GetCurrentThread (), L"SKIF_CreateProcessWorker");

    // Is this combo really appropriate for this thread?
    SKIF_Util_SetThreadPowerThrottling (GetCurrentThread (), 1); // Enable EcoQoS for this thread
    SetThreadPriority (GetCurrentThread (), THREAD_MODE_BACKGROUND_BEGIN);

    PLOG_VERBOSE << "SKIF_CreateProcessWorker thread started!";

    thread_s* _data = static_cast<thread_s*>(var);

    // ShellExecuteEx ( ), used by the elevation fallback below, requires COM to be initialized on the calling thread
    const HRESULT hrCoInit = CoInitializeEx (nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    PROCESS_INFORMATION procinfo = { };
    STARTUPINFO         supinfo  = { };
    SecureZeroMemory  (&supinfo,   sizeof (STARTUPINFO));
    supinfo.cb                   = sizeof (STARTUPINFO);

    LPVOID       lpEnvBlock      = nullptr;
    std::wstring wsEnvBlock;

    // Create a clear and empty environment block for the current user
    if (CreateEnvironmentBlock (&lpEnvBlock, SKIF_Util_GetCurrentUserToken ( ), FALSE))
    {
      // Convert to a nicely stored wstring and add any custom variables to it, in a single pass
      wsEnvBlock   = SKIF_Util_AddEnvironmentBlock (lpEnvBlock, _data->env);

      // Destroy the block once we are done with it
      DestroyEnvironmentBlock (lpEnvBlock);
    }
    else {
      PLOG_ERROR << "Failed to create an environment block for the current user: " << SKIF_Util_GetErrorAsWStr (GetLastError ( ));
    }

    PLOG_INFO                                          << "Creating process...";
    PLOG_INFO_IF  (! _data->path             .empty()) << "Application         : " << _data->path;
    PLOG_INFO_IF  (! _data->parameters       .empty()) << "Parameters          : " << _data->parameters;
    PLOG_INFO_IF  (! _data->parameters_actual.empty() && _data->parameters_actual  != _data->parameters) << "Parameters (actual) : " << _data->parameters_actual;
    PLOG_INFO_IF  (! _data->directory        .empty()) << "Directory           : " << _data->directory;
    // Only the names of the variables: their values may be personal (paths, tokens), and logs get shared for support
    if (! _data->env.empty ( ))
    {
      std::wstring names;

      for (const auto& [name, value] : _data->env)
        names += ((names.empty ( )) ? L"" : L", ") + name + ((value.empty ( )) ? L" (removed)" : L"");

      PLOG_INFO << "Environment         : " << names;
    }

    if (CreateProcessW (
        (_data->path             .empty()) ? NULL : _data->path.c_str(),
        (_data->parameters_actual.empty()) ? NULL : const_cast<wchar_t *>(_data->parameters_actual.c_str()),
        NULL,
        NULL,
        FALSE,
        NORMAL_PRIORITY_CLASS | CREATE_UNICODE_ENVIRONMENT,
        (wsEnvBlock.empty())       ? NULL : const_cast<wchar_t *>(wsEnvBlock.c_str()), // Environment variable block (NULL = inherit SKIF's if the user's block could not be created; an empty block would start the process without any environment variables)
        (_data->directory.empty()) ? NULL : _data->directory.c_str(),
        &supinfo,
        &procinfo))
    {
      PLOG_INFO << "Created process with PID " << procinfo.dwProcessId;

      if (_data->proc != nullptr)
      {
        _data->proc->iReturnCode.store (0);
        _data->proc->hProcess.store    (procinfo.hProcess);
        _data->proc->dwProcessId.store (procinfo.dwProcessId);
      } else // We don't have a proc structure, so the handle is unneeded
        CloseHandle (procinfo.hProcess);

      // Close the external thread handle as we do not use it for anything
      CloseHandle (procinfo.hThread);
    }

    // Use fallback if the primary failed
    else
    {
      DWORD error = GetLastError ( );
      PLOG_WARNING << "CreateProcess failed: " << SKIF_Util_GetErrorAsWStr (error);

      // In case elevation is needed: a process elevated by Windows does not inherit any environment variables (it gets
      //   the default environment of the user), so it is started through an elevated instance of SKIF instead, which
      //     applies them (see SKIF_Util_CreateProcessElevated)
      if (error == ERROR_ELEVATION_REQUIRED && ! _data->path.empty ( ))
      {
        PLOG_INFO << "Attempting elevation fallback (through an elevated instance of SKIF)...";

        HANDLE hProcess    = NULL;
        DWORD  dwProcessId = 0;

        error = SKIF_Util_CreateProcessElevated (_data->path, _data->parameters, _data->directory, _data->env, false, &hProcess, &dwProcessId);

        if (error == NO_ERROR)
        {
          PLOG_INFO << "The operation was successful (PID " << dwProcessId << ").";

          if (_data->proc != nullptr)
          {
            _data->proc->iReturnCode.store (0);
            _data->proc->hProcess.store    (hProcess);
            _data->proc->dwProcessId.store (dwProcessId);
          }

          // We don't have a proc structure, so the handle is unneeded
          else if (hProcess != NULL)
            CloseHandle (hProcess);
        }

        else {
          PLOG_ERROR << "The elevated launch failed: " << SKIF_Util_GetErrorAsWStr (error);

          if (_data->proc != nullptr)
              _data->proc->iReturnCode.store (error);
        }
      }

      // No fallback available
      else {
        PLOG_ERROR << "No fallback was available!";

        if (_data->proc != nullptr)
            _data->proc->iReturnCode.store (error);
      }
    }

    // Free up the memory we allocated
    delete _data;

    if (SUCCEEDED (hrCoInit))
      CoUninitialize ( );

    PLOG_VERBOSE << "SKIF_CreateProcessWorker thread stopped!";

    SetThreadPriority (GetCurrentThread (), THREAD_MODE_BACKGROUND_END);

    return 0;
  }, data, 0x0, nullptr);

  bool threadCreated = (hWorkerThread != NULL);

  if (threadCreated && proc != nullptr)
    proc->hWorkerThread.store (hWorkerThread);
  else if (threadCreated) // We don't have a proc structure, so the handle is unneeded
    CloseHandle (hWorkerThread);
  else // Someting went wrong during thread creation, so free up the memory we allocated earlier
    delete data;

  return threadCreated;
}

// Elevated launches with environment variables (see utility.h)
static constexpr const wchar_t* SKIF_ElevatedLaunchArg = L"SKIF_ElevatedLaunch=";

// The exit code of the elevated instance:
//   0                   failed
//   multiple of 4       a handle to the started process, duplicated into the instance that asked for the launch
//                         (SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE, so it can be monitored
//                           and ended, but nothing more: it is a process of a lower integrity level)
//   odd                 the process ID of the started process (| 1), if the handle could not be duplicated
//   Handles and process IDs are both multiples of 4 on Windows, so the two can be told apart
static constexpr DWORD SKIF_ElevatedLaunchHandleAccess = SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE;

bool
SKIF_Util_IsElevatedLaunch (LPCWSTR lpCmdLine)
{
  return (lpCmdLine != nullptr && StrStrIW (lpCmdLine, SKIF_ElevatedLaunchArg) != nullptr);
}

DWORD
SKIF_Util_ElevatedLaunchWorker (LPCWSTR lpCmdLine)
{
  if (! SKIF_Util_IsElevatedLaunch (lpCmdLine))
    return 0;

  // The path: the quoted part at the start
  const std::wstring_view cmdLine (lpCmdLine);
  const size_t            open  = cmdLine.find (L'"');
  const size_t            close = (open != std::wstring_view::npos) ? cmdLine.find (L'"', open + 1) : std::wstring_view::npos;

  if (close == std::wstring_view::npos || close == open + 1)
    return 0;

  const std::wstring path (cmdLine.substr (open + 1, close - open - 1));

  // <process ID of the requesting instance>:<handle of the section with the request, in that process>
  const wchar_t* arg       = StrStrIW (lpCmdLine, SKIF_ElevatedLaunchArg) + wcslen (SKIF_ElevatedLaunchArg);
  wchar_t*       separator = nullptr;
  const DWORD    parentPid = wcstoul (arg, &separator, 10);

  if (parentPid == 0 || separator == nullptr || *separator != L':')
    return 0;

  const uintptr_t sectionValue = static_cast <uintptr_t> (_wcstoui64 (separator + 1, nullptr, 10));

  if (sectionValue == 0)
    return 0;

  CHandle hParent (OpenProcess (PROCESS_DUP_HANDLE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, parentPid));

  if (hParent.m_h == NULL)
    return 0;

  // Only requests of SKIF itself are carried out: the requesting process must be this same executable
  {
    wchar_t wszSelf   [MAX_PATH * 2] = { };
    wchar_t wszParent [MAX_PATH * 2] = { };
    DWORD   dwParent                 = MAX_PATH * 2;

    if (GetModuleFileNameW (NULL, wszSelf, MAX_PATH * 2) == 0 ||
        ! QueryFullProcessImageNameW (hParent, 0, wszParent, &dwParent) ||
        _wcsicmp (wszSelf, wszParent) != 0)
      return 0;
  }

  // The request: a section of the requesting instance (a 32-bit length, then the JSON in UTF-8)
  std::string request;
  {
    HANDLE hSection = NULL;

    if (! DuplicateHandle (hParent, reinterpret_cast <HANDLE> (sectionValue), GetCurrentProcess ( ), &hSection, FILE_MAP_READ, FALSE, 0))
      return 0;

    CHandle section (hSection);

    const char* view = static_cast <const char*> (MapViewOfFile (section, FILE_MAP_READ, 0, 0, 0));

    if (view == nullptr)
      return 0;

    MEMORY_BASIC_INFORMATION mbi = { };
    uint32_t                 len = 0;

    if (VirtualQuery (view, &mbi, sizeof (mbi)) >= sizeof (mbi) && mbi.RegionSize >= sizeof (uint32_t))
    {
      memcpy (&len, view, sizeof (uint32_t));

      if (len <= mbi.RegionSize - sizeof (uint32_t))
        request.assign (view + sizeof (uint32_t), len);
    }

    UnmapViewOfFile (view);
  }

  const nlohmann::json data = nlohmann::json::parse (request, nullptr, false);

  if (data.is_discarded ( ) || ! data.is_object ( ))
    return 0;

  auto _String = [&](const char* name) -> std::wstring
  {
    auto it = data.find (name);
    return (it != data.end ( ) && it->is_string ( )) ? SK_UTF8ToWideChar (it->get <std::string> ( )) : L"";
  };

  const std::wstring parameters = _String ("Args");
  std::wstring       directory  = _String ("Dir");

  if (directory.empty ( ))
    directory = std::filesystem::path (path).parent_path ( ).wstring ( );

  std::map <std::wstring, std::wstring> env;

  if (auto it = data.find ("Env"); it != data.end ( ) && it->is_object ( ))
  {
    for (const auto& [name, value] : it->items ( ))
      env [SK_UTF8ToWideChar (name)] = (value.is_string ( )) ? SK_UTF8ToWideChar (value.get <std::string> ( )) : L""; // null: removed
  }

  // The environment to start from: that of the requesting instance ("Base", for launches that would otherwise have
  //   inherited it), or else the default environment of the user, as for a launch that is not elevated (SKIF_Util_CreateProcess)
  std::wstring envBlock;

  if (auto it = data.find ("Base"); it != data.end ( ) && it->is_array ( ))
  {
    std::wstring base;

    for (const auto& entry : *it)
    {
      if (entry.is_string ( ))
        base += SK_UTF8ToWideChar (entry.get <std::string> ( )) + L'\0';
    }

    base += L'\0';

    envBlock = SKIF_Util_AddEnvironmentBlock (base.c_str ( ), env);
  }

  else
  {
    LPVOID lpEnvBlock = nullptr;

    if (CreateEnvironmentBlock (&lpEnvBlock, SKIF_Util_GetCurrentUserToken ( ), FALSE))
    {
      envBlock = SKIF_Util_AddEnvironmentBlock (lpEnvBlock, env);
      DestroyEnvironmentBlock (lpEnvBlock);
    }
  }

  // The module name as the first argument (argv[0]), as in SKIF_Util_CreateProcess
  std::wstring commandLine = L"\"" + path + L"\"";

  if (! parameters.empty ( ))
    commandLine += L" " + parameters;

  STARTUPINFOW        si = { };
  PROCESS_INFORMATION pi = { };
  si.cb                  = sizeof (STARTUPINFOW);

  if (! CreateProcessW (path.c_str ( ), commandLine.data ( ), NULL, NULL, FALSE, NORMAL_PRIORITY_CLASS | CREATE_UNICODE_ENVIRONMENT,
                        (envBlock.empty ( )) ? NULL : envBlock.data ( ), directory.c_str ( ), &si, &pi))
    return 0;

  CloseHandle (pi.hThread);

  DWORD  ret     = (pi.dwProcessId | 1);
  HANDLE hTarget = NULL;

  // Hand a handle to the instance that asked for the launch (it is not a child of this one)
  if (DuplicateHandle (GetCurrentProcess ( ), pi.hProcess, hParent, &hTarget, SKIF_ElevatedLaunchHandleAccess, FALSE, 0) && hTarget != NULL)
    ret = static_cast <DWORD> (reinterpret_cast <uintptr_t> (hTarget));

  CloseHandle (pi.hProcess);

  return ret;
}

DWORD
SKIF_Util_CreateProcessElevated (const std::wstring& path, const std::wstring& parameters, const std::wstring& directory, const std::map<std::wstring, std::wstring>& env, bool inheritEnvironment, HANDLE* hProcess, DWORD* dwProcessId)
{
  if (hProcess    != nullptr) *hProcess    = NULL;
  if (dwProcessId != nullptr) *dwProcessId = 0;

  if (path.empty ( ))
    return ERROR_INVALID_PARAMETER;

  nlohmann::json jEnv = nlohmann::json::object ( );

  for (const auto& [name, value] : env)
  {
    if (name.empty ( ))
      continue;

    if (value.empty ( ))
      jEnv [SK_WideCharToUTF8 (name)] = nullptr;
    else
      jEnv [SK_WideCharToUTF8 (name)] = SK_WideCharToUTF8 (value);
  }

  nlohmann::json data = {
    { "Args", SK_WideCharToUTF8 (parameters) },
    { "Dir",  SK_WideCharToUTF8 (directory)  },
    { "Env",  jEnv                           }
  };

  // The environment of this instance, which the launch would otherwise have inherited
  if (inheritEnvironment)
  {
    nlohmann::json base = nlohmann::json::array ( );

    auto lock = SKIF_Util_LockEnvironment ( );

    if (LPWCH pEnv = GetEnvironmentStringsW ( ); pEnv != nullptr)
    {
      for (const wchar_t* entry = pEnv; *entry != L'\0'; entry += wcslen (entry) + 1)
        base.push_back (SK_WideCharToUTF8 (entry));

      FreeEnvironmentStringsW (pEnv);
    }

    data ["Base"] = base;
  }

  // The request goes in an unnamed section of this process, which the elevated instance duplicates from it (so there
  //   is no limit to its size, and it is not readable by anyone else); only the path is on the command line, readable,
  //     so it is what the details of the UAC prompt show
  const std::string payload = data.dump (-1, ' ', false, nlohmann::json::error_handler_t::replace); // Does not throw on invalid UTF-8

  if (payload.size ( ) > 64 * 1024 * 1024)
    return ERROR_BUFFER_OVERFLOW;

  const DWORD sectionSize = static_cast <DWORD> (payload.size ( ) + sizeof (uint32_t));

  CHandle hSection (CreateFileMappingW (INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, sectionSize, NULL));

  if (hSection.m_h == NULL)
    return GetLastError ( );

  {
    char* view = static_cast <char*> (MapViewOfFile (hSection, FILE_MAP_WRITE, 0, 0, sectionSize));

    if (view == nullptr)
      return GetLastError ( );

    const uint32_t len = static_cast <uint32_t> (payload.size ( ));

    memcpy (view,                    &len,           sizeof (uint32_t));
    memcpy (view + sizeof (uint32_t), payload.data ( ), payload.size ( ));

    UnmapViewOfFile (view);
  }

  const std::wstring helperArgs = L"\"" + path + L"\" " + SKIF_ElevatedLaunchArg
                                + std::to_wstring (GetCurrentProcessId ( )) + L":"
                                + std::to_wstring (reinterpret_cast <uintptr_t> (hSection.m_h));

  wchar_t wszSKIF [MAX_PATH * 2] = { };

  if (GetModuleFileNameW (NULL, wszSKIF, MAX_PATH * 2) == 0)
    return GetLastError ( );

  PLOG_INFO << "Starting an elevated instance of SKIF to launch the executable...";

  SHELLEXECUTEINFOW
    sexi              = { };
    sexi.cbSize       = sizeof (SHELLEXECUTEINFOW);
    sexi.lpVerb       = L"runas";
    sexi.lpFile       = wszSKIF;
    sexi.lpParameters = helperArgs.c_str ( );
    sexi.nShow        = SW_HIDE;
    sexi.fMask        = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI | SEE_MASK_NOZONECHECKS;

  // ERROR_CANCELLED if the UAC prompt was declined
  if (! ShellExecuteExW (&sexi))
    return GetLastError ( );

  if (sexi.hProcess == NULL)
    return ERROR_INVALID_HANDLE;

  // The section stays open until the elevated instance is done with it
  DWORD       exitCode = 0;
  const DWORD wait     = WaitForSingleObject (sexi.hProcess, 30000);

  if (wait == WAIT_OBJECT_0)
    GetExitCodeProcess (sexi.hProcess, &exitCode);

  CloseHandle (sexi.hProcess);

  if (wait != WAIT_OBJECT_0)
    return ERROR_TIMEOUT;

  if (exitCode == 0)
    return ERROR_FUNCTION_FAILED;

  // A handle duplicated into this process
  if ((exitCode & 3) == 0)
  {
    HANDLE handle = reinterpret_cast <HANDLE> (static_cast <uintptr_t> (exitCode));

    if (dwProcessId != nullptr)
      *dwProcessId = GetProcessId (handle);

    if (hProcess != nullptr)
      *hProcess = handle;
    else
      CloseHandle (handle);

    return NO_ERROR;
  }

  // Only the process ID: the process can still be monitored (but not ended)
  const DWORD pid = (exitCode & ~static_cast <DWORD> (1));

  if (dwProcessId != nullptr)
    *dwProcessId = pid;

  if (hProcess != nullptr)
  {
    *hProcess = OpenProcess (SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);

    PLOG_WARNING_IF (*hProcess == NULL) << "Could not open the elevated process (PID " << pid << "): " << SKIF_Util_GetErrorAsWStr (GetLastError ( ));
  }

  return NO_ERROR;
}

// Whether Windows would elevate the executable when it is started through ShellExecute (see utility.h)
bool
SKIF_Util_RequiresElevation (const std::wstring& path)
{
  if (path.empty ( ) || PathIsRelativeW (path.c_str ( )) || ! PathFileExistsW (path.c_str ( )))
    return false;

  // Nothing is elevated for a process that already is
  TOKEN_ELEVATION_TYPE elevationType = TokenElevationTypeDefault;
  {
    TOKEN_ELEVATION elevation = { };
    DWORD           cbSize    = 0;

    if (GetTokenInformation (SKIF_Util_GetCurrentUserToken ( ), TokenElevation, &elevation, sizeof (elevation), &cbSize) && elevation.TokenIsElevated != 0)
      return false;

    if (! GetTokenInformation (SKIF_Util_GetCurrentUserToken ( ), TokenElevationType, &elevationType, sizeof (elevationType), &cbSize))
      elevationType = TokenElevationTypeDefault;
  }

  // Compatibility > Run this program as an administrator (for this user, or for all users)
  for (HKEY hRoot : { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE })
  {
    wchar_t wszLayers [1024] = { };
    DWORD   cbLayers         = sizeof (wszLayers) - sizeof (wchar_t);
    DWORD   dwType           = REG_NONE;
    HKEY    hKey             = NULL;

    if (ERROR_SUCCESS != RegOpenKeyExW (hRoot, LR"(SOFTWARE\Microsoft\Windows NT\CurrentVersion\AppCompatFlags\Layers)", 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &hKey))
      continue;

    const LSTATUS status = RegQueryValueExW (hKey, path.c_str ( ), nullptr, &dwType, reinterpret_cast <LPBYTE> (wszLayers), &cbLayers);

    RegCloseKey (hKey);

    if (status == ERROR_SUCCESS && dwType == REG_SZ)
    {
      // Space-separated flags, e.g. "~ RUNASADMIN HIGHDPIAWARE"
      std::wstring layers = SKIF_Util_ToUpperW (wszLayers);
      size_t       pos    = layers.find (L"RUNASADMIN");

      while (pos != std::wstring::npos)
      {
        const bool start = (pos == 0                  || layers [pos - 1]  == L' ');
        const bool end   = (pos + 10 >= layers.size ( ) || layers [pos + 10] == L' ');

        if (start && end)
          return true;

        pos = layers.find (L"RUNASADMIN", pos + 1);
      }
    }
  }

  // The manifest of the executable: requireAdministrator, or highestAvailable for an administrator (whose token is the
  //   limited one of a split token)
  bool required = false;

  if (HMODULE hModule = LoadLibraryExW (path.c_str ( ), NULL, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE); hModule != NULL)
  {
    if (HRSRC hResource = FindResourceW (hModule, MAKEINTRESOURCEW (1), MAKEINTRESOURCEW (24)); hResource != NULL) // CREATEPROCESS_MANIFEST_RESOURCE_ID, RT_MANIFEST
    {
      const DWORD size = SizeofResource (hModule, hResource);

      if (HGLOBAL hData = LoadResource (hModule, hResource); hData != NULL && size != 0)
      {
        if (const char* data = static_cast <const char*> (LockResource (hData)); data != nullptr)
        {
          const std::string_view manifest (data, size);
          const size_t           element = manifest.find ("requestedExecutionLevel");

          if (element != std::string_view::npos)
          {
            const size_t elementEnd = manifest.find ('>', element);
            const auto   attributes = manifest.substr (element, (elementEnd == std::string_view::npos) ? std::string_view::npos : elementEnd - element);

            if (attributes.find ("requireAdministrator") != std::string_view::npos)
              required = true;

            else if (attributes.find ("highestAvailable") != std::string_view::npos)
              required = (elevationType == TokenElevationTypeLimited);
          }
        }
      }
    }

    FreeLibrary (hModule);
  }

  return required;
}

// Base64url without padding (see utility.h)
std::string
SKIF_Util_Base64UrlEncode (std::string_view data)
{
  static constexpr char alphabet [] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

  std::string out;
  out.reserve (((data.size ( ) + 2) / 3) * 4);

  uint32_t buffer = 0;
  int      bits   = 0;

  for (const unsigned char c : data)
  {
    buffer = (buffer << 8) | c;
    bits  += 8;

    while (bits >= 6)
    {
      bits -= 6;
      out.push_back (alphabet [(buffer >> bits) & 0x3F]);
    }
  }

  if (bits > 0)
    out.push_back (alphabet [(buffer << (6 - bits)) & 0x3F]);

  return out;
}

bool
SKIF_Util_Base64UrlDecode (std::string_view text, std::string& out)
{
  out.clear ( );
  out.reserve ((text.size ( ) * 3) / 4);

  uint32_t buffer = 0;
  int      bits   = 0;

  for (const char c : text)
  {
    int value = -1;

    if      (c >= 'A' && c <= 'Z') value = c - 'A';
    else if (c >= 'a' && c <= 'z') value = c - 'a' + 26;
    else if (c >= '0' && c <= '9') value = c - '0' + 52;
    else if (c == '-')             value = 62;
    else if (c == '_')             value = 63;
    else if (c == '=')             break; // Padding (not written, but accepted)
    else
      return false;

    buffer = (buffer << 6) | static_cast <uint32_t> (value);
    bits  += 6;

    if (bits >= 8)
    {
      bits -= 8;
      out.push_back (static_cast <char> ((buffer >> bits) & 0xFF));
    }
  }

  return true;
}



// Windows



// Returns a pseudo handle interpreted as the current process handle
HANDLE
SKIF_Util_GetCurrentProcess (void)
{
  // A pseudo handle is a special constant, currently (HANDLE)-1, that is interpreted as the current process handle.
  // For compatibility with future operating systems, it is best to call GetCurrentProcess instead of hard-coding this constant value.
  static HANDLE
         handle = GetCurrentProcess ( );
  return handle;
}

// Returns a pseudo handle interpreted as the access token associated with a process
HANDLE
SKIF_Util_GetCurrentProcessToken (void)
{
  // A pseudo handle is a special constant, currently (HANDLE)-4, that is interpreted as the current process access token.
  // https://github.com/microsoft/win32metadata/issues/436
  return (HANDLE)(LONG_PTR) -4;
}

// This is not always the same as what SKIF_Util_GetCurrentProcessToken() returns...
// At least not on Windows 7 where CreateEnvironmentBlock() crashes if given a -4 handle...
HANDLE
SKIF_Util_GetCurrentUserToken (void)
{
  // Thread-safe one-time initialization (magic static), so concurrent callers cannot open (and leak) a second token
  static const HANDLE token = [](void) -> HANDLE
  {
    HANDLE hToken = NULL;

    // CreateEnvironmentBlock requires a token with TOKEN_QUERY and TOKEN_DUPLICATE access
    if (! OpenProcessToken (SKIF_Util_GetCurrentProcess ( ), (TOKEN_QUERY | TOKEN_DUPLICATE), &hToken))
      hToken = NULL;

    return hToken;
  } ( );

  return token;
}

// Terminates the process with the given process ID
BOOL
SKIF_Util_TerminateProcess (DWORD dwProcessId, UINT uExitCode)
{
  CHandle hProcess (
    OpenProcess (PROCESS_TERMINATE, FALSE, dwProcessId)
  );

  return
    SKIF_Util_TerminateProcess (hProcess, uExitCode);
}

// Terminates the process of the given handle
BOOL
WINAPI
SKIF_Util_TerminateProcess (HANDLE hProcess, UINT uExitCode)
{
  if (hProcess == NULL || hProcess == INVALID_HANDLE_VALUE) // INVALID_HANDLE_VALUE is also the pseudo-handle of the current process
    return FALSE;

  return
    TerminateProcess (hProcess, uExitCode);
}


// Version information is read by parsing the RT_VERSION resource directly from the file on disk
//   instead of going through GetFileVersionInfoExW ( ). That API maps the file as an image through
//   LoadLibraryExW (LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE), which means the kernel
//   has to create an image section for it -- a point where real-time antivirus filter drivers commonly
//   intercept and scan the file, which can take seconds for large executables not yet scanned.
//   Here only the headers, the resource directory entries along the path to RT_VERSION, and the version
//   resource itself are read (typically less than 10 KB in total), using ordinary file reads.
//   Since only the file itself is read, this matches FILE_VER_GET_NEUTRAL (no .mui files are consulted).

// Reads the raw VS_VERSIONINFO resource of a PE file; returns false if it does not have one
static bool
SKIF_Util_ReadVersionResource (const wchar_t* wszPath, std::vector <uint8_t>& data)
{
  data.clear ( );

  if (wszPath == nullptr || *wszPath == L'\0')
    return false;

  HANDLE hFile = CreateFileW (wszPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (hFile == INVALID_HANDLE_VALUE)
    return false;

  auto _ReadAt = [&](uint64_t offset, void* buffer, DWORD size) -> bool
  {
    LARGE_INTEGER liOffset = { };
    liOffset.QuadPart      = static_cast<LONGLONG> (offset);
    DWORD         dwRead   = 0;

    return SetFilePointerEx (hFile, liOffset, nullptr, FILE_BEGIN) &&
           ReadFile         (hFile, buffer, size, &dwRead, nullptr) && dwRead == size;
  };

  bool ret = false;

  // Single-pass block so we can break out to the cleanup below
  do
  {
    IMAGE_DOS_HEADER dosHeader = { };

    if (! _ReadAt (0, &dosHeader, sizeof (dosHeader)) ||
          dosHeader.e_magic  != IMAGE_DOS_SIGNATURE   ||
          dosHeader.e_lfanew <  static_cast<LONG> (sizeof (IMAGE_DOS_HEADER)))
      break;

    const uint64_t ntOffset = static_cast<uint64_t> (dosHeader.e_lfanew);

    // The signature and file header are the same for 32-bit and 64-bit images
    struct {
      DWORD             Signature;
      IMAGE_FILE_HEADER FileHeader;
    } ntHeaders = { };

    static_assert (sizeof (ntHeaders) == sizeof (DWORD) + sizeof (IMAGE_FILE_HEADER), "Unexpected padding");

    if (! _ReadAt (ntOffset, &ntHeaders, sizeof (ntHeaders)) ||
          ntHeaders.Signature != IMAGE_NT_SIGNATURE)
      break;

    const uint64_t optOffset  = ntOffset + sizeof (ntHeaders);
    const WORD     optSize    = ntHeaders.FileHeader.SizeOfOptionalHeader;
    DWORD          rsrcRVA    = 0;
    DWORD          hdrSize    = 0; // SizeOfHeaders

    // Read the optional header as the larger (64-bit) variant, capped to the size the file says it is
    union {
      WORD                  Magic;
      IMAGE_OPTIONAL_HEADER32 opt32;
      IMAGE_OPTIONAL_HEADER64 opt64;
    } optHeader = { };

    const DWORD optRead = std::min <DWORD> (optSize, sizeof (optHeader));

    if (optRead < sizeof (WORD) || ! _ReadAt (optOffset, &optHeader, optRead))
      break;

    if (optHeader.Magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC && optRead >= offsetof (IMAGE_OPTIONAL_HEADER32, DataDirectory))
    {
      hdrSize = optHeader.opt32.SizeOfHeaders;

      if (optHeader.opt32.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_RESOURCE &&
          optRead >= offsetof (IMAGE_OPTIONAL_HEADER32, DataDirectory) + (IMAGE_DIRECTORY_ENTRY_RESOURCE + 1) * sizeof (IMAGE_DATA_DIRECTORY))
        rsrcRVA = optHeader.opt32.DataDirectory [IMAGE_DIRECTORY_ENTRY_RESOURCE].VirtualAddress;
    }

    else if (optHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC && optRead >= offsetof (IMAGE_OPTIONAL_HEADER64, DataDirectory))
    {
      hdrSize = optHeader.opt64.SizeOfHeaders;

      if (optHeader.opt64.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_RESOURCE &&
          optRead >= offsetof (IMAGE_OPTIONAL_HEADER64, DataDirectory) + (IMAGE_DIRECTORY_ENTRY_RESOURCE + 1) * sizeof (IMAGE_DATA_DIRECTORY))
        rsrcRVA = optHeader.opt64.DataDirectory [IMAGE_DIRECTORY_ENTRY_RESOURCE].VirtualAddress;
    }

    if (rsrcRVA == 0)
      break; // No resources

    // The section table is needed to translate RVAs to file offsets
    const WORD numSections = ntHeaders.FileHeader.NumberOfSections;

    if (numSections == 0 || numSections > 96) // The Windows loader does not accept more than 96 sections
      break;

    std::vector <IMAGE_SECTION_HEADER> sections (numSections);

    if (! _ReadAt (optOffset + optSize, sections.data (), static_cast<DWORD> (sections.size () * sizeof (IMAGE_SECTION_HEADER))))
      break;

    // Translates an RVA to a file offset, also ensuring that 'size' bytes are backed by the file
    auto _RvaToOffset = [&](DWORD rva, DWORD size, uint64_t& offset) -> bool
    {
      for (const auto& section : sections)
      {
        if (rva >= section.VirtualAddress && rva - section.VirtualAddress < std::max (section.Misc.VirtualSize, section.SizeOfRawData))
        {
          const DWORD delta = rva - section.VirtualAddress;

          if (static_cast<uint64_t> (delta) + size > section.SizeOfRawData)
            return false; // Not backed by raw data in the file

          offset = static_cast<uint64_t> (section.PointerToRawData) + delta;
          return true;
        }
      }

      // RVAs within the headers map 1:1 to file offsets
      if (static_cast<uint64_t> (rva) + size <= hdrSize)
      {
        offset = rva;
        return true;
      }

      return false;
    };

    // Reads the entries of a resource directory (offset relative to the start of the resource section)
    auto _ReadDirectory = [&](DWORD dirOffset, std::vector <IMAGE_RESOURCE_DIRECTORY_ENTRY>& entries) -> bool
    {
      entries.clear ( );

      IMAGE_RESOURCE_DIRECTORY dir    = { };
      uint64_t                 offset = 0;

      if (! _RvaToOffset (rsrcRVA + dirOffset, sizeof (dir), offset) ||
          ! _ReadAt      (offset, &dir, sizeof (dir)))
        return false;

      const DWORD count = static_cast<DWORD> (dir.NumberOfNamedEntries) + dir.NumberOfIdEntries;

      if (count == 0 || count > 4096) // Sanity limit
        return false;

      entries.resize (count);

      const DWORD bytes = count * sizeof (IMAGE_RESOURCE_DIRECTORY_ENTRY);

      return _RvaToOffset (rsrcRVA + dirOffset + sizeof (dir), bytes, offset) &&
             _ReadAt      (offset, entries.data (), bytes);
    };

    // Picks the entry with the given integer ID, or the first entry if fallbackToFirst is set
    auto _FindEntry = [](const std::vector <IMAGE_RESOURCE_DIRECTORY_ENTRY>& entries, WORD id, bool fallbackToFirst) -> const IMAGE_RESOURCE_DIRECTORY_ENTRY*
    {
      for (const auto& entry : entries)
        if (! entry.NameIsString && entry.Id == id)
          return &entry;

      return (fallbackToFirst && ! entries.empty ()) ? &entries.front () : nullptr;
    };

    std::vector <IMAGE_RESOURCE_DIRECTORY_ENTRY> entries;

    // Level 1: resource type
    if (! _ReadDirectory (0, entries))
      break;

    const IMAGE_RESOURCE_DIRECTORY_ENTRY* entry = _FindEntry (entries, static_cast<WORD> (reinterpret_cast<ULONG_PTR> (RT_VERSION)), false);

    if (entry == nullptr || ! entry->DataIsDirectory)
      break;

    // Level 2: resource name (VS_VERSION_INFO is ID 1)
    if (! _ReadDirectory (entry->OffsetToDirectory, entries))
      break;

    entry = _FindEntry (entries, 1, true);

    if (entry == nullptr || ! entry->DataIsDirectory)
      break;

    // Level 3: language -- prefer neutral, then the user's UI language, then English (US), then whatever comes first
    if (! _ReadDirectory (entry->OffsetToDirectory, entries))
      break;

    entry = _FindEntry (entries, MAKELANGID (LANG_NEUTRAL, SUBLANG_NEUTRAL), false);
    if (entry == nullptr)
      entry = _FindEntry (entries, GetUserDefaultUILanguage ( ), false);
    if (entry == nullptr)
      entry = _FindEntry (entries, MAKELANGID (LANG_ENGLISH, SUBLANG_ENGLISH_US), true);

    if (entry == nullptr || entry->DataIsDirectory)
      break;

    IMAGE_RESOURCE_DATA_ENTRY dataEntry = { };
    uint64_t                  offset    = 0;

    if (! _RvaToOffset (rsrcRVA + entry->OffsetToData, sizeof (dataEntry), offset) ||
        ! _ReadAt      (offset, &dataEntry, sizeof (dataEntry)))
      break;

    // VS_VERSIONINFO.wLength is a WORD, so a valid version resource can never exceed 64 KB (plus some padding)
    if (dataEntry.Size < 6 || dataEntry.Size > 0x10000 + 16)
      break;

    // OffsetToData is an RVA, not an offset relative to the resource section
    if (! _RvaToOffset (dataEntry.OffsetToData, dataEntry.Size, offset))
      break;

    data.resize (dataEntry.Size);

    if (! _ReadAt (offset, data.data (), dataEntry.Size))
      break;

    ret = true;
  } while (false);

  CloseHandle (hFile);

  if (! ret)
    data.clear ( );

  return ret;
}

// A block within a VS_VERSIONINFO resource (VS_VERSIONINFO, StringFileInfo, StringTable, String, VarFileInfo, Var)
struct SKIF_VersionBlock {
  size_t         end         = 0;       // Offset of the end of the block
  const wchar_t* key         = nullptr; // Not necessarily null-terminated within bounds; use keyLength
  size_t         keyLength   = 0;
  size_t         valueOffset = 0;
  size_t         valueBytes  = 0;
  size_t         childOffset = 0;       // Offset of the first child block
  bool           isText      = false;
};

static bool
SKIF_Util_ParseVersionBlock (const std::vector <uint8_t>& data, size_t offset, size_t limit, SKIF_VersionBlock& block)
{
  auto _Align4 = [](size_t value) -> size_t { return (value + 3) & ~static_cast<size_t> (3); };

  limit = std::min (limit, data.size ( ));

  if (offset % 2 != 0 || offset + 6 > limit)
    return false;

  WORD header [3] = { }; // wLength, wValueLength, wType
  memcpy (header, &data [offset], sizeof (header));

  if (header [0] < 6 || offset + header [0] > limit)
    return false;

  block.end       = offset + header [0];
  block.isText    = (header [2] == 1);
  block.key       = reinterpret_cast<const wchar_t*> (&data [offset + 6]);
  block.keyLength = 0;

  // The key is a null-terminated UTF-16 string
  size_t pos = offset + 6;

  while (pos + 2 <= block.end && (data [pos] != 0 || data [pos + 1] != 0))
  {
    pos += 2;
    block.keyLength++;
  }

  if (pos + 2 > block.end)
    return false; // Unterminated key

  block.valueOffset = std::min (_Align4 (pos + 2), block.end);

  // wValueLength is in characters for text values and in bytes for binary values,
  //   although some tools write it in bytes for text values as well, so clamp it to the block
  block.valueBytes  = std::min <size_t> (block.isText ? header [1] * sizeof (wchar_t) : header [1], block.end - block.valueOffset);
  block.childOffset = std::min (_Align4 (block.valueOffset + block.valueBytes), block.end);

  return true;
}

// Calls the callback for each child block; stops early if the callback returns false
template <typename _Fn>
static void
SKIF_Util_ForEachVersionChild (const std::vector <uint8_t>& data, const SKIF_VersionBlock& parent, _Fn callback)
{
  size_t offset = parent.childOffset;

  while (offset + 6 <= parent.end)
  {
    SKIF_VersionBlock child;

    if (! SKIF_Util_ParseVersionBlock (data, offset, parent.end, child))
      break;

    if (! callback (child))
      break;

    offset = (child.end + 3) & ~static_cast<size_t> (3);
  }
}

static bool
SKIF_Util_VersionKeyEquals (const SKIF_VersionBlock& block, const wchar_t* key)
{
  const size_t length = wcslen (key);

  return block.keyLength == length && _wcsnicmp (block.key, key, length) == 0;
}

// Looks up a string (e.g. L"ProductName") in the StringFileInfo of a raw VS_VERSIONINFO resource.
//   Uses the string table of the first translation listed in VarFileInfo (same as the previous
//   VerQueryValueW ( ) based lookups did), falling back to the first string table if there is no match.
static std::wstring
SKIF_Util_QueryVersionString (const std::vector <uint8_t>& data, const wchar_t* wszName)
{
  SKIF_VersionBlock root;

  if (! SKIF_Util_ParseVersionBlock (data, 0, data.size ( ), root) ||
      ! SKIF_Util_VersionKeyEquals  (root, L"VS_VERSION_INFO"))
    return L"";

  // Find the first translation (language + code page)
  wchar_t wszTranslation [9] = { };

  SKIF_Util_ForEachVersionChild (data, root, [&](const SKIF_VersionBlock& fileInfo)
  {
    if (! SKIF_Util_VersionKeyEquals (fileInfo, L"VarFileInfo"))
      return true;

    SKIF_Util_ForEachVersionChild (data, fileInfo, [&](const SKIF_VersionBlock& var)
    {
      if (SKIF_Util_VersionKeyEquals (var, L"Translation") && var.valueBytes >= 4)
      {
        WORD translation [2] = { }; // Language, code page
        memcpy (translation, &data [var.valueOffset], sizeof (translation));
        _snwprintf_s (wszTranslation, _TRUNCATE, L"%04x%04x", translation [0], translation [1]);
        return false;
      }

      return true;
    });

    return false;
  });

  std::wstring ret;

  SKIF_Util_ForEachVersionChild (data, root, [&](const SKIF_VersionBlock& fileInfo)
  {
    if (! SKIF_Util_VersionKeyEquals (fileInfo, L"StringFileInfo"))
      return true;

    // Pick the string table of the translation, or the first one if there is no match
    bool              found = false;
    SKIF_VersionBlock table;

    SKIF_Util_ForEachVersionChild (data, fileInfo, [&](const SKIF_VersionBlock& child)
    {
      if (! found)
      {
        table = child;
        found = true;
      }

      if (wszTranslation [0] != L'\0' && SKIF_Util_VersionKeyEquals (child, wszTranslation))
      {
        table = child;
        return false;
      }

      return true;
    });

    if (! found)
      return false;

    SKIF_Util_ForEachVersionChild (data, table, [&](const SKIF_VersionBlock& string)
    {
      if (! SKIF_Util_VersionKeyEquals (string, wszName))
        return true;

      // Read up until the null terminator or the end of the value, whichever comes first
      const wchar_t* value  = reinterpret_cast<const wchar_t*> (&data [string.valueOffset]);
      size_t         length = 0;

      // Use the whole remainder of the block in case wValueLength is wrong
      const size_t   maxLength = (string.end - string.valueOffset) / sizeof (wchar_t);

      while (length < maxLength && value [length] != L'\0')
        length++;

      ret.assign (value, length);
      return false;
    });

    return false;
  });

  return ret;
}

std::wstring
SKIF_Util_GetSpecialKDLLVersion (const wchar_t* wszName)
{
  if (! wszName)
    return L"";

  DWORD start = SKIF_Util_timeGetTime1 ( );

  std::vector <uint8_t> data;
  std::wstring          version;

  if (SKIF_Util_ReadVersionResource (wszName, data))
  {
    std::wstring product = SKIF_Util_QueryVersionString (data, L"ProductName");

    if (StrStrIW (product.c_str ( ), L"Special K"))
      version = SKIF_Util_QueryVersionString (data, L"ProductVersion");
  }

  DWORD stop = SKIF_Util_timeGetTime1 ( );

  PLOG_DEBUG << "Processing took " << (stop - start) << " ms.";

  return version;
}

std::wstring
SKIF_Util_GetFileVersion (const wchar_t* wszName)
{
  if (! wszName)
    return L"";

  DWORD start = SKIF_Util_timeGetTime1 ( );

  std::vector <uint8_t> data;

  if (! SKIF_Util_ReadVersionResource (wszName, data))
    return L"N/A";

  std::wstring description = SKIF_Util_QueryVersionString (data, L"FileDescription");

  if (description.empty ( ))
    description = SKIF_Util_QueryVersionString (data, L"ProductName");

  std::wstring version     = SKIF_Util_QueryVersionString (data, L"FileVersion");

  if (version.empty ( ))
    version     = SKIF_Util_QueryVersionString (data, L"ProductVersion");

  if (description.empty ( ) && version.empty ( ))
    return L"  ";

  DWORD stop = SKIF_Util_timeGetTime1 ( );

  PLOG_DEBUG << "Processing took " << (stop - start) << " ms.";

  return version;
}

std::wstring
SKIF_Util_GetProductName (const wchar_t* wszName)
{
  if (! wszName)
    return L"";

  DWORD start = SKIF_Util_timeGetTime1 ( );

  std::vector <uint8_t> data;
  std::wstring          productName;

  if (SKIF_Util_ReadVersionResource (wszName, data))
  {
    productName = SKIF_Util_QueryVersionString (data, L"ProductName");

    // The product name can sometimes include leading or trailing spaces
    //   (e.g. the FarCry.exe executable), so let us trim any of those
    SKIF_Util_TrimSpacesW (productName);
  }

  DWORD stop = SKIF_Util_timeGetTime1 ( );

  PLOG_DEBUG << "Processing took " << (stop - start) << " ms.";

  return productName;
}

/*
  Returns 0 for errors, 1 for x86, 2 for x64, and -1 for unknown types
*/
PEBitness
SKIF_Util_GetBinaryType (const LPCTSTR pszPathToBinary)
{
  PEBitness arch = PEBitness_Invalid;

  // Only the DOS header and the start of the NT headers are needed, so read those directly instead of
  //   mapping the whole image (SEC_IMAGE) and using DbgHelp's ImageNtHeader ( ) behind a global lock
  HANDLE hFile = CreateFile (pszPathToBinary, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
  if (hFile != INVALID_HANDLE_VALUE)
  {
    IMAGE_DOS_HEADER dosHeader = { };
    DWORD            dwRead    = 0;

    if (ReadFile (hFile, &dosHeader, sizeof (dosHeader), &dwRead, NULL) && dwRead == sizeof (dosHeader) &&
                   dosHeader.e_magic  == IMAGE_DOS_SIGNATURE &&
                   dosHeader.e_lfanew >= static_cast<LONG> (sizeof (IMAGE_DOS_HEADER)))
    {
      // The signature and file header are the same for 32-bit and 64-bit images
      struct {
        DWORD             Signature;
        IMAGE_FILE_HEADER FileHeader;
      } ntHeaders = { };

      static_assert (sizeof (ntHeaders) == sizeof (DWORD) + sizeof (IMAGE_FILE_HEADER), "Unexpected padding");

      LARGE_INTEGER liOffset = { };
      liOffset.QuadPart      = dosHeader.e_lfanew;

      if (SetFilePointerEx (hFile, liOffset, NULL, FILE_BEGIN) &&
          ReadFile (hFile, &ntHeaders, sizeof (ntHeaders), &dwRead, NULL) && dwRead == sizeof (ntHeaders) &&
                           ntHeaders.Signature == IMAGE_NT_SIGNATURE)
      {
        switch (ntHeaders.FileHeader.Machine)
        {
          case IMAGE_FILE_MACHINE_I386:
            arch = PEBitness_32bit;
            break;
          case IMAGE_FILE_MACHINE_AMD64:
            arch = PEBitness_64bit;
            break;
          default:
            arch = PEBitness_Unknown;
        }
      }
    }

    CloseHandle (hFile);
  }

  return arch;
}

BOOL
WINAPI
SKIF_Util_CompactWorkingSet (void)
{
  using EmptyWorkingSet_pfn =
    BOOL (WINAPI *)(HANDLE hProcess);

  static EmptyWorkingSet_pfn
    SKIF_EmptyWorkingSet =
        (EmptyWorkingSet_pfn)GetProcAddress (LoadLibraryEx (L"kernel32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32),
     "K32EmptyWorkingSet");

  // Windows Vista fallback
  SK_RunOnce (
    if (SKIF_EmptyWorkingSet == nullptr)
    {
      SKIF_EmptyWorkingSet =
          (EmptyWorkingSet_pfn)GetProcAddress (LoadLibraryEx (L"psapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32),
       "K32EmptyWorkingSet");
    }
  )

  if (SKIF_EmptyWorkingSet == nullptr)
    return FALSE;

  return
    SKIF_EmptyWorkingSet (
      SKIF_Util_GetCurrentProcess ()
    );
}

HybridDetect::PROCESSOR_INFO*
SKIF_Util_GetProcessInfoHybridDetect (void)
{
  // Thread-safe one-time initialization: SKIF starts it on a thread of its own (it moves that thread across every logical
  //   processor, which can take tens of ms), and anything asking earlier waits for it
  static HybridDetect::PROCESSOR_INFO procInfo = [](void)
  {
    HybridDetect::PROCESSOR_INFO info;

    DWORD dwStart = SKIF_Util_timeGetTime1 ( );

    // Use Intel's HybridDetect to retrieve processor capabilities
    HybridDetect::GetProcessorInfo (info);
    PLOG_INFO << "Detected CPU model: " << info.brandString << ((info.hybrid) ? " (Hybrid)" : "") << " (in " << (SKIF_Util_timeGetTime1 ( ) - dwStart) << " ms)";

    return info;
  } ( );

  return &procInfo;
}

BOOL
WINAPI
SKIF_Util_GetLogicalProcessorInformation (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION Buffer, PDWORD ReturnedLength)
{
  using GetLogicalProcessorInformation_pfn =
    BOOL (WINAPI *)(PSYSTEM_LOGICAL_PROCESSOR_INFORMATION Buffer, PDWORD ReturnedLength);

  static GetLogicalProcessorInformation_pfn
    SKIF_GetLogicalProcessorInformation =
        (GetLogicalProcessorInformation_pfn)GetProcAddress (LoadLibraryEx (L"kernel32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32),
        "GetLogicalProcessorInformation");

  if (SKIF_GetLogicalProcessorInformation == nullptr)
    return FALSE;

  return SKIF_GetLogicalProcessorInformation (Buffer, ReturnedLength);
}

BOOL
WINAPI
SKIF_Util_GetLogicalProcessorInformationEx (LOGICAL_PROCESSOR_RELATIONSHIP RelationshipType, PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX Buffer, PDWORD ReturnedLength)
{
  using GetLogicalProcessorInformationEx_pfn =
    BOOL (WINAPI *)(LOGICAL_PROCESSOR_RELATIONSHIP RelationshipType, PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX Buffer, PDWORD ReturnedLength);

  static GetLogicalProcessorInformationEx_pfn
    SKIF_GetLogicalProcessorInformationEx =
        (GetLogicalProcessorInformationEx_pfn)GetProcAddress (LoadLibraryEx (L"kernel32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32),
        "GetLogicalProcessorInformationEx");

  if (SKIF_GetLogicalProcessorInformationEx == nullptr)
    return FALSE;

  return SKIF_GetLogicalProcessorInformationEx (RelationshipType, Buffer, ReturnedLength);
}

BOOL
WINAPI
SKIF_Util_GetSystemCpuSetInformation (PSYSTEM_CPU_SET_INFORMATION Information, ULONG BufferLength, PULONG ReturnedLength, HANDLE Process, ULONG Flags)
{
  using GetSystemCpuSetInformation_pfn =
    BOOL (WINAPI *)(PSYSTEM_CPU_SET_INFORMATION Information, ULONG BufferLength, PULONG ReturnedLength, HANDLE Process, ULONG Flags);

  static GetSystemCpuSetInformation_pfn
    SKIF_GetSystemCpuSetInformation =
        (GetSystemCpuSetInformation_pfn)GetProcAddress (LoadLibraryEx (L"kernel32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32),
        "GetSystemCpuSetInformation");

  if (SKIF_GetSystemCpuSetInformation == nullptr)
    return FALSE;

  return SKIF_GetSystemCpuSetInformation (Information, BufferLength, ReturnedLength, Process, Flags);
}

bool
SKIF_Util_SetThreadPrefersECores (void)
{
  if (! SKIF_Util_IsWindows10OrGreater ( ))
    return false;

  HybridDetect::PROCESSOR_INFO procInfo = *SKIF_Util_GetProcessInfoHybridDetect ( );

  bool succeeded = false;

  // From Intel's Game Dev Guide for 12th Gen Intel Core Processor:
  //  - CPU Sets provide APIs to declare application thread affinity in a "soft" manner that is compatible with OS power management (unlike the ThreadAffinityMask APIs).
  //  - SetThreadAffinityMask() is in the "strong" affinity class of Windows API functions.
  //
  // Enforcing E-core usage at the thread level using CPU sets seems pretty spotty with little effect, according to Intel VTune Profiler,
  //   however setting it using an affinity mask means any new child process inherits the affinity mask, which we absolutely do not want!
  if (procInfo.hybrid)
  {

#ifdef ENABLE_CPU_SETS
    succeeded =
      (1 == HybridDetect::RunOn (procInfo, HybridDetect::CoreTypes::INTEL_ATOM, procInfo.cpuSets   [HybridDetect::CoreTypes::ANY]));

    PLOG_VERBOSE_IF(succeeded) << "The CPU set of the thread was set to E-cores!";
#else
    false; // Do not use affinity mask as this is inherited by any spawned child process!
    //(1 == HybridDetect::RunOn (procInfo, HybridDetect::CoreTypes::INTEL_ATOM, procInfo.coreMasks [HybridDetect::CoreTypes::ANY]));

    PLOG_VERBOSE_IF(succeeded) << "The affinity mask of the thread was set to E-cores!";
#endif
  }

  return succeeded;
}

// Used for short bursts of work that the user waits on (the library loading at launch), on a process that prefers the
//   E-cores (SKIF_Util_SetProcessPrefersECores). Not logged here: callers may use it for several threads at once.
bool
SKIF_Util_SetThreadPrefersPCores (void)
{
  if (! SKIF_Util_IsWindows10OrGreater ( ))
    return false;

  HybridDetect::PROCESSOR_INFO procInfo = *SKIF_Util_GetProcessInfoHybridDetect ( );

  bool succeeded = false;

  // See SKIF_Util_SetThreadPrefersECores ( ) on CPU sets vs. affinity masks
  if (procInfo.hybrid)
  {
#ifdef ENABLE_CPU_SETS
    succeeded =
      (1 == HybridDetect::RunOn (procInfo, HybridDetect::CoreTypes::INTEL_CORE, procInfo.cpuSets   [HybridDetect::CoreTypes::ANY]));
#endif
  }

  return succeeded;
}

BOOL
WINAPI
SKIF_Util_SetThreadInformation (HANDLE hThread, THREAD_INFORMATION_CLASS ThreadInformationClass, LPVOID ThreadInformation, DWORD ThreadInformationSize)
{
  using SetThreadInformation_pfn =
    BOOL (WINAPI *)(HANDLE hThread, THREAD_INFORMATION_CLASS ThreadInformationClass, LPVOID ThreadInformation, DWORD ThreadInformationSize);

  static SetThreadInformation_pfn
    SKIF_SetThreadInformation =
        (SetThreadInformation_pfn)GetProcAddress (LoadLibraryEx (L"kernel32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32),
        "SetThreadInformation");

  if (SKIF_SetThreadInformation == nullptr)
    return FALSE;

  return SKIF_SetThreadInformation (hThread, ThreadInformationClass, ThreadInformation, ThreadInformationSize);
}

HRESULT
WINAPI
SKIF_Util_SetThreadDescription (HANDLE hThread, PCWSTR lpThreadDescription)
{
  using SetThreadDescription_pfn =
    HRESULT (WINAPI *)(HANDLE hThread, PCWSTR lpThreadDescription);

  // SetThreadDescription is exported by KernelBase.dll from Win10v1607 and onward.
  // Kernel32.dll just forwards to KernelBase.dll; only from Win10v1703 and onward.
  static SetThreadDescription_pfn
    SKIF_SetThreadDescription =
        (SetThreadDescription_pfn)GetProcAddress (LoadLibraryEx (L"KernelBase.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32),
        "SetThreadDescription");

  if (SKIF_SetThreadDescription == nullptr)
    return E_NOTIMPL;

  return SKIF_SetThreadDescription (hThread, lpThreadDescription);
}

// Falls back to GetSystemTimeAsFileTime ( ) (lower precision) if GetSystemTimePreciseAsFileTime ( ) isn't available
VOID
WINAPI
SKIF_Util_GetSystemTimePreciseAsFileTime (LPFILETIME lpSystemTimeAsFileTime)
{
  using GetSystemTimePreciseAsFileTime_pfn =
    VOID (WINAPI *)(LPFILETIME lpSystemTimeAsFileTime);

  static GetSystemTimePreciseAsFileTime_pfn
    SKIF_GetSystemTimePreciseAsFileTime =
        (GetSystemTimePreciseAsFileTime_pfn)GetProcAddress (LoadLibraryEx (L"kernel32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32),
        "GetSystemTimePreciseAsFileTime");

  if (SKIF_GetSystemTimePreciseAsFileTime == nullptr)
    return GetSystemTimeAsFileTime (lpSystemTimeAsFileTime);

  return SKIF_GetSystemTimePreciseAsFileTime (lpSystemTimeAsFileTime);
}

BOOL
WINAPI
SKIF_Util_SetThreadSelectedCpuSets (HANDLE hThread, const ULONG* CpuSetIds, ULONG CpuSetIdCount)
{
  using SetThreadSelectedCpuSets_pfn =
    BOOL (WINAPI *)(HANDLE Thread, const ULONG* CpuSetIds, ULONG CpuSetIdCount);

  static SetThreadSelectedCpuSets_pfn
    SKIF_SetThreadSelectedCpuSets =
        (SetThreadSelectedCpuSets_pfn)GetProcAddress (LoadLibraryEx (L"kernel32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32),
        "SetThreadSelectedCpuSets");

  if (SKIF_SetThreadSelectedCpuSets == nullptr)
    return FALSE;

  return SKIF_SetThreadSelectedCpuSets (hThread, CpuSetIds, CpuSetIdCount);
}

BOOL
WINAPI
SKIF_Util_SetThreadGroupAffinity (HANDLE hThread, const GROUP_AFFINITY* GroupAffinity, PGROUP_AFFINITY PreviousGroupAffinity)
{
  using SetThreadGroupAffinity_pfn =
    BOOL (WINAPI *)(HANDLE hThread, const GROUP_AFFINITY* GroupAffinity, PGROUP_AFFINITY PreviousGroupAffinity);

  static SetThreadGroupAffinity_pfn
    SKIF_SetThreadGroupAffinity =
        (SetThreadGroupAffinity_pfn)GetProcAddress (LoadLibraryEx(L"kernel32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32),
        "SetThreadGroupAffinity");

  if (SKIF_SetThreadGroupAffinity == nullptr)
    return 0;

  return SKIF_SetThreadGroupAffinity (hThread, GroupAffinity, PreviousGroupAffinity);
}

// Sets the power throttling execution speed (EcoQoS) of a thread
//   1 = enable; 0 = disable; -1 = auto-managed
bool
SKIF_Util_SetThreadPowerThrottling (HANDLE threadHandle, INT state)
{
  THREAD_POWER_THROTTLING_STATE throttlingState;
  ZeroMemory(&throttlingState, sizeof(throttlingState));

  throttlingState.Version     =                THREAD_POWER_THROTTLING_CURRENT_VERSION;
  throttlingState.ControlMask = (state > -1) ? THREAD_POWER_THROTTLING_EXECUTION_SPEED : 0;
  throttlingState.StateMask   = (state == 1) ? THREAD_POWER_THROTTLING_EXECUTION_SPEED : 0;

  return SKIF_Util_SetThreadInformation (threadHandle, ThreadPowerThrottling, &throttlingState, sizeof(throttlingState));
}

// Sets the memory priority of a thread
bool
SKIF_Util_SetThreadMemoryPriority (HANDLE threadHandle, ULONG memoryPriority)
{
  SKIF_MEMORY_PRIORITY_INFORMATION memoryPriorityInfo;
  ZeroMemory(&memoryPriorityInfo, sizeof(memoryPriorityInfo));

  memoryPriorityInfo.MemoryPriority = memoryPriority;

  return SKIF_Util_SetThreadInformation (threadHandle, ThreadMemoryPriority, &memoryPriorityInfo, sizeof(memoryPriorityInfo));
}

// Is CPU a hybrid CPU (e.g. Intel 12th Gen or later)?
bool
SKIF_Util_IsHybridCPU (void)
{
  if (! SKIF_Util_IsWindows10OrGreater ( ))
    return false;

  return SKIF_Util_GetProcessInfoHybridDetect ( )->hybrid;
}

// Sets the default CPU set of a process to E-cores
// This has is most noticable on E cores when using software rendering (WARP)!
bool
SKIF_Util_SetProcessPrefersECores (void)
{
  if (! SKIF_Util_IsWindows10OrGreater ( ))
    return false;

  HybridDetect::PROCESSOR_INFO procInfo = *SKIF_Util_GetProcessInfoHybridDetect ( );

  bool succeeded = false;

  // From Intel's Game Dev Guide for 12th Gen Intel Core Processor:
  //  - CPU Sets provide APIs to declare application thread affinity in a "soft" manner that is compatible with OS power management (unlike the ThreadAffinityMask APIs).
  //  - SetThreadAffinityMask() is in the "strong" affinity class of Windows API functions.
  //
  // Enforcing E-core usage at the thread level using CPU sets seems pretty spotty with little effect, according to Intel VTune Profiler,
  //   however setting it using an affinity mask means any new child process inherits the affinity mask, which we absolutely do not want!
  if (procInfo.hybrid)
  {
    succeeded =
#ifdef ENABLE_CPU_SETS
      (1 == HybridDetect::RunProcOn (procInfo, SKIF_Util_GetCurrentProcess(), HybridDetect::CoreTypes::INTEL_ATOM, procInfo.cpuSets   [HybridDetect::CoreTypes::ANY]));

    PLOG_VERBOSE_IF(succeeded) << "The default CPU set of the process was set to E-cores!";
#else
      false; // Do not use affinity mask as this is inherited by any spawned child process!
    //(1 == HybridDetect::RunProcOn (procInfo, SKIF_Util_GetCurrentProcess(), HybridDetect::CoreTypes::INTEL_ATOM, procInfo.coreMasks [HybridDetect::CoreTypes::ANY]));

  //PLOG_VERBOSE_IF(succeeded) << "The affinity mask of the process was set to E-cores!";
#endif
  }

  return succeeded;
}

bool
SKIF_Util_SetProcessPrefersAnyCores (void)
{
  if (! SKIF_Util_IsWindows10OrGreater ( ))
    return false;

  HybridDetect::PROCESSOR_INFO procInfo = *SKIF_Util_GetProcessInfoHybridDetect ( );

  bool succeeded = false;

  // From Intel's Game Dev Guide for 12th Gen Intel Core Processor:
  //  - CPU Sets provide APIs to declare application thread affinity in a "soft" manner that is compatible with OS power management (unlike the ThreadAffinityMask APIs).
  //  - SetThreadAffinityMask() is in the "strong" affinity class of Windows API functions.
  //
  // Enforcing E-core usage at the thread level using CPU sets seems pretty spotty with little effect, according to Intel VTune Profiler,
  //   however setting it using an affinity mask means any new child process inherits the affinity mask, which we absolutely do not want!
  if (procInfo.hybrid)
  {
    succeeded =
#ifdef ENABLE_CPU_SETS
      (1 == HybridDetect::RunProcOn (procInfo, SKIF_Util_GetCurrentProcess(), HybridDetect::CoreTypes::ANY, procInfo.cpuSets   [HybridDetect::CoreTypes::ANY]));

    PLOG_VERBOSE_IF(succeeded) << "The default CPU set of the process was set to E-cores!";
#else
      false; // Do not use affinity mask as this is inherited by any spawned child process!
    //(1 == HybridDetect::RunProcOn (procInfo, SKIF_Util_GetCurrentProcess(), HybridDetect::CoreTypes::ANY, procInfo.coreMasks [HybridDetect::CoreTypes::ANY]));

  //PLOG_VERBOSE_IF(succeeded) << "The affinity mask of the process was set to E-cores!";
#endif
  }

  return succeeded;
}

BOOL
WINAPI
SKIF_Util_SetProcessDefaultCpuSets (HANDLE hProcess, const ULONG* CpuSetIds, ULONG CpuSetIdCount)
{
  using SetProcessDefaultCpuSets_pfn =
    BOOL (WINAPI *)(HANDLE Thread, const ULONG* CpuSetIds, ULONG CpuSetIdCount);

  static SetProcessDefaultCpuSets_pfn
    SKIF_SetProcessDefaultCpuSets =
        (SetProcessDefaultCpuSets_pfn)GetProcAddress (LoadLibraryEx (L"kernel32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32),
        "SetProcessDefaultCpuSets");

  if (SKIF_SetProcessDefaultCpuSets == nullptr)
    return FALSE;

  return SKIF_SetProcessDefaultCpuSets (hProcess, CpuSetIds, CpuSetIdCount);
}

BOOL
WINAPI
SKIF_Util_SetProcessInformation (HANDLE hProcess, PROCESS_INFORMATION_CLASS ProcessInformationClass, LPVOID ProcessInformation, DWORD ProcessInformationSize)
{
  // SetProcessInformation (Windows 8+)
  using SetProcessInformation_pfn =
    BOOL (WINAPI *)(HANDLE, PROCESS_INFORMATION_CLASS, LPVOID, DWORD);

  static SetProcessInformation_pfn
    SKIF_SetProcessInformation =
        (SetProcessInformation_pfn)GetProcAddress (LoadLibraryEx (L"kernel32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32),
        "SetProcessInformation");

  if (SKIF_SetProcessInformation == nullptr)
    return FALSE;

  return SKIF_SetProcessInformation (hProcess, ProcessInformationClass, ProcessInformation, ProcessInformationSize);
}

// Sets the power throttling execution speed (EcoQoS) of a process
//   1 = enable; 0 = disable; -1 = auto-managed
bool
SKIF_Util_SetProcessPowerThrottling (HANDLE processHandle, INT state)
{
  PROCESS_POWER_THROTTLING_STATE throttlingState;
  ZeroMemory(&throttlingState, sizeof(throttlingState));

  throttlingState.Version     =                PROCESS_POWER_THROTTLING_CURRENT_VERSION;
  throttlingState.ControlMask = (state > -1) ? PROCESS_POWER_THROTTLING_EXECUTION_SPEED : 0;
  throttlingState.StateMask   = (state == 1) ? PROCESS_POWER_THROTTLING_EXECUTION_SPEED : 0;

  return SKIF_Util_SetProcessInformation (processHandle, ProcessPowerThrottling, &throttlingState, sizeof(throttlingState));
}

// Sets the memory priority of a process
bool
SKIF_Util_SetProcessMemoryPriority (HANDLE processHandle, ULONG memoryPriority)
{
  SKIF_MEMORY_PRIORITY_INFORMATION memoryPriorityInfo;
  ZeroMemory(&memoryPriorityInfo, sizeof(memoryPriorityInfo));

  memoryPriorityInfo.MemoryPriority = memoryPriority;

  return SKIF_Util_SetProcessInformation (processHandle, ProcessMemoryPriority, &memoryPriorityInfo, sizeof(memoryPriorityInfo));
}

DWORD
WINAPI
SKIF_Util_GetProcessImageFileNameW (HANDLE hProcess, LPWSTR lpImageFileName, DWORD nSize)
{
  using GetProcessImageFileNameW_pfn =
    BOOL (WINAPI *)(HANDLE hProcess, LPWSTR lpImageFileName, DWORD nSize);

  static GetProcessImageFileNameW_pfn
    SKIF_GetProcessImageFileNameW =
        (GetProcessImageFileNameW_pfn)GetProcAddress (LoadLibraryEx (L"kernel32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32),
     "K32GetProcessImageFileNameW");

  // Windows Vista fallback
  SK_RunOnce (
    if (SKIF_GetProcessImageFileNameW == nullptr)
    {
      SKIF_GetProcessImageFileNameW =
          (GetProcessImageFileNameW_pfn)GetProcAddress (LoadLibraryEx (L"psapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32),
          "GetProcessImageFileNameW");
    }
  )

  if (SKIF_GetProcessImageFileNameW == nullptr)
    return 0;

  return SKIF_GetProcessImageFileNameW (hProcess, lpImageFileName, nSize);
}

HRESULT
WINAPI
SKIF_Util_SetCurrentProcessExplicitAppUserModelID (PCWSTR AppID)
{
  using SetCurrentProcessExplicitAppUserModelID_pfn =
    HRESULT (WINAPI *)(PCWSTR AppID);

  static SetCurrentProcessExplicitAppUserModelID_pfn
    SKIF_SetCurrentProcessExplicitAppUserModelID =
        (SetCurrentProcessExplicitAppUserModelID_pfn)GetProcAddress (LoadLibraryEx (L"shell32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32),
        "SetCurrentProcessExplicitAppUserModelID");

  if (SKIF_SetCurrentProcessExplicitAppUserModelID == nullptr)
    return E_NOTIMPL;

  return SKIF_SetCurrentProcessExplicitAppUserModelID (AppID);
}

// Windows 8 or newer
bool
SKIF_Util_IsWindows8OrGreater (void)
{
  static const bool bResult =
    GetProcAddress (
      GetModuleHandleW (L"kernel32.dll"),
                         "GetSystemTimePreciseAsFileTime"
                   ) != nullptr;

  return bResult;
}

// Windows 8.1 or newer
//   GetDpiForMonitor ( ) was introduced in shcore.dll on Windows 8.1 (shcore.dll exists on Windows 8.0 but lacks it,
//     and does not exist on Windows 7), so its presence identifies 8.1+ without relying on reported version numbers
bool
SKIF_Util_IsWindows8Point1OrGreater (void)
{
  static const bool bResult = [](void) -> bool
  {
    // Kept loaded (reference counted), as SKIF uses shcore.dll for per-monitor DPI on 8.1+ anyway
    HMODULE hShcore =
      LoadLibraryExW (L"shcore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);

    return (hShcore != nullptr &&
            GetProcAddress (hShcore, "GetDpiForMonitor") != nullptr);
  } ( );

  return bResult;
}

// Windows 10 or newer
//   GetSystemCpuSetInformation ( ) was introduced in kernel32.dll with the first Windows 10 release (1507),
//     so its presence identifies Windows 10+ without relying on reported version numbers
bool
SKIF_Util_IsWindows10OrGreater (void)
{
  static const bool bResult =
    GetProcAddress (
      GetModuleHandleW (L"kernel32.dll"),
                         "GetSystemCpuSetInformation"
                   ) != nullptr;

  return bResult;
}

// Windows 10 1607+ (Build 14393) or newer
// SetThreadDescription is exported by KernelBase.dll from Win10v1607 and onward.
// Kernel32.dll just forwards to KernelBase.dll; only from Win10v1703 and onward.
bool
SKIF_Util_IsWindows10v1607OrGreater (void)
{
  static const bool bResult =
      GetProcAddress (
        GetModuleHandleW (L"KernelBase.dll"),
                           "SetThreadDescription"
                     ) != nullptr;

  return bResult;
}

// Windows 10 1709+ (Build 16299) or newer
bool
SKIF_Util_IsWindows10v1709OrGreater (void)
{
  static const bool bResult =
    SKIF_Util_IsWindowsVersionOrGreater (10, 0, 16299);

  return bResult;
}

// Windows 10 1803+ (Build 17134) or newer
bool
SKIF_Util_IsWindows10v1803OrGreater (void)
{
  static const bool bResult =
    SKIF_Util_IsWindowsVersionOrGreater (10, 0, 17134);

  return bResult;
}

// Windows 10 1903+ (Build 18362) or newer
bool
SKIF_Util_IsWindows10v1903OrGreater (void)
{
  static const bool bResult =
    SKIF_Util_IsWindowsVersionOrGreater (10, 0, 18362);

  return bResult;
}

// Windows 11 (Build 22000) or newer
bool
SKIF_Util_IsWindows11orGreater (void)
{
  static const bool bResult =
    SKIF_Util_IsWindowsVersionOrGreater (10, 0, 22000);

  return bResult;
}

// Windows 11 24H2 (Build 26100) or newer
bool
SKIF_Util_IsWindows11v24H2orGreater (void)
{
  static const bool bResult =
    SKIF_Util_IsWindowsVersionOrGreater (10, 0, 26100);

  return bResult;
}

#ifndef NT_SUCCESS
#define NT_SUCCESS(Status) (((NTSTATUS)(Status)) >= 0)
#endif

bool
SKIF_Util_IsWindowsVersionOrGreater (DWORD dwMajorVersion, DWORD dwMinorVersion, DWORD dwBuildNumber)
{
  NTSTATUS(WINAPI *SKIF_RtlGetVersion)(LPOSVERSIONINFOEXW) = nullptr;

  OSVERSIONINFOEXW
    osInfo                     = { };
    osInfo.dwOSVersionInfoSize = sizeof (OSVERSIONINFOEXW);

  *reinterpret_cast<FARPROC *>(&SKIF_RtlGetVersion) =
    GetProcAddress (GetModuleHandleW (L"ntdll"), "RtlGetVersion");

  if (SKIF_RtlGetVersion != nullptr)
  {
    if (NT_SUCCESS (SKIF_RtlGetVersion (&osInfo)))
    {
      // Compare the major, then the minor, then the build number
      if (osInfo.dwMajorVersion != dwMajorVersion)
        return (osInfo.dwMajorVersion > dwMajorVersion);

      if (osInfo.dwMinorVersion != dwMinorVersion)
        return (osInfo.dwMinorVersion > dwMinorVersion);

      return (osInfo.dwBuildNumber >= dwBuildNumber);
    }
  }

  return false;
}

bool
SKIF_Util_IsWindowsVersionExactly (DWORD dwMajorVersion, DWORD dwMinorVersion, DWORD dwBuildNumber)
{
  NTSTATUS(WINAPI *SKIF_RtlGetVersion)(LPOSVERSIONINFOEXW) = nullptr;

  OSVERSIONINFOEXW
    osInfo                     = { };
    osInfo.dwOSVersionInfoSize = sizeof (OSVERSIONINFOEXW);

  *reinterpret_cast<FARPROC *>(&SKIF_RtlGetVersion) =
    GetProcAddress (GetModuleHandleW (L"ntdll"), "RtlGetVersion");

  if (SKIF_RtlGetVersion != nullptr)
  {
    if (NT_SUCCESS (SKIF_RtlGetVersion (&osInfo)))
    {
      return
          ( osInfo.dwMajorVersion == dwMajorVersion &&
            osInfo.dwMinorVersion == dwMinorVersion &&
            osInfo.dwBuildNumber  == dwBuildNumber  );
    }
  }

  return false;
}

bool
SKIF_Util_IsTouchCapable (void)
{
  static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( );

  int digitizer = ::GetSystemMetrics (SM_DIGITIZER);
               // ::GetSystemMetrics (SM_MAXIMUMTOUCHES) > 0

  return (_registry.bTouchInput  &&
         (digitizer & NID_READY) &&
         (digitizer & NID_INTEGRATED_TOUCH));
}

SKIF_Elevation
SKIF_Util_GetProcessElevation (DWORD PID)
{
  SK_AutoHandle hProcess (
    OpenProcess (PROCESS_QUERY_LIMITED_INFORMATION, FALSE, PID)
  );

  if (hProcess.m_h == NULL)
    return (GetLastError ( ) == ERROR_ACCESS_DENIED)
           ? SKIF_Elevation::Unknown
           : SKIF_Elevation::NotElevated;

  SK_AutoHandle hToken (NULL);

  if (! OpenProcessToken (hProcess, TOKEN_QUERY, &hToken.m_h))
    return (GetLastError ( ) == ERROR_ACCESS_DENIED)
           ? SKIF_Elevation::Unknown
           : SKIF_Elevation::NotElevated;

  TOKEN_ELEVATION elevation = { };
  DWORD           cbSize    = sizeof (elevation);

  if (! GetTokenInformation (hToken.m_h, TokenElevation, &elevation, sizeof (elevation), &cbSize))
    return SKIF_Elevation::Unknown;

  return (elevation.TokenIsElevated != 0)
         ? SKIF_Elevation::Elevated
         : SKIF_Elevation::NotElevated;
}

bool
SKIF_Util_IsProcessAdmin (DWORD PID)
{
  return (SKIF_Util_GetProcessElevation (PID) != SKIF_Elevation::NotElevated);
}

bool
SKIF_Util_IsProcessX86 (HANDLE process)
{
    SYSTEM_INFO si = { 0 };
    GetNativeSystemInfo (&si);

    if (si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_INTEL)
        return true;

    BOOL bIsWow64 = FALSE;

    typedef BOOL(WINAPI * Win32_IsWow64Process_lpfn) (HANDLE, PBOOL);
    Win32_IsWow64Process_lpfn
          IsWow64Process =
    (Win32_IsWow64Process_lpfn)GetProcAddress (GetModuleHandle(TEXT("kernel32")),
          "IsWow64Process");

    if (IsWow64Process != nullptr)
    {
      if (! IsWow64Process (process, &bIsWow64))
      {
        PLOG_ERROR << "IsWow64Process failed: " << SKIF_Util_GetErrorAsWStr ( );
      }
    }

    return bIsWow64;
}

PROCESSENTRY32W
SKIF_Util_FindProcessByName (const wchar_t* wszName)
{
  PROCESSENTRY32W none = { },
                  pe32 = { };

  SK_AutoHandle hProcessSnap (
    CreateToolhelp32Snapshot (TH32CS_SNAPPROCESS, 0)
  );

  if ((intptr_t)hProcessSnap.m_h <= 0) // == INVALID_HANDLE_VALUE)
    return none;

  pe32.dwSize = sizeof (PROCESSENTRY32W);

  if (! Process32FirstW (hProcessSnap, &pe32))
    return none;

  do
  {
    if (_wcsicmp (pe32.szExeFile, wszName) == 0) // Exact (case-insensitive) match, as a substring match could also hit e.g. "xdwm.exe"
      return pe32;
  } while (Process32NextW (hProcessSnap, &pe32));

  return none;
}

DWORD
SKIF_Util_GetProcessIdFromHwnd (HWND hwnd)
{
  DWORD pid = 0;
  if (GetWindowThreadProcessId (hwnd, &pid))
    return pid;

  return NULL;
}

HANDLE
SKIF_Util_GetProcessHandleFromHwnd (HWND hwnd, DWORD dwDesiredAccess)
{
  DWORD pid = 0;
  if (GetWindowThreadProcessId (hwnd, &pid))
    return OpenProcess (dwDesiredAccess, FALSE, pid);

  return NULL;
}

// The function GetEncoderClsid in the following example receives the MIME type of an encoder and returns the class identifier (CLSID) of that encoder.
// Returns 0 or above on success; -1 on failure.
//
// The MIME types of the encoders built into Windows GDI+ are as follows:
// * image/bmp
// * image/jpeg
// * image/gif
// * image/tiff
// * image/png
//
// From: https://learn.microsoft.com/en-us/windows/win32/gdiplus/-gdiplus-retrieving-the-class-identifier-for-an-encoder-use
static int
GetEncoderClsid (const WCHAR* format, CLSID* pClsid)
{
  UINT num  = 0; // number of image encoders
  UINT size = 0; // size of the image encoder array in bytes

  Gdiplus::ImageCodecInfo* pImageCodecInfo = NULL;
  Gdiplus::GetImageEncodersSize (&num, &size);

  if(size == 0)
    return -1;  // Failure

  pImageCodecInfo = (Gdiplus::ImageCodecInfo*)(malloc(size));

  if(pImageCodecInfo == NULL)
    return -1;  // Failure

  Gdiplus::GetImageEncoders(num, size, pImageCodecInfo);

  for(UINT j = 0; j < num; ++j)
  {
    if( wcscmp(pImageCodecInfo[j].MimeType, format) == 0 )
    {
        *pClsid = pImageCodecInfo[j].Clsid;
        free(pImageCodecInfo);
        return j;  // Success
    }
  }

  free(pImageCodecInfo);
  return -1;  // Failure
}

// Starts GDI+ once, on first use, and keeps it running until SKIF exits, instead of starting it up and shutting it
//   down again for every icon. GdiplusShutdown ( ) is deliberately never called: worker threads may still be using
//     GDI+ while SKIF exits, and the process exit releases everything GDI+ holds anyway.
static bool
SKIF_UtilInt_StartGdiplus (void)
{
  // Thread-safe one-time initialization (magic static), as icons are extracted from several worker threads
  static const bool started = [](void) -> bool
  {
    ULONG_PTR                    gdiplusToken = 0;
    Gdiplus::GdiplusStartupInput gdiplusStartupInput;

    const bool ok =
      (Gdiplus::Status::Ok == Gdiplus::GdiplusStartup (&gdiplusToken, &gdiplusStartupInput, NULL));

    PLOG_ERROR_IF (! ok) << "Failed to start GDI+!";

    return ok;
  } ( );

  return started;
}

// The class identifier of GDI+'s PNG encoder, looked up once (requires GDI+ to have been started)
static bool
SKIF_UtilInt_GetPngEncoderClsid (CLSID* pClsid)
{
  static const std::optional <CLSID> clsid = [](void) -> std::optional <CLSID>
  {
    CLSID pngEncoderClsId = { };

    if (GetEncoderClsid (L"image/png", &pngEncoderClsId) < 0)
      return std::nullopt;

    return pngEncoderClsId;
  } ( );

  if (! clsid.has_value ( ))
    return false;

  *pClsid = *clsid;

  return true;
}

// https://msdn.microsoft.com/en-us/library/ms997538.aspx
typedef struct
{
    BYTE            bWidth;          // Width, in pixels, of the image
    BYTE            bHeight;         // Height, in pixels, of the image
    BYTE            bColorCount;     // Number of colors in image (0 if >=8bpp)
    BYTE            bReserved;       // Reserved ( must be 0)
    WORD            wPlanes;         // Color Planes
    WORD            wBitCount;       // Bits per pixel
    DWORD           dwBytesInRes;    // How many bytes in this resource?
    DWORD           dwImageOffset;   // Where in the file is this image?
} ICONDIRENTRY, *LPICONDIRENTRY;

// #pragmas are used here to insure that the structure's packing in memory matches the packing of the EXE or DLL.
// Without this, the idEntries[1] gets the alignment (aligned 2 bytes off).
#pragma pack( push )
#pragma pack( 2 )
typedef struct
{
    WORD            idReserved;      // Reserved (must be 0)
    WORD            idType;          // Resource Type (1 for icons)
    WORD            idCount;         // How many images?
    ICONDIRENTRY    idEntries[1];    // An entry for each image (idCount of 'em)
} ICONDIR, *LPICONDIR;
#pragma pack( pop )

typedef struct
{
  BITMAPINFOHEADER  icHeader;        // DIB header
  RGBQUAD           icColors[1];     // Color table
  BYTE              icXOR[1];        // DIB bits for XOR mask
  BYTE              icAND[1];        // DIB bits for AND mask
} ICONIMAGE, *LPICONIMAGE;

// Converts a given HICON into a vector buffer
// Parts of this is CC BY-SA 4.0, https://stackoverflow.com/a/59253425
bool
GetIcoBuffer (HICON hIcon, int iColorBits, std::vector<char>& buff)
{
  if (offsetof (ICONDIRENTRY, dwImageOffset) != 12)
    return false;

  // Icon info
  ICONINFO iconInfo = { };
  if (! GetIconInfo (hIcon, &iconInfo))
    return false;

  HDC dc = CreateCompatibleDC (NULL);

  // Releases the DC and the icon's bitmaps on every return path
  struct cleanup_s {
    HDC       dc;
    ICONINFO& info;
    ~cleanup_s (void)
    {
      if (info.hbmColor != NULL) DeleteObject (info.hbmColor);
      if (info.hbmMask  != NULL) DeleteObject (info.hbmMask);
      if (dc            != NULL) DeleteDC     (dc);
    }
  } _cleanup { dc, iconInfo };

  if (dc == NULL || iconInfo.hbmColor == NULL || iconInfo.hbmMask == NULL)
    return false;

  BITMAPINFO bmInfo = { 0 };
  bmInfo.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bmInfo.bmiHeader.biBitCount = 0;

  if (! GetDIBits (dc, iconInfo.hbmColor, 0, 0, NULL, &bmInfo, DIB_RGB_COLORS))
    return false;

  int nBmInfoSize = sizeof(BITMAPINFOHEADER);
  if (iColorBits < 24)
    nBmInfoSize += sizeof(RGBQUAD) * (int)(1 << iColorBits);

  // Allocate memory
  std::vector<UCHAR> bitmapInfo;
  bitmapInfo.resize (nBmInfoSize);
  BITMAPINFO* pBmInfo = (BITMAPINFO *)bitmapInfo.data();
  memcpy (pBmInfo, &bmInfo, sizeof (BITMAPINFOHEADER));

  if (! bmInfo.bmiHeader.biSizeImage)
    return false;

  // Bitmap data, sized for the requested color depth (biSizeImage above is for the bitmap's
  //   native color depth, which may be smaller than iColorBits and would overflow the buffer)
  const DWORD bmWidth  = static_cast<DWORD> (std::abs (bmInfo.bmiHeader.biWidth));
  const DWORD bmHeight = static_cast<DWORD> (std::abs (bmInfo.bmiHeader.biHeight));
  const DWORD bmStride = ((bmWidth * static_cast<DWORD> (iColorBits) + 31) / 32) * 4;

  std::vector<UCHAR> bits;
  bits.resize (static_cast<size_t> (bmStride) * bmHeight);
  pBmInfo->bmiHeader.biBitCount = static_cast<WORD>(iColorBits);
  pBmInfo->bmiHeader.biCompression = BI_RGB;
  pBmInfo->bmiHeader.biSizeImage = static_cast<DWORD> (bits.size());

  if (! GetDIBits (dc, iconInfo.hbmColor, 0, bmInfo.bmiHeader.biHeight, bits.data(), pBmInfo, DIB_RGB_COLORS))
    return false;

  BITMAPINFO maskInfo = { 0 };
  maskInfo.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  maskInfo.bmiHeader.biBitCount = 0;

  if (! GetDIBits (dc, iconInfo.hbmMask, 0, 0, NULL, &maskInfo, DIB_RGB_COLORS) || maskInfo.bmiHeader.biBitCount != 1)
    return false;

  // Mask data
  std::vector<UCHAR> maskBits;
  maskBits.resize(maskInfo.bmiHeader.biSizeImage);
  std::vector<UCHAR> maskInfoBytes;
  maskInfoBytes.resize(sizeof(BITMAPINFO) + 2 * sizeof(RGBQUAD));
  BITMAPINFO* pMaskInfo = (BITMAPINFO*)maskInfoBytes.data();
  memcpy(pMaskInfo, &maskInfo, sizeof(maskInfo));

  if (! GetDIBits (dc, iconInfo.hbmMask, 0, maskInfo.bmiHeader.biHeight, maskBits.data(), pMaskInfo, DIB_RGB_COLORS))
    return false;

  // Directory entry
  ICONDIRENTRY iconDirEntry  = { };
  iconDirEntry.bWidth        = (UCHAR)pBmInfo->bmiHeader.biWidth;
  iconDirEntry.bHeight       = (UCHAR)pBmInfo->bmiHeader.biHeight;
  iconDirEntry.bColorCount   = (iColorBits == 4 ? 16 : 0);
  iconDirEntry.bReserved     = 0;
  iconDirEntry.wPlanes       = 1;
  iconDirEntry.wBitCount     = pBmInfo->bmiHeader.biBitCount;
  iconDirEntry.dwBytesInRes  = pBmInfo->bmiHeader.biSizeImage + pMaskInfo->bmiHeader.biSizeImage + nBmInfoSize;
  iconDirEntry.dwImageOffset = sizeof(ICONDIR); // + sizeof(icoHeader);

  ICONDIR iconDir      = { };
  iconDir.idReserved   = 0;
  iconDir.idType       = 1;
  iconDir.idCount      = 1;
  iconDir.idEntries[0] = iconDirEntry;

  // Bitmap header
  int nBitsSize                    = pBmInfo->bmiHeader.biSizeImage;
  pBmInfo->bmiHeader.biHeight     *= 2; // The header is for image + mask
  pBmInfo->bmiHeader.biCompression = 0;
  pBmInfo->bmiHeader.biSizeImage  += pMaskInfo->bmiHeader.biSizeImage; // because the header is for both image and mask

  // Write icon header + directory entry
  buff.insert (buff.end(), reinterpret_cast<const char *>(&iconDir), reinterpret_cast<const char *>(&iconDir) + sizeof(iconDir));

  // Write BITMAPINFO (DIB) header (including color table)
  buff.insert (buff.end(), reinterpret_cast<const char *>(&pBmInfo->bmiHeader), reinterpret_cast<const char *>(&pBmInfo->bmiHeader) + nBmInfoSize);

  // Write image data
  buff.insert (buff.end(), reinterpret_cast<const char *>(bits.data()), reinterpret_cast<const char *>(bits.data()) + nBitsSize);

  // Write mask data
  buff.insert (buff.end(), reinterpret_cast<const char *>(maskBits.data()), reinterpret_cast<const char *>(maskBits.data()) + pMaskInfo->bmiHeader.biSizeImage);

  return true; // _cleanup releases the GDI objects
}

bool
SKIF_Util_SaveImageAsICO (const wchar_t* imgFilePath, const wchar_t* icoFilePath, int iColorBits)
{
  bool status = false;

  // GDI+ is started once and kept running (see SKIF_UtilInt_StartGdiplus)
  if (SKIF_UtilInt_StartGdiplus ( ))
  {
    // Load the input image
    Gdiplus::Image* image = new Gdiplus::Image (imgFilePath);

    // Read once: GetLastStatus ( ) resets it to Ok
    const Gdiplus::Status loadStatus = image->GetLastStatus ( );

    if (Gdiplus::Status::Ok == loadStatus)
    {
      INT size = 32;

      // Resize the loaded image
      // On the stack, so it is released instead of leaking
      Gdiplus::Bitmap   resizedImage (size, size, PixelFormat32bppARGB);
      Gdiplus::Graphics graphics(&resizedImage);
      graphics.DrawImage (image, 0, 0, size, size);

      // Convert the resized image to HICON format
      HICON hIcon;
      if (const Gdiplus::Status iconStatus = resizedImage.GetHICON (&hIcon); Gdiplus::Status::Ok == iconStatus)
      {
        std::vector<char> fileData = { };
        if (GetIcoBuffer (hIcon, iColorBits, fileData))
        {
          // Its folder may not exist yet (e.g. the asset folder of a game that was just installed)
          std::error_code ec;
          std::filesystem::create_directories (std::filesystem::path (icoFilePath).parent_path ( ), ec);

          HANDLE hFile = CreateFile (icoFilePath, GENERIC_WRITE, 0, 0, CREATE_ALWAYS, 0, 0);
          if (hFile != INVALID_HANDLE_VALUE) // CreateFile returns INVALID_HANDLE_VALUE on failure, not NULL
          {
            DWORD written = 0;
            if (WriteFile   (hFile, fileData.data(), static_cast<DWORD>(fileData.size()), &written, 0))
            {
              PLOG_VERBOSE << "Wrote " << written << " bytes to " << std::wstring(icoFilePath);
              status = true;
            }

            else
              PLOG_ERROR << "Failed to write the icon " << icoFilePath << ": " << SKIF_Util_GetErrorAsWStr ( );

            CloseHandle (hFile);
          }

          else
            PLOG_ERROR << "Failed to create the icon " << icoFilePath << ": " << SKIF_Util_GetErrorAsWStr ( );
        }

        else
          PLOG_ERROR << "Failed to convert " << imgFilePath << " to an icon (" << iColorBits << "-bit).";

        // Destroy the icon
        DestroyIcon (hIcon);
      }

      else
        PLOG_ERROR << "Failed to make an icon of " << imgFilePath << " (GDI+ status " << static_cast <int> (iconStatus) << ").";
    }

    else {
      // Which image, and why: GDI+ says what went wrong (e.g. 10 = FileNotFound, 2 = InvalidParameter for an empty path)
      const std::wstring path = (imgFilePath != nullptr) ? imgFilePath : L"";

      PLOG_ERROR << "Failed to load the source image for the icon " << ((icoFilePath != nullptr) ? icoFilePath : L"") << ": "
                 << ((path.empty ( )) ? L"(no image given)" : path)
                 << " (GDI+ status " << static_cast <int> (loadStatus)
                 << ((! path.empty ( ) && ! PathFileExistsW (path.c_str ( ))) ? L"; the file does not exist)" : L")");
    }

    // Cleanup
    delete image;
  }

  return status;
}

// Reads the first bytes of a file; returns the number of bytes read
static DWORD
SKIF_Util_ReadFileHeader (const std::wstring& path, void* buffer, DWORD size)
{
  DWORD  read  = 0;
  HANDLE hFile = CreateFileW (path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

  if (hFile != INVALID_HANDLE_VALUE)
  {
    if (! ReadFile (hFile, buffer, size, &read, nullptr))
      read = 0;

    CloseHandle (hFile);
  }

  return read;
}

// The largest side of a PNG file in pixels, or 0 if it is not a (readable) PNG file
static int
SKIF_Util_GetPNGSize (const std::wstring& path)
{
  // 8 byte signature, then the IHDR chunk: length (4), type (4), width (4, big-endian), height (4, big-endian)
  static const BYTE signature [8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
  BYTE header [24] = { };

  if (SKIF_Util_ReadFileHeader (path, header, sizeof (header)) != sizeof (header) || memcmp (header, signature, sizeof (signature)) != 0)
    return 0;

  auto _BigEndian = [](const BYTE* p) { return static_cast<int> ((p [0] << 24) | (p [1] << 16) | (p [2] << 8) | p [3]); };

  return std::max (_BigEndian (&header [16]), _BigEndian (&header [20]));
}

static BOOL CALLBACK
SKIF_Util_EnumFirstIconGroup (HMODULE, LPCWSTR, LPWSTR lpName, LONG_PTR lParam)
{
  // Resource names that are strings are only valid during the enumeration, so copy them
  *reinterpret_cast<std::wstring*> (lParam) = IS_INTRESOURCE (lpName) ? L"#" + std::to_wstring (reinterpret_cast<ULONG_PTR> (lpName)) : lpName;

  return FALSE; // Stop at the first one
}

// The largest icon size in pixels that an .exe/.dll (its first icon group, i.e. the icon SHDefExtractIcon () uses for
//   index 0) or an .ico file provides, or 0 if it could not be determined
static int
SKIF_Util_GetLargestIconSize (const std::wstring& path)
{
  int largest = 0;

  auto _Size = [](BYTE b) { return (b == 0) ? 256 : static_cast<int> (b); }; // 0 means 256 px (or larger)

  // .ico file: ICONDIR (reserved, type, count; 2 bytes each), then 16 byte ICONDIRENTRY entries (width and height first)
  if (path.size() >= 4 && _wcsicmp (path.c_str() + path.size() - 4, L".ico") == 0)
  {
    BYTE header [6 + 16 * 64] = { }; // Up to 64 entries
    DWORD read = SKIF_Util_ReadFileHeader (path, header, sizeof (header));

    if (read >= 6 && header [0] == 0 && header [1] == 0 && header [2] == 1 && header [3] == 0)
    {
      const int count = header [4] | (header [5] << 8);

      for (int i = 0; i < count && (6 + 16 * (i + 1)) <= static_cast<int> (read); i++)
      {
        const BYTE* entry = &header [6 + 16 * i];
        largest = std::max (largest, std::max (_Size (entry [0]), _Size (entry [1])));
      }
    }

    return largest;
  }

  HMODULE hModule = LoadLibraryExW (path.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);

  if (hModule == nullptr)
    return 0;

  std::wstring groupName;
  EnumResourceNamesW (hModule, RT_GROUP_ICON, SKIF_Util_EnumFirstIconGroup, reinterpret_cast<LONG_PTR> (&groupName));

  if (! groupName.empty())
  {
    // "#123" is the string form of an integer resource ID, which FindResource () also accepts
    if (HRSRC hResource = FindResourceW (hModule, groupName.c_str(), RT_GROUP_ICON))
    {
      const DWORD size  = SizeofResource (hModule, hResource);
      const BYTE* group = static_cast<const BYTE*> (LockResource (LoadResource (hModule, hResource)));

      // GRPICONDIR (reserved, type, count; 2 bytes each), then 14 byte GRPICONDIRENTRY entries (width and height first)
      if (group != nullptr && size >= 6)
      {
        const int count = group [4] | (group [5] << 8);

        for (int i = 0; i < count && (6 + 14 * (i + 1)) <= static_cast<int> (size); i++)
        {
          const BYTE* entry = &group [6 + 14 * i];
          largest = std::max (largest, std::max (_Size (entry [0]), _Size (entry [1])));
        }
      }
    }
  }

  FreeLibrary (hModule);

  return largest;
}

// Copies the pixels of an icon as 32 bpp BGRA with straight alpha, top-down (what GDI+'s PixelFormat32bppARGB expects).
//   Unlike Gdiplus::Bitmap::FromHICON (), this keeps the alpha channel of 32 bpp icons, and uses the AND mask for older
//     icons without one.
static bool
SKIF_Util_GetIconPixels (HICON hIcon, int& width, int& height, std::vector<uint32_t>& pixels)
{
  ICONINFO info = { };

  if (! GetIconInfo (hIcon, &info))
    return false;

  bool   ok = false;
  BITMAP bm = { };

  // Monochrome icons (no color bitmap) are left to the GDI+ fallback
  if (info.hbmColor != nullptr && GetObject (info.hbmColor, sizeof (bm), &bm) && bm.bmWidth > 0 && bm.bmHeight > 0)
  {
    width  = bm.bmWidth;
    height = bm.bmHeight;

    BITMAPINFO bmi              = { };
    bmi.bmiHeader.biSize        = sizeof (BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       =  width;
    bmi.bmiHeader.biHeight      = -height; // Top-down
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    pixels.assign (static_cast<size_t> (width) * height, 0);

    HDC hDC = GetDC (nullptr);

    if (GetDIBits (hDC, info.hbmColor, 0, height, pixels.data(), &bmi, DIB_RGB_COLORS) == height)
    {
      bool hasAlpha = false;

      for (const uint32_t pixel : pixels)
        if ((pixel >> 24) != 0) { hasAlpha = true; break; }

      // No alpha channel: the AND mask decides transparency (white = transparent)
      if (! hasAlpha)
      {
        std::vector<uint32_t> mask (pixels.size(), 0);

        const bool hasMask = (info.hbmMask != nullptr && GetDIBits (hDC, info.hbmMask, 0, height, mask.data(), &bmi, DIB_RGB_COLORS) == height);

        for (size_t i = 0; i < pixels.size(); i++)
          pixels [i] = (hasMask && (mask [i] & 0x00FFFFFF) != 0) ? (pixels [i] & 0x00FFFFFF)
                                                                  : (pixels [i] | 0xFF000000);
      }

      ok = true;
    }

    ReleaseDC (nullptr, hDC);
  }

  if (info.hbmColor != nullptr) DeleteObject (info.hbmColor);
  if (info.hbmMask  != nullptr) DeleteObject (info.hbmMask);

  return ok;
}

static bool
SKIF_Util_SaveExtractExeIconEx (std::wstring sourcePath, std::wstring targetPath, int iconSize);

// Reads the last-write time of a file without opening it; false if it does not exist or could not be read
static bool
SKIF_UtilInt_GetLastWriteTime (const std::wstring& path, FILETIME& ftLastWrite)
{
  WIN32_FILE_ATTRIBUTE_DATA data = { };

  if (! GetFileAttributesExW (path.c_str ( ), GetFileExInfoStandard, &data))
    return false;

  ftLastWrite = data.ftLastWriteTime;

  return true;
}

// Sets the last-write time of a file (only the time is changed, not the contents)
static bool
SKIF_UtilInt_SetLastWriteTime (const std::wstring& path, const FILETIME& ftLastWrite)
{
  HANDLE hFile =
    CreateFileW (path.c_str ( ), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

  if (hFile == INVALID_HANDLE_VALUE)
    return false;

  const bool ok = (SetFileTime (hFile, nullptr, nullptr, &ftLastWrite) != FALSE);

  CloseHandle (hFile);

  return ok;
}

// Whether two file times are the same, within 2 seconds, as FAT/exFAT volumes store last-write times in 2 second steps
static bool
SKIF_UtilInt_IsSameFileTime (const FILETIME& ft1, const FILETIME& ft2)
{
  const ULONGLONG ull1 = (static_cast<ULONGLONG> (ft1.dwHighDateTime) << 32) | ft1.dwLowDateTime;
  const ULONGLONG ull2 = (static_cast<ULONGLONG> (ft2.dwHighDateTime) << 32) | ft2.dwLowDateTime;

  return (((ull1 > ull2) ? ull1 - ull2 : ull2 - ull1) < 20'000'000ULL); // FILETIME counts 100-nanosecond intervals
}

bool
SKIF_Util_SaveExtractExeIcon (std::wstring sourcePath, std::wstring targetPath)
{
  // The size icons are extracted at: large enough for the largest size the library shows them at (32 px * DPI scale),
  //   but never larger than what the file provides, as SHDefExtractIcon () would then upscale a smaller icon (blurry)
  //     instead of failing. Mipmaps take care of drawing it at smaller sizes.
  static constexpr int iconSizeMax     = 128;
  static constexpr int iconSizeDefault =  32; // If the sizes the file provides cannot be determined (what was always used before)

  bool  ret  = PathFileExists (targetPath.c_str());

  // The source file does not exist (or cannot be read): keep any existing icon
  FILETIME ftSource = { };
  if (! SKIF_UtilInt_GetLastWriteTime (sourcePath, ftSource))
    return ret;

  // Once the icon of a source file has been checked, the cached PNG is given the last-write time of that source file.
  //   A cached icon with the same time is therefore up to date, and is returned without touching the source file.
  //     A different time means either an icon cached by an older version (always 32 px; its time is when it was
  //       extracted) or a source file that has changed since (e.g. after a game update), so it is checked again.
  if (ret)
  {
    FILETIME ftCached = { };
    if (SKIF_UtilInt_GetLastWriteTime (targetPath, ftCached) && SKIF_UtilInt_IsSameFileTime (ftCached, ftSource))
      return true;
  }

  // Icons cached by older versions were always extracted at 32 px, so extract them again if the file provides a larger size
  const int cachedSize = (ret) ? SKIF_Util_GetPNGSize (targetPath) : 0;
  int       iconSize   = 0;
  bool      upToDate   = false; // The cached icon is as large as it gets for this source file

  if (! ret || cachedSize < iconSizeMax)
  {
    const int largest = SKIF_Util_GetLargestIconSize (sourcePath);
    iconSize = (largest > 0) ? std::min (largest, iconSizeMax) : iconSizeDefault;

    if (ret && cachedSize >= iconSize)
    {
      iconSize = 0; // Already as large as it gets
      upToDate = true;
    }
  }

  else
    upToDate = true;

  if (iconSize > 0 && SKIF_Util_SaveExtractExeIconEx (sourcePath, targetPath, iconSize))
    ret = upToDate = true;

  // Mark the cached icon as up to date for this source file (if the extraction failed, it is tried again next time).
  //   This is also done when the icon was extracted from an .ico file next to the executable instead (the fallback
  //     in SKIF_Util_SaveExtractExeIconEx), so the check above compares against the executable either way.
  if (upToDate)
    SKIF_UtilInt_SetLastWriteTime (targetPath, ftSource);

  return ret;
}

// Extracts the first icon of the file at the given size and saves it as a PNG file
static bool
SKIF_Util_SaveExtractExeIconEx (std::wstring sourcePath, std::wstring targetPath, int iconSize)
{
  bool  ret  = false;

  {
    std::filesystem::path target = targetPath;

    std::error_code ec;
    // Create any missing directories
    if (! std::filesystem::exists (            target.parent_path(), ec))
          std::filesystem::create_directories (target.parent_path(), ec);

    // GDI+ Image Encoder CLSIDs (haven't changed forever)
    //
    //              {distinct-same-same-same-samesamesame}
    // image/bmp  : {557cf400-1a04-11d3-9a73-0000f81ef32e}
    // image/jpeg : {557cf401-1a04-11d3-9a73-0000f81ef32e}
    // image/gif  : {557cf402-1a04-11d3-9a73-0000f81ef32e}
    // image/tiff : {557cf405-1a04-11d3-9a73-0000f81ef32e}
    // image/png  : {557cf406-1a04-11d3-9a73-0000f81ef32e}

    //const CLSID pngEncoderClsId =
    //  { 0x557cf406, 0x1a04, 0x11d3,{ 0x9a,0x73,0x00,0x00,0xf8,0x1e,0xf3,0x2e } };

    // Variables
    HICON hIcon;

    // Extract the icon
    HRESULT hr = SHDefExtractIcon (sourcePath.c_str(), 0, 0, &hIcon, 0, static_cast<UINT> (iconSize));
    if (SUCCEEDED(hr) && hr != S_FALSE) // S_FALSE = The requested icon is not present.
    {
      // GDI+ is started once and kept running (see SKIF_UtilInt_StartGdiplus)
      if (SKIF_UtilInt_StartGdiplus ( ))
      {
        CLSID pngEncoderClsId;

        if (! SKIF_UtilInt_GetPngEncoderClsid (&pngEncoderClsId))
        {
          PLOG_ERROR << "The PNG encoder is not installed.";
        }

        else
        {
          // Create the GDI+ object, from the icon's pixels to keep its alpha channel (FromHICON () only as a fallback)
          int                   width  = 0,
                                height = 0;
          std::vector<uint32_t> pixels;

          Gdiplus::Bitmap* gdiplusImage =
            (SKIF_Util_GetIconPixels (hIcon, width, height, pixels))
              ? new Gdiplus::Bitmap (width, height, width * 4, PixelFormat32bppARGB, reinterpret_cast<BYTE*> (pixels.data()))
              : Gdiplus::Bitmap::FromHICON (hIcon);

          // Save the image in PNG as GIF loses the transparency
          if (gdiplusImage != nullptr && // FromHICON ( ) returns nullptr on failure
              Gdiplus::Status::Ok == gdiplusImage->GetLastStatus ( ) &&
              Gdiplus::Status::Ok == gdiplusImage->Save (targetPath.c_str (), &pngEncoderClsId, NULL))
            ret = true;

          // Delete the object
          delete gdiplusImage;
          gdiplusImage = NULL;
        }
      }

      // Destroy the icon
      DestroyIcon (hIcon);
    }

    // Something went wrong -- let's try to look for an .ico by the same filename instead
    else if (_wcsicmp (PathFindExtensionW (sourcePath.c_str()), L".exe") == 0)
    {
      // Only the extension is replaced (case-insensitively), never an ".exe" found elsewhere in the path
      sourcePath.replace(sourcePath.size() - 4, 4, L".ico");
      ret = SKIF_Util_SaveExtractExeIcon (sourcePath, targetPath);
    }
  }

  return ret;
}

bool
SKIF_Util_GetDragFromMaximized (bool refresh)
{
  // DragFromMaximize and WindowArrangementActive registry keys are used since at least Windows 7
  // For some bloody reason these are _string_ registry values that holds a '1' or a '0'... WTF?!

  static int state = -1;

  if (state != -1 && ! refresh)
    return state;

  HKEY hKey;
  DWORD dwSize           =  0;
  WCHAR szData[MAX_PATH] = { };

  // Check if DragFromMaximize is enabled
  if (ERROR_SUCCESS   == RegOpenKeyExW (HKEY_CURRENT_USER, LR"(Control Panel\Desktop)", 0, KEY_READ | KEY_WOW64_64KEY, &hKey))
  {
    dwSize = sizeof(szData) / sizeof(WCHAR);
    if (ERROR_SUCCESS == RegGetValueW (hKey, NULL, L"DragFromMaximize",        RRF_RT_REG_SZ, NULL, &szData, &dwSize))
      state = (wcscmp (szData, L"1") == 0);

    dwSize = sizeof(szData) / sizeof(WCHAR);
    if (state && // Only check WindowArrangementActive if DragFromMaximize is enabled
        ERROR_SUCCESS == RegGetValueW (hKey, NULL, L"WindowArrangementActive", RRF_RT_REG_SZ, NULL, &szData, &dwSize))
      state = (wcscmp (szData, L"1") == 0);

    if (state)
      PLOG_DEBUG << "DragFromMaximize and WindowArrangementActive registry keys are enabled in Windows";
    else
      PLOG_DEBUG << "DragFromMaximize and/or WindowArrangementActive registry keys are disabled in Windows";

    RegCloseKey (hKey);
  }

  // If the state failed to be checked, assume it is disabled
  if (state == -1)
    state = 0;

  return state;
}

bool
SKIF_Util_GetControlledFolderAccess (void)
{
  static SKIF_CommonPathsCache& _path_cache = SKIF_CommonPathsCache::GetInstance ( );

  if (! SKIF_Util_IsWindows10OrGreater ( ))
    return false;

  static int state = -1;

  if (state != -1)
    return state;

  HKEY hKey;
  DWORD buffer = 0;
  DWORD size   = sizeof (buffer);

  // Check if Controlled Folder Access is enabled
  if (ERROR_SUCCESS == RegOpenKeyExW (HKEY_LOCAL_MACHINE, LR"(SOFTWARE\Microsoft\Windows Defender\Windows Defender Exploit Guard\Controlled Folder Access\)", 0, KEY_READ | KEY_WOW64_64KEY, &hKey))
  {
    // RRF_RT_REG_DWORD only accepts a REG_DWORD, so nothing larger than the 4 byte buffer can be written
    if (ERROR_SUCCESS == RegGetValueW (hKey, NULL, L"EnableControlledFolderAccess", RRF_RT_REG_DWORD, NULL, &buffer, &size))
    {
      // There are at least three possible states of controlled folder access,
      // corresponding to these values:
      //   0 - Disabled
      //   1 - Enforcement mode
      //   2 - Audit mode
      //
      // Only enforcement mode actually prevents writing to the controlled folders.
      // SKIF shouldn't care if the user is using audit mode, so we'll treat audit mode
      // as equivalent to controlled folder access being disabled.
      state = (buffer == 1);
    }

    PLOG_DEBUG << "Detected CFA as being " << ((state) ? "enabled" : "disabled");

    RegCloseKey (hKey);

    if (state)
    {
      // Regular users / unelevated processes has read access to this key on Windows 10,
      //   but apparently not on Windows 11 so this check will fail on that OS.
      if (ERROR_SUCCESS == RegOpenKeyExW (HKEY_LOCAL_MACHINE, LR"(SOFTWARE\Microsoft\Windows Defender\Windows Defender Exploit Guard\Controlled Folder Access\AllowedApplications\)", 0, KEY_READ | KEY_WOW64_64KEY, &hKey))
      {
        if (ERROR_SUCCESS == RegQueryValueEx (hKey, _path_cache.skif_executable, NULL, NULL, NULL, NULL))
          state = 0;

        if (state)
          PLOG_DEBUG << "SKIF has not been whitelisted!";
        else
          PLOG_DEBUG << "SKIF has been whitelisted";

        RegCloseKey (hKey);
      }
    }
  }

  // If the state failed to be checked, assume it is disabled
  if (state == -1)
    state = 0;

  return state;
}

int
SKIF_Util_RegisterApp (bool force)
{
  static SKIF_CommonPathsCache& _path_cache = SKIF_CommonPathsCache::GetInstance ( );
  static SKIF_RegistrySettings& _registry   = SKIF_RegistrySettings::GetInstance ( );
  static SKIF_InjectionContext& _inject     = SKIF_InjectionContext::GetInstance ( );

  static int ret = -1;

  if (ret != -1 && ! force)
    return ret;

  if (! _inject.bHasServlet)
  {
    PLOG_ERROR << "Missing critical service components!";
    ret = 0;
    return ret;
  }

  std::wstring wsExePath = std::wstring (_path_cache.skif_executable);

  if (_registry.wsPath            == _path_cache.specialk_userdata &&
      _registry.wsAppRegistration == wsExePath)
  {
    ret = 1;
  }

  else if (force || _registry.wsPath.empty() || _registry.wsAppRegistration.empty())
  {
    ret = 1;

    if (_registry.regKVAppRegistration.putData (wsExePath))
      PLOG_INFO << "App registration was successful: " << wsExePath;
    else
    {
      PLOG_ERROR << "Failed to register SKIF in Windows";
      ret = 0;
    }

    if (_registry.regKVPath.putData (_path_cache.specialk_userdata))
      PLOG_INFO << "Updated central Special K userdata location: " << _path_cache.specialk_userdata;
    else
    {
      PLOG_ERROR << "Failed to update the central Special K userdata location!";
      ret = 0;
    }
  }

  return ret;
}


// DWM's OverlayTestMode is a level and not a set of flags, despite what the commonly used value (5) suggests.
// From dwmcore.dll of Windows build 26100.9974, which only reads the value when DWM starts:
//  >= 1: the areas of overlays are tinted
//  >= 4: the driver is also not asked whether overlays are supported; DWM assumes that they always are
//  == 5: every display is treated as if it only has a single plane, which disables MPOs
constexpr DWORD DWMOverlayTestMode_MPODisabled = 5;

bool
SKIF_Util_IsMPOsDisabledInRegistry (bool refresh)
{
  if (! SKIF_Util_IsWindows10OrGreater ( ))
    return false;

  static bool  isChecked        = false;
  static bool  isDisabled       = false;
  DWORD        dwDisableOverlay = 0,
               dwOverlayTestMode = 0;

  if (isChecked && ! refresh)
    return isDisabled;

  HKEY  hKey;
  DWORD dwValue = 0,
        dwSize  = sizeof (dwValue);

  // Check if GraphicsDrivers's DisableOverlays has MPOs disabled (any other value than 0)
  if (ERROR_SUCCESS == RegOpenKeyExW (HKEY_LOCAL_MACHINE, LR"(SYSTEM\CurrentControlSet\Control\GraphicsDrivers\)", 0, KEY_READ | KEY_WOW64_64KEY, &hKey))
  {
    // RRF_RT_REG_DWORD only accepts a REG_DWORD, so nothing larger than the 4 byte buffer can be written
    dwValue = 0;
    dwSize  = sizeof (dwValue);
    if (ERROR_SUCCESS == RegGetValueW (hKey, NULL, L"DisableOverlays", RRF_RT_REG_DWORD, NULL, &dwValue, &dwSize))
    {
      dwDisableOverlay = dwValue;
      PLOG_VERBOSE << "DisableOverlays registry value is set to: " << dwDisableOverlay;
    }

    RegCloseKey (hKey);
  }

  // Check if DWM's OverlayTestMode has MPOs disabled
  if (ERROR_SUCCESS == RegOpenKeyExW (HKEY_LOCAL_MACHINE, LR"(SOFTWARE\Microsoft\Windows\Dwm\)", 0, KEY_READ | KEY_WOW64_64KEY, &hKey))
  {
    dwValue = 0;
    dwSize  = sizeof (dwValue);
    if (ERROR_SUCCESS == RegGetValueW (hKey, NULL, L"OverlayTestMode", RRF_RT_REG_DWORD, NULL, &dwValue, &dwSize))
    {
      dwOverlayTestMode = dwValue;
      PLOG_VERBOSE << "OverlayTestMode registry value is set to: " << dwOverlayTestMode;
    }

    RegCloseKey (hKey);
  }

  isChecked  = true;
  isDisabled = (dwDisableOverlay != 0 || dwOverlayTestMode == DWMOverlayTestMode_MPODisabled);

  return isDisabled;
}


void
SKIF_Util_GetMonitorHzPeriod (HWND hwnd, DWORD dwFlags, DWORD& dwPeriod)
{
  DEVMODE
    dm        = { };
    dm.dmSize = sizeof (DEVMODE);

  MONITORINFOEX
    minfoex        = { };
    minfoex.cbSize = sizeof (MONITORINFOEX);

  HMONITOR
      hMonitor  = MonitorFromWindow (hwnd, dwFlags);
  if (hMonitor != NULL)
    if (GetMonitorInfo (hMonitor, (LPMONITORINFOEX)&minfoex))
      if (EnumDisplaySettings (minfoex.szDevice, ENUM_CURRENT_SETTINGS, &dm))
        dwPeriod = dm.dmDisplayFrequency * 1000;

  if (dwPeriod == 0)
  {
    PLOG_WARNING << "Monitor refresh rate period is zero?! Raising to 60 (16ms)";
    dwPeriod = 62500; // In case we go too low, use 16 ms (60 Hz) to prevent division by zero later
  }

  else
    PLOG_INFO << "Successfully retrieved the monitor refresh rate period (" << static_cast<float> (dwPeriod / 1000) << ") !";
}

bool
SKIF_Util_SetClipboardData (const std::wstring_view& data)
{
  bool result = false;

  bool clipboard_open = false;

  for (auto attempts = 0; attempts < 8; ++attempts)
  {
    if (attempts > 0)
    {
      Sleep (1 << (attempts - 1));
    }

    if (OpenClipboard (SKIF_ImGui_hWnd))
    {
      clipboard_open = true;
      break;
    }
  }

  if (clipboard_open)
  {
    HGLOBAL hGlobal = GlobalAlloc (GMEM_MOVEABLE, (data.size() + 1)  * sizeof (wchar_t));

    if (hGlobal)
    {
      wchar_t *pszDestination = static_cast<wchar_t*> (GlobalLock (hGlobal));

      if (pszDestination != nullptr)
      {
        // A wstring_view is not guaranteed to be null-terminated, so copy its characters and terminate explicitly
        memcpy (pszDestination, data.data(), data.length() * sizeof (wchar_t));
        pszDestination [data.length()] = L'\0';
        GlobalUnlock (hGlobal);

        EmptyClipboard ( );
        result = SetClipboardData (CF_UNICODETEXT, hGlobal);
      }

      if (! result)
        GlobalFree (hGlobal);
    }

    CloseClipboard ( );
  }

  return result;
}

// Adds/removes the given environment variables in a given environment block, in a single pass
//   (an empty value removes the variable)
// Parts of this is CC BY-SA 4.0, https://stackoverflow.com/a/59597519
std::wstring
SKIF_Util_AddEnvironmentBlock (const void* pEnvBlock, const std::map<std::wstring, std::wstring>& vars)
{
  std::map <std::wstring,
            std::wstring> env;
  const wchar_t*   currentEnv = (const wchar_t*)pEnvBlock;

  // Parse the given block into a map of key/value pairs
  while (*currentEnv)
  {
    std::wstring  key, value,
                  keyValue = currentEnv;

    size_t pos  = keyValue.find(L'=', 1); // The first '=' ends the name (values may contain '='); start at 1 to skip the leading '=' of hidden variables such as "=C:"
    if (   pos !=     std::wstring::npos)
      key       = keyValue.substr(0, pos); // Extract the environment variable name from the given "key=value" string
    else
      key       = keyValue; // Environment variable lacks a = sign ?!

    // We store the whole "key=value" string as the value in the map
    // Environment variables must also end with a null terminator
    value       = keyValue + L'\0';

    env[SKIF_Util_ToLowerW (key)] = value;
    currentEnv += keyValue.size() + 1;
  }

  // Add/remove the given variables based on their values
  for (const auto& [varName, varValue] : vars)
  {
    if (varName.empty())
      continue;

    if (varValue.empty())
      env.erase (SKIF_Util_ToLowerW (varName));
    else
      env[       SKIF_Util_ToLowerW (varName)] = varName + L'=' + varValue + L'\0';
  }

#if _DEBUG
  for (auto& item : env)
  {
    OutputDebugString(L"key: ");
    OutputDebugString(item.first.c_str());
    OutputDebugString(L" - value: ");
    OutputDebugString(item.second.c_str());
    OutputDebugString(L"\n");
  }
#endif

  // Serialize the map into a new buffer
  std::wstring result;

  for (auto& item : env)
    result += item.second;

  // Indicate the end of the environment block using an additional null terminator
  result += L'\0';

  return result;
}

// Adds/removes a single environment variable in a given environment block (an empty value removes it)
std::wstring
SKIF_Util_AddEnvironmentBlock (const void* pEnvBlock, const std::wstring& varName, const std::wstring& varValue)
{
  return SKIF_Util_AddEnvironmentBlock (pEnvBlock,
           (varName.empty ()) ? std::map<std::wstring, std::wstring> { }
                              : std::map<std::wstring, std::wstring> { { varName, varValue } });
}

void
SKIF_Util_FileExplorer_SelectFile (PCWSTR filePath)
{
  struct thread_s {
    std::wstring path = L"";
  };

  thread_s* data = new thread_s;
  data->path = filePath;

  HANDLE hWorkerThread = (HANDLE)
  _beginthreadex (nullptr, 0x0, [](void* var) -> unsigned
  {
    CoInitialize (NULL);

    SKIF_Util_SetThreadDescription (GetCurrentThread (), L"Worker_SelectFile");

    thread_s* _data = static_cast<thread_s*>(var);

    // PIDLIST_ABSOLUTE: The ITEMIDLIST is absolute and has been allocated, as indicated by its being non-constant.
    // This means that it needs to be deallocated with ILFree when it is no longer needed.
    // Because it is a direct pointer to allocated memory, it is aligned.
    PIDLIST_ABSOLUTE iidlPtr = nullptr;

    // Unused
    SFGAOF           flags   = 0;

    if (PathFileExists (_data->path.c_str()))
    {
      // You should call this function from a background thread. Failure to do so could cause the UI to stop responding.
      if (S_OK == SHParseDisplayName (_data->path.c_str(), nullptr, &iidlPtr, 0, &flags))
      {
        // CoInitialize or CoInitializeEx must be called before using SHOpenFolderAndSelectItems.
        // Not doing so causes SHOpenFolderAndSelectItems to fail.
        if (S_OK == SHOpenFolderAndSelectItems (iidlPtr, 0, nullptr, 0))
        { } // Success

        // Use the task allocator to free to returned pidl
        ILFree (iidlPtr);
      }
    }

    else {
      SKIF_Util_ExplorePath (std::filesystem::path(_data->path).parent_path().wstring());
    }

    // Free up the memory we allocated
    delete _data;

    CoUninitialize ( );

    return 0;
  }, data, 0x0, nullptr);

  if (hWorkerThread != NULL) // We don't care about how it goes so the handle is unneeded
    CloseHandle (hWorkerThread);
  else // Someting went wrong during thread creation, so free up the memory we allocated earlier
    delete data;
}

bool
SKIF_Util_FileExplorer_DeleteFile (PCWSTR filePath, bool hideWarning)
{
  bool ret = false;

  IShellItem* psi = nullptr;
  if (SUCCEEDED (SHCreateItemFromParsingName (filePath, nullptr, IID_PPV_ARGS(&psi))))
  {
    IFileOperation* pfo = nullptr;
    if (SUCCEEDED (CoCreateInstance (CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&pfo))))
    {
      // This primarily adheres to Explorer's "Display delete confirmation dialog" setting
      //   i.e. if that setting is disabled, the confirmation won't appear regardless
      DWORD flags  =
        FOF_FILESONLY | FOFX_RECYCLEONDELETE | FOFX_ADDUNDORECORD | ((hideWarning) ? FOF_NOCONFIRMATION : FOF_WANTNUKEWARNING); // FOF_WANTNUKEWARNING only seems to trigger on network shares

      if (SUCCEEDED (pfo->SetOperationFlags (flags)))
      {
        if (SUCCEEDED (pfo->DeleteItem (psi, nullptr)))
        {
          ret = SUCCEEDED (pfo->PerformOperations());
        }
      }

      pfo->Release();
    }

    psi->Release();
  }

  return ret;
}

void
SKIF_Util_FileExplorer_ContextMenuFile (PCWSTR filePath, HWND hWndOwner)
{
  HRESULT hr = CoInitializeEx (nullptr, COINIT_APARTMENTTHREADED);
  
  if (SUCCEEDED(hr))
  {
    // You should call this function from a background thread.
    // Failure to do so could cause the UI to stop responding.
    PIDLIST_ABSOLUTE iidlPtr = nullptr;
    hr = SHParseDisplayName (filePath, NULL, &iidlPtr, 0, nullptr);
    // Let us take the risk since TrackPopupMenuEx() needs to be called from the UI thread

    if (SUCCEEDED (hr))
    {
      CComPtr<IShellFolder> parentFolder;
      LPCITEMIDLIST child        = nullptr;

      hr = SHBindToParent (iidlPtr, IID_PPV_ARGS(&parentFolder), &child);

      if (SUCCEEDED (hr))
      {
        CComPtr<IContextMenu> ctxMenu;
        hr = parentFolder->GetUIObjectOf (hWndOwner, 1, &child, IID_IContextMenu, nullptr, (void**)&ctxMenu);

        if (SUCCEEDED (hr))
        {
          HMENU hMenu = CreatePopupMenu();
          ctxMenu->QueryContextMenu (hMenu, 0, 1, 0x7FFF, CMF_NORMAL);

          POINT cur = { };
          GetCursorPos (&cur);

          int cmd = TrackPopupMenuEx (hMenu, TPM_RETURNCMD, cur.x, cur.y, hWndOwner, nullptr);

          if (cmd > 0)
          {
            CMINVOKECOMMANDINFOEX
              info        = { sizeof(info) };
              info.fMask  = CMIC_MASK_UNICODE;
              info.hwnd   = hWndOwner;
              info.lpVerb = MAKEINTRESOURCEA(cmd - 1);
              info.nShow  = SW_SHOWNORMAL;

            ctxMenu->InvokeCommand ((LPCMINVOKECOMMANDINFO)&info);
          }

          DestroyMenu (hMenu);
        }
      }

      CoTaskMemFree (iidlPtr);
    }

    CoUninitialize ( );
  }
}

HRESULT
SKIF_Util_FileExplorer_SaveFile (LPWSTR *pszPath, HWND hwndOwner, std::vector<COMDLG_FILTERSPEC> fileTypes, FILEOPENDIALOGOPTIONS dialogOptions, const GUID defaultFolder, PCWSTR defaultFolderPath, PCWSTR defaultExtension)
{
  IFileSaveDialog  *pFileSave = nullptr;
  HRESULT hr = E_UNEXPECTED;

  hr = CoCreateInstance (CLSID_FileSaveDialog, NULL, CLSCTX_ALL,
                          IID_IFileSaveDialog, reinterpret_cast<void**> (&pFileSave));

  if (SUCCEEDED(hr))
  {
    IShellItem* psiDefaultFolder = nullptr;

    // Force the dialogue to open a specific folder
    if (defaultFolderPath != nullptr && wcscmp (defaultFolderPath, L"\0") != 0)
    {
      if (S_OK == SHCreateItemFromParsingName (defaultFolderPath, nullptr, IID_PPV_ARGS(&psiDefaultFolder)))
      {
        pFileSave->SetFolder (psiDefaultFolder);
        psiDefaultFolder->Release();
      }
    }

    // Otherwise set a default folder
    else if (S_OK == SHGetKnownFolderItem (defaultFolder, KF_FLAG_DEFAULT, NULL, IID_IShellItem, (void**)&psiDefaultFolder))
    {
      pFileSave->SetDefaultFolder (psiDefaultFolder);
      psiDefaultFolder->Release();
    }

    if (fileTypes.size())
      pFileSave->SetFileTypes (static_cast<UINT>(fileTypes.size()), fileTypes.data());

    if (dialogOptions != 0)
      pFileSave->SetOptions   (dialogOptions);

    if (defaultExtension != nullptr && wcscmp (defaultExtension, L"\0") != 0)
      pFileSave->SetDefaultExtension (defaultExtension);

    hr = pFileSave->Show      (hwndOwner);

    if (S_OK == hr)
    {
      IShellItem      *pItem      = nullptr;

      if (S_OK == pFileSave->GetResult (&pItem))
      {
        hr = pItem->GetDisplayName (SIGDN_FILESYSPATH, pszPath); // SIGDN_URL
        pItem->Release();
      }
    }

    pFileSave->Release();
  }

  PLOG_ERROR_IF(FAILED(hr)) << SKIF_Util_GetErrorAsWStr (HRESULT_CODE(hr));

  return hr;
}

HRESULT
SKIF_Util_FileExplorer_BrowseForFile (LPWSTR *pszPath, HWND hwndOwner, std::vector<COMDLG_FILTERSPEC> fileTypes, FILEOPENDIALOGOPTIONS dialogOptions, const GUID defaultFolder, PCWSTR defaultFolderPath)
{
  IFileOpenDialog  *pFileOpen = nullptr;
  HRESULT hr = E_UNEXPECTED;

  hr = CoCreateInstance (CLSID_FileOpenDialog, NULL, CLSCTX_ALL,
                          IID_IFileOpenDialog, reinterpret_cast<void**> (&pFileOpen));

  if (SUCCEEDED (hr))
  {
    IShellItem* psiDefaultFolder = nullptr;

    // Force the dialogue to open a specific folder
    if (defaultFolderPath != nullptr && wcscmp (defaultFolderPath, L"\0") != 0)
    {
      if (S_OK == SHCreateItemFromParsingName (defaultFolderPath, nullptr, IID_PPV_ARGS(&psiDefaultFolder)))
      {
        pFileOpen->SetFolder (psiDefaultFolder);
        psiDefaultFolder->Release();
      }
    }

    // Otherwise set a default folder
    else if (S_OK == SHGetKnownFolderItem (defaultFolder, KF_FLAG_DEFAULT, NULL, IID_IShellItem, (void**)&psiDefaultFolder))
    {
      pFileOpen->SetDefaultFolder (psiDefaultFolder);
      psiDefaultFolder->Release();
    }

    if (fileTypes.size())
      pFileOpen->SetFileTypes (static_cast<UINT>(fileTypes.size()), fileTypes.data());

    if (dialogOptions != 0)
      pFileOpen->SetOptions   (dialogOptions);

    hr = pFileOpen->Show      (hwndOwner);

    if (S_OK == hr)
    {
      IShellItem      *pItem      = nullptr;
      IShellItemArray* pItemArray = nullptr;

      if (S_OK == pFileOpen->GetResults (&pItemArray))
      {
        if (S_OK == pItemArray->GetItemAt (0, &pItem))
        {
          hr = pItem->GetDisplayName (SIGDN_FILESYSPATH, pszPath); // SIGDN_URL
          pItem->Release();
        }

        pItemArray->Release();
      }
    }

    pFileOpen->Release();
  }

  PLOG_ERROR_IF(FAILED(hr)) << SKIF_Util_GetErrorAsWStr (HRESULT_CODE(hr));

  return hr;
}

HRESULT
SKIF_Util_FileExplorer_BrowseForFolder (LPWSTR *pszPath, HWND hwndOwner, const GUID defaultFolder, PCWSTR defaultFolderPath)
{
  return SKIF_Util_FileExplorer_BrowseForFile (pszPath, hwndOwner, { }, (FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM), defaultFolder, defaultFolderPath);
}

static int
CALLBACK
SKIF_Util_FileExplorer_BrowseForFolderXP_CallbackProc (HWND hWnd,UINT uMsg, LPARAM lParam, LPARAM lpData)
{
  UNREFERENCED_PARAMETER (lParam);

  if (uMsg == BFFM_INITIALIZED)
    SendMessage (hWnd, BFFM_SETSELECTION, TRUE, lpData);

  return 0;
}

std::wstring
SKIF_Util_FileExplorer_BrowseForFolderXP (PCWSTR defaultPath)
{
  TCHAR path[MAX_PATH] = { };

  BROWSEINFO
    bi = { };
    bi.lpszTitle  = L"Select a new screenshot folder to use:";
    bi.ulFlags    = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    bi.lpfn       = SKIF_Util_FileExplorer_BrowseForFolderXP_CallbackProc;
    bi.lParam     = (LPARAM) defaultPath;

  LPITEMIDLIST pidl = SHBrowseForFolder ( &bi );

  if ( pidl != 0 )
  {
    SHGetPathFromIDList ( pidl, path );
    CoTaskMemFree (pidl);
  }

  return path;
}

bool
SKIF_Util_Files_PruneOlderThan (std::wstring path, ULONGLONG secondsSince)
{
  if (path.empty())
    return false;

  if (! path.ends_with (LR"(\)"))
    path += LR"(\)";

  // Clear out any temp files older than the threshold
  //   (FILETIME counts 100-nanosecond intervals; the cutoff is computed once instead of per file)
  FILETIME ftNow = { };
  GetSystemTimeAsFileTime (&ftNow);

  const ULONGLONG ullNow    = (static_cast<ULONGLONG> (ftNow.dwHighDateTime) << 32) | ftNow.dwLowDateTime;
  const ULONGLONG ullAge    = secondsSince * 10'000'000ULL;
  const ULONGLONG ullCutoff = (ullAge < ullNow) ? ullNow - ullAge : 0;

  auto _isLastModified = [ullCutoff](FILETIME ftLastWriteTime) -> bool
  {
    const ULONGLONG ullLastWrite = (static_cast<ULONGLONG> (ftLastWriteTime.dwHighDateTime) << 32) | ftLastWriteTime.dwLowDateTime;

    // Older than the threshold if it was last written before the cutoff
    return (ullLastWrite < ullCutoff);
  };

  HANDLE hFind        = INVALID_HANDLE_VALUE;
  WIN32_FIND_DATA ffd = { };

  hFind =
    FindFirstFileExW ((path + L"*").c_str(), FindExInfoBasic, &ffd, FindExSearchNameMatch, NULL, NULL);

  if (INVALID_HANDLE_VALUE != hFind)
  {
    if (_isLastModified   (ffd.ftLastWriteTime))
      DeleteFile  ((path + ffd.cFileName).c_str());

    while (FindNextFile (hFind, &ffd))
      if (_isLastModified   (ffd.ftLastWriteTime))
        DeleteFile  ((path + ffd.cFileName).c_str());

    FindClose (hFind);
  } else return false;

  return true;
}

bool
SKIF_Util_Files_PruneToLatestN (std::wstring path, size_t filesToRetain)
{
  if (path.empty())
    return false;

  if (! path.ends_with (LR"(\)"))
    path += LR"(\)";

  HANDLE hFind        = INVALID_HANDLE_VALUE;
  WIN32_FIND_DATA ffd = { };
  std::vector<WIN32_FIND_DATA> files;

  // This excludes the . and .. items
  auto _isValid = [](const wchar_t* str) -> bool
  { return (! ((str[0] == '.') && ((str[1] == '\0') || (str[1] == '.' && str[2] == '\0')))); };

  hFind =
    FindFirstFileExW ((path + L"*").c_str(), FindExInfoBasic, &ffd, FindExSearchNameMatch, NULL, NULL);

  if (INVALID_HANDLE_VALUE != hFind)
  {
    if (_isValid (ffd.cFileName))
      files.push_back (ffd);

    while (FindNextFile (hFind, &ffd))
      if (_isValid (ffd.cFileName))
        files.push_back (ffd);

    FindClose (hFind);
  } else return false;

  if (files.size() > filesToRetain)
  {
    std::sort (files.begin(), files.end(), [](const WIN32_FIND_DATA& a, const WIN32_FIND_DATA& b)
      { return (CompareFileTime (&a.ftLastWriteTime, &b.ftLastWriteTime) == -1); } // First file time is earlier than second file time.
    );

    for (size_t i = 0; i < (files.size() - filesToRetain); i++)
      DeleteFile ((path + files[i].cFileName).c_str());

    return true;
  }

  return false;
}

// Allow dark mode for the app
// Only available on Windows 10 1809
// Replaced with SetPreferredAppMode on Windows 10 1903 and later
bool
SKIF_Util_AllowDarkModeForApp (bool allow)
{
  if (! SKIF_Util_IsWindowsVersionExactly (10, 0, 17763))
    return false;

  using AllowDarkModeForApp_pfn =
           bool (WINAPI *)(bool);

  static AllowDarkModeForApp_pfn
         AllowDarkModeForApp =
        (AllowDarkModeForApp_pfn)GetProcAddress (LoadLibraryEx (L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32),
        MAKEINTRESOURCEA (135)); // Ordinal 135

  if (AllowDarkModeForApp == nullptr)
    return false;

  return AllowDarkModeForApp (allow);
}

// Sets a new app color mode and returns the previous one
// Available on Windows 10 1903 and later
PreferredAppMode
SKIF_Util_SetPreferredAppMode (PreferredAppMode mode)
{
  if (! SKIF_Util_IsWindowsVersionOrGreater (10, 0, 18362))
    return PreferredAppMode::Default;

  using SetPreferredAppMode_pfn =
           PreferredAppMode (WINAPI *)(PreferredAppMode);

  static SetPreferredAppMode_pfn
         SetPreferredAppMode =
        (SetPreferredAppMode_pfn)GetProcAddress (LoadLibraryEx (L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32),
        MAKEINTRESOURCEA (135)); // Ordinal 135

  if (SetPreferredAppMode == nullptr)
    return PreferredAppMode::Default;

  return SetPreferredAppMode (mode);
}

// Enable Windows to use dark decorations where possible (e.g. title bar, context menus, etc)
void
SKIF_Util_UpdateAppColorMode (void)
{
  static SKIF_RegistrySettings& _registry = SKIF_RegistrySettings::GetInstance ( );

  // Light mode
  if (_registry._StyleLightMode)
    SKIF_Util_SetPreferredAppMode (PreferredAppMode::ForceLight);

  // Dark mode
  else if (! SKIF_Util_AllowDarkModeForApp (true))
    SKIF_Util_SetPreferredAppMode (PreferredAppMode::AllowDark);
}

static HRESULT
SKIF_UtilInt_ExtractFileFromZip (IShellFolder* root, const std::wstring& innerPath, const std::wstring& destPath)
{
  auto _FindChild = [](IShellFolder* folder, PCWSTR name, PITEMID_CHILD* out) ->
  HRESULT
  {
    CComPtr<IEnumIDList> en;
    HRESULT hr = folder->EnumObjects (nullptr, SHCONTF_FOLDERS | SHCONTF_NONFOLDERS | SHCONTF_INCLUDEHIDDEN, &en);

    if (hr != S_OK)
      return (FAILED (hr) ? hr : E_FAIL);
 
    PITEMID_CHILD        pidl = nullptr;
    while (en->Next (1, &pidl,  nullptr) == S_OK)
    {
      STRRET sr;
      WCHAR buf[MAX_PATH];
      if (SUCCEEDED (folder->GetDisplayNameOf (pidl, SHGDN_INFOLDER | SHGDN_FORPARSING, &sr)) &&
          SUCCEEDED (StrRetToBufW (&sr, pidl, buf, ARRAYSIZE (buf))) &&
          StrCmpIW (buf, name) == 0)
      {
        *out = pidl;
        return S_OK;
      }

      CoTaskMemFree (pidl);
    }

    PLOG_VERBOSE << "Could not find " << name << " in folder " << folder;

    return HRESULT_FROM_WIN32 (ERROR_FILE_NOT_FOUND);
  };

  CComPtr<IShellFolder> folder = root;
  CComPtr<IStream> src;
  size_t pos = 0;
  HRESULT hr;
 
  while (true)
  {
    size_t next       = innerPath.find_first_of(L"\\/", pos);
    bool last         = (next == std::wstring::npos);
    std::wstring part = innerPath.substr (pos, last ? std::wstring::npos : next - pos);
 
    PITEMID_CHILD child = nullptr;
    hr = _FindChild (folder.p, part.c_str(), &child);

    if (FAILED (hr))
      return hr;
 
    if (last)
      hr = folder->BindToStorage (child, nullptr, IID_PPV_ARGS (&src));

    else
    {
      CComPtr<IShellFolder> sub;
      hr = folder->BindToObject  (child, nullptr, IID_PPV_ARGS (&sub));
      if (SUCCEEDED (hr))
        folder = sub;
    }

    CoTaskMemFree (child);

    if (FAILED (hr))
      return hr;

    if (last)
      break;

    pos = next + 1;
  }

  CComPtr<IStream> dst;
  hr = SHCreateStreamOnFileEx (destPath.c_str(),
      STGM_CREATE | STGM_WRITE | STGM_SHARE_EXCLUSIVE,
      FILE_ATTRIBUTE_NORMAL, TRUE, nullptr, &dst);

  if (FAILED (hr))
    return hr;
 
  ULARGE_INTEGER
    max;
    max.QuadPart = ~0ULL;

  hr = src->CopyTo (dst.p, max, nullptr, nullptr);

  if (SUCCEEDED (hr))
    hr = dst->Commit (STGC_DEFAULT);

  return hr;
}

// InnerPaths is the absolute inner path of the file to extract from the archive
//              e.g. "SpecialK32.dll" extracts from the root folder,
//   while "Subfolder\SpecialK32.dll" extracts from said subfolder.
HRESULT
SKIF_Util_ExtractFromZip (PCWSTR zipPath, PCWSTR destDir, std::vector <std::pair <std::wstring, HRESULT>>* innerPaths)
{
  if (zipPath == nullptr || destDir == nullptr || innerPaths == nullptr)
    return E_INVALIDARG;

  // RPC_E_CHANGED_MODE means COM is already initialized (as MTA) on this thread, which works just as well
  const HRESULT hrCoInit = CoInitializeEx (nullptr, COINIT_APARTMENTTHREADED);

  if (FAILED (hrCoInit) && hrCoInit != RPC_E_CHANGED_MODE)
    return hrCoInit;

  HRESULT hr = S_OK;

  // Scoped so every COM object is released before CoUninitialize ( ), and every path reaches it
  {
    PIDLIST_ABSOLUTE zipPidl = nullptr;
    hr = SHParseDisplayName (zipPath, nullptr, &zipPidl, 0, nullptr);

    CComPtr<IShellFolder> root;

    if (SUCCEEDED (hr))
    {
      hr = SHBindToObject (nullptr, zipPidl, nullptr, IID_PPV_ARGS(&root));
      CoTaskMemFree (zipPidl);
    }

    if (SUCCEEDED (hr))
    {
      HRESULT firstError = S_OK;

      std::error_code ec;
      // Create any missing directories
      if (! std::filesystem::exists (            destDir, ec))
            std::filesystem::create_directories (destDir, ec);

      for (auto it = innerPaths->begin(); it != innerPaths->end(); ++it)
      {
        std::wstring dest = std::wstring(destDir) + LR"(\)" + it->first;

        // Normalize all paths (keeps the leading \\ of UNC paths)
        dest = SKIF_Util_NormalizeFullPath (dest);

        it->second = SKIF_UtilInt_ExtractFileFromZip (root.p, it->first, dest);

        // Return the first error, or S_FALSE if the file could not be found
        if (FAILED (it->second) && SUCCEEDED (firstError))
          firstError = (it->second == HRESULT_FROM_WIN32 (ERROR_FILE_NOT_FOUND)) ? S_FALSE : it->second;
      }

      hr = firstError;
    }
  }

  if (SUCCEEDED (hrCoInit))
    CoUninitialize ( );

  return hr;
}

HRESULT
WINAPI
SKIF_Util_SHGetKnownFolderItem (REFKNOWNFOLDERID rfid, KNOWN_FOLDER_FLAG flags, HANDLE hToken, REFIID riid, void** ppv)
{
  using SHGetKnownFolderItem_pfn =
    HRESULT (WINAPI *)(REFKNOWNFOLDERID rfid, KNOWN_FOLDER_FLAG flags, HANDLE hToken, REFIID riid, void** ppv);

  static SHGetKnownFolderItem_pfn
    SKIF_SHGetKnownFolderItem =
        (SHGetKnownFolderItem_pfn)GetProcAddress (LoadLibraryEx (L"shell32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32),
        "SHGetKnownFolderItem");

  if (SKIF_SHGetKnownFolderItem == nullptr)
    return E_NOTIMPL;

  return SKIF_SHGetKnownFolderItem (rfid, flags, hToken, riid, ppv);
}

// Effective Power Mode (Windows 10 1809+)
typedef enum EFFECTIVE_POWER_MODE {
    EffectivePowerModeNone    = -1,   // Used as default value if querying failed
    EffectivePowerModeBatterySaver,
    EffectivePowerModeBetterBattery,
    EffectivePowerModeBalanced,
    EffectivePowerModeHighPerformance,
    EffectivePowerModeMaxPerformance, // EFFECTIVE_POWER_MODE_V1
    EffectivePowerModeGameMode,
    EffectivePowerModeMixedReality,   // EFFECTIVE_POWER_MODE_V2
} EFFECTIVE_POWER_MODE;

std::atomic<EFFECTIVE_POWER_MODE> enumEffectivePowerMode          = EffectivePowerModeNone;

#define EFFECTIVE_POWER_MODE_V1 (0x00000001)
#define EFFECTIVE_POWER_MODE_V2 (0x00000002)

typedef VOID WINAPI EFFECTIVE_POWER_MODE_CALLBACK (
    _In_     EFFECTIVE_POWER_MODE  Mode,
    _In_opt_ VOID                 *Context
);

VOID WINAPI SKIF_Util_EffectivePowerModeCallback (
    _In_     EFFECTIVE_POWER_MODE  Mode,
    _In_opt_ VOID                 *Context
)
{
  UNREFERENCED_PARAMETER (Context);

  enumEffectivePowerMode.store (Mode);

  PostMessage (SKIF_Notify_hWnd, WM_SKIF_POWERMODE, NULL, NULL);
};

// Retrieve the current effective power mode as a string
std::string SKIF_Util_GetEffectivePowerMode (void)
{
  std::string sMode;

  switch (enumEffectivePowerMode.load( ))
  {
  case EffectivePowerModeNone:
    sMode = "None";
    break;
  case EffectivePowerModeBatterySaver:
    sMode = "Battery Saver";
    break;
  case EffectivePowerModeBetterBattery:
    sMode = "Better Battery";
    break;
  case EffectivePowerModeBalanced:
    sMode = "Balanced";
    break;
  case EffectivePowerModeHighPerformance:
    sMode = "High Performance";
    break;
  case EffectivePowerModeMaxPerformance:
    sMode = "Max Performance";
    break;
  case EffectivePowerModeGameMode:
    sMode = "Game Mode";
    break;
  case EffectivePowerModeMixedReality:
    sMode = "Mixed Reality";
    break;
  default:
    sMode = "Unknown Mode";
    break;
  }

  return sMode;
}

// Register SKIF for effective power notifications on Windows 10 1809+
void SKIF_Util_SetEffectivePowerModeNotifications (bool enable)
{
  static HANDLE
      hEffectivePowerModeRegistration  = NULL;
  if (hEffectivePowerModeRegistration != NULL &&   enable) return;
  if (hEffectivePowerModeRegistration == NULL && ! enable) return;

  using PowerRegisterForEffectivePowerModeNotifications_pfn =
    HRESULT (WINAPI *)(ULONG Version, EFFECTIVE_POWER_MODE_CALLBACK *Callback, VOID *Context, VOID **RegistrationHandle);

  static PowerRegisterForEffectivePowerModeNotifications_pfn
    SKIF_PowerRegisterForEffectivePowerModeNotifications =
        (PowerRegisterForEffectivePowerModeNotifications_pfn)GetProcAddress (LoadLibraryEx (L"powrprof.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32),
        "PowerRegisterForEffectivePowerModeNotifications");

  using PowerUnregisterFromEffectivePowerModeNotifications_pfn =
    HRESULT (WINAPI *)(VOID *RegistrationHandle);

  static PowerUnregisterFromEffectivePowerModeNotifications_pfn
    SKIF_PowerUnregisterFromEffectivePowerModeNotifications =
        (PowerUnregisterFromEffectivePowerModeNotifications_pfn)GetProcAddress (LoadLibraryEx (L"powrprof.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32),
        "PowerUnregisterFromEffectivePowerModeNotifications");

  if (SKIF_PowerRegisterForEffectivePowerModeNotifications      != nullptr)
  {
    if (SKIF_PowerUnregisterFromEffectivePowerModeNotifications != nullptr)
    {
      if (enable)
      {
        PLOG_DEBUG << "Registering SKIF for effective power mode notifications";
        SKIF_PowerRegisterForEffectivePowerModeNotifications    (EFFECTIVE_POWER_MODE_V2, SKIF_Util_EffectivePowerModeCallback, NULL, &hEffectivePowerModeRegistration);
      }

      else {
        PLOG_DEBUG << "Unregistering SKIF for effective power mode notifications...";
        SKIF_PowerUnregisterFromEffectivePowerModeNotifications (hEffectivePowerModeRegistration);
        hEffectivePowerModeRegistration = NULL; // Allows registering again later
      }
    }
  }
}



// High Dynamic Range (HDR)

#if (NTDDI_VERSION < NTDDI_WIN11_GA)

typedef enum _DISPLAYCONFIG_ADVANCED_COLOR_MODE
{
    DISPLAYCONFIG_ADVANCED_COLOR_MODE_SDR,          // RGB888 composition, display-referred color, display-referred luminance
    DISPLAYCONFIG_ADVANCED_COLOR_MODE_WCG,          // Advanced color (FP16 scRGB composition), scene-referred color, display-referred luminance
    DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR,          // Advanced color (FP16 scRGB composition), scene-referred color, scene-referred luminance
} DISPLAYCONFIG_ADVANCED_COLOR_MODE;

typedef struct _DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2
{
    DISPLAYCONFIG_DEVICE_INFO_HEADER header;
    union
    {
        struct
        {
          UINT32 advancedColorSupported        :1;    // A type of advanced color is supported
          UINT32 advancedColorActive           :1;    // A type of advanced color is active (see currentColorMode for the specific advanced color mode)
          UINT32 reserved1                     :1;
          UINT32 advancedColorLimitedByPolicy  :1;    // System/OS policy is limiting advanced color options (see currentColorMode for the current mode)

          UINT32 highDynamicRangeSupported     :1;    // HDR is supported
          UINT32 highDynamicRangeUserEnabled   :1;    // HDR is enabled by the user (but may not be active)

          UINT32 wideColorSupported            :1;    // Wide color gamut is supported
          UINT32 wideColorUserEnabled          :1;    // Wide color gamut is enabled by the user (but may not be active)

          UINT32 reserved                      :24;
        } DUMMYSTRUCTNAME;

        UINT32 value;
    } DUMMYUNIONNAME;

    DISPLAYCONFIG_COLOR_ENCODING colorEncoding;
    UINT32 bitsPerColorChannel;

    DISPLAYCONFIG_ADVANCED_COLOR_MODE activeColorMode; // The active color mode for this monitor

} DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2;

typedef struct _DISPLAYCONFIG_SET_HDR_STATE
{
    DISPLAYCONFIG_DEVICE_INFO_HEADER header;
    union
    {
        struct
        {
          UINT32 enableHdr  :1;
          UINT32 reserved  :31;
        } DUMMYSTRUCTNAME;

        UINT32 value;
    }DUMMYUNIONNAME;
} DISPLAYCONFIG_SET_HDR_STATE;

typedef struct _DISPLAYCONFIG_SET_WCG_STATE
{
    DISPLAYCONFIG_DEVICE_INFO_HEADER header;
    union
    {
        struct
        {
          UINT32 enableWcg  :1;
          UINT32 reserved  :31;
        } DUMMYSTRUCTNAME;

        UINT32 value;
    }DUMMYUNIONNAME;
} DISPLAYCONFIG_SET_WCG_STATE;

#endif // (NTDDI_VERSION < NTDDI_WIN11_GA)

// WinRT stuff, used by SKIF_UtilInt_UpdateMonitors() to allow
// using WinRT calls without linking to them and breaking Win7/8 compatibility

struct WindowsFoundationPoint {
  FLOAT X;
  FLOAT Y;
};

// Windows.Graphics.Display.HdrMetadataFormat
// Header: Windows.Graphics.Display.h
enum class HdrMetadataFormat
{
    HdrMetadataFormat_Hdr10     = 0,
    HdrMetadataFormat_Hdr10Plus = 1,
};

// Windows.Graphics.Display.AdvancedColorKind
// Header: Windows.Graphics.Display.h
enum AdvancedColorKind {
    AdvancedColorKind_StandardDynamicRange = 0,
    AdvancedColorKind_WideColorGamut       = 1,
    AdvancedColorKind_HighDynamicRange     = 2,
};

// WinRT IInspectable
enum TrustLevel { TrustLevel_Base = 0, TrustLevel_Low = 1, TrustLevel_Medium = 2, TrustLevel_High = 3 }; // Dunno if this enum is correct; some AI hallucinated crap possibly
struct IInspectable : IUnknown
{
    virtual HRESULT STDMETHODCALLTYPE GetIids             (ULONG*, IID**, void**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetRuntimeClassName (HSTRING*)              = 0;
    virtual HRESULT STDMETHODCALLTYPE GetTrustLevel       (TrustLevel*)           = 0;
};

// ClassID: Windows.Graphics.Display.AdvancedColorInfo
// GUID: 8797dcfb-b229-4081-ae9a-2cc85e34ad6a
// Header: Windows.Graphics.Display.h
static const IID IID_IAdvancedColorInfo =
{ 0x8797DCFB, 0xB229, 0x4081, { 0xAE, 0x9A, 0x2C, 0xC8, 0x5E, 0x34, 0xAD, 0x6A } };
interface DECLSPEC_UUID ("8797dcfb-b229-4081-ae9a-2cc85e34ad6a") IAdvancedColorInfo;
struct IAdvancedColorInfo : IInspectable
{
  virtual HRESULT STDMETHODCALLTYPE CurrentAdvancedColorKind              (AdvancedColorKind*) = 0;
  virtual HRESULT STDMETHODCALLTYPE RedPrimary                            (WindowsFoundationPoint*) = 0;
  virtual HRESULT STDMETHODCALLTYPE GreenPrimary                          (WindowsFoundationPoint*) = 0;
  virtual HRESULT STDMETHODCALLTYPE BluePrimary                           (WindowsFoundationPoint*) = 0;
  virtual HRESULT STDMETHODCALLTYPE WhitePrimary                          (WindowsFoundationPoint*) = 0;
  virtual HRESULT STDMETHODCALLTYPE MaxLuminanceInNits                    (FLOAT*) = 0;
  virtual HRESULT STDMETHODCALLTYPE MinLuminanceInNits                    (FLOAT*) = 0;
  virtual HRESULT STDMETHODCALLTYPE MaxAverageFullFrameLuminanceInNits    (FLOAT*) = 0;
  virtual HRESULT STDMETHODCALLTYPE SdrWhiteLevelInNits                   (FLOAT*) = 0;
  virtual HRESULT STDMETHODCALLTYPE IsHdrMetadataFormatCurrentlySupported (HdrMetadataFormat, BOOLEAN*) = 0;
  virtual HRESULT STDMETHODCALLTYPE IsAdvancedColorKindAvailable          (AdvancedColorKind, BOOLEAN*) = 0;
};

// IDisplayInformation5
// ClassID: Windows.Graphics.Display.IDisplayInformation5
// GUID: 3a5442dc-2cde-4a8d-80d1-21dc5adcc1aa
// Header: Windows.Graphics.Display.h
static const IID IID_IDisplayInformation5 =
{ 0x3A5442DC, 0x2CDE, 0x4A8D, { 0x80, 0xD1, 0x21, 0xDC, 0x5A, 0xDC, 0xC1, 0xAA } };
interface DECLSPEC_UUID ("3a5442dc-2cde-4a8d-80d1-21dc5adcc1aa") IDisplayInformation5;
struct IDisplayInformation5 : IInspectable
{
    virtual HRESULT STDMETHODCALLTYPE GetAdvancedColorInfo         (IAdvancedColorInfo**) = 0;
    virtual HRESULT STDMETHODCALLTYPE __incomplete__AddAdvancedColorInfoChanged    (void) = 0;
    virtual HRESULT STDMETHODCALLTYPE __incomplete__RemoveAdvancedColorInfoChanged (void) = 0;
};

// The static interop interface used by GetForMonitor
// Header: Windows.Graphics.Display.Interop.h
static const IID IID_IDisplayInformationStaticsInterop =
{ 0x7449121C, 0x382B, 0x4705, { 0x8D, 0xA7, 0xA7, 0x95, 0xBA, 0x48, 0x20, 0x13 } };
interface DECLSPEC_UUID ("7449121C-382B-4705-8DA7-A795BA482013") IDisplayInformationStaticsInterop;
struct IDisplayInformationStaticsInterop : IInspectable
{
  virtual HRESULT STDMETHODCALLTYPE GetForWindow  (    HWND window,  REFIID riid, void** ppvObject) = 0; // IDisplayInformation5
  virtual HRESULT STDMETHODCALLTYPE GetForMonitor (HMONITOR monitor, REFIID riid, void** ppvObject) = 0; // IDisplayInformation5
};

// End stupid declarations

LONG
WINAPI
SKIF_Util_DisplayConfigSetDeviceInfo (DISPLAYCONFIG_DEVICE_INFO_HEADER * setPacket)
{
  using DisplayConfigSetDeviceInfo_pfn =
    LONG (WINAPI *)(DISPLAYCONFIG_DEVICE_INFO_HEADER* setPacket);

  static DisplayConfigSetDeviceInfo_pfn
    SKIF_DisplayConfigSetDeviceInfo =
        (DisplayConfigSetDeviceInfo_pfn)GetProcAddress (LoadLibraryEx (L"user32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32),
        "DisplayConfigSetDeviceInfo");

  if (SKIF_DisplayConfigSetDeviceInfo == nullptr)
    return ERROR_NOT_SUPPORTED;

  return SKIF_DisplayConfigSetDeviceInfo (setPacket);
}

LONG
WINAPI
SKIF_Util_DisplayConfigGetDeviceInfo (DISPLAYCONFIG_DEVICE_INFO_HEADER *getPacket)
{
  using DisplayConfigGetDeviceInfo_pfn =
    LONG (WINAPI *)(DISPLAYCONFIG_DEVICE_INFO_HEADER* getPacket);

  static DisplayConfigGetDeviceInfo_pfn
    SKIF_DisplayConfigGetDeviceInfo =
        (DisplayConfigGetDeviceInfo_pfn)GetProcAddress (LoadLibraryEx (L"user32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32),
        "DisplayConfigGetDeviceInfo");

  if (SKIF_DisplayConfigGetDeviceInfo == nullptr)
    return ERROR_NOT_SUPPORTED;

  return SKIF_DisplayConfigGetDeviceInfo (getPacket);
}

LONG
WINAPI
SKIF_Util_GetDisplayConfigBufferSizes (UINT32 flags, UINT32 *numPathArrayElements, UINT32 *numModeInfoArrayElements)
{
  using GetDisplayConfigBufferSizes_pfn =
    LONG (WINAPI *)(UINT32 flags, UINT32 *numPathArrayElements, UINT32 *numModeInfoArrayElements);

  static GetDisplayConfigBufferSizes_pfn
    SKIF_GetDisplayConfigBufferSizes =
        (GetDisplayConfigBufferSizes_pfn)GetProcAddress (LoadLibraryEx (L"user32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32),
        "GetDisplayConfigBufferSizes");

  if (SKIF_GetDisplayConfigBufferSizes == nullptr)
    return ERROR_NOT_SUPPORTED;

  return SKIF_GetDisplayConfigBufferSizes (flags, numPathArrayElements, numModeInfoArrayElements);
}

LONG
WINAPI
SKIF_Util_QueryDisplayConfig (UINT32 flags, UINT32 *numPathArrayElements, DISPLAYCONFIG_PATH_INFO *pathArray, UINT32 *numModeInfoArrayElements, DISPLAYCONFIG_MODE_INFO *modeInfoArray, DISPLAYCONFIG_TOPOLOGY_ID *currentTopologyId)
{
  using QueryDisplayConfig_pfn =
    LONG (WINAPI *)(UINT32 flags, UINT32* numPathArrayElements, DISPLAYCONFIG_PATH_INFO* pathArray, UINT32* numModeInfoArrayElements, DISPLAYCONFIG_MODE_INFO* modeInfoArray, DISPLAYCONFIG_TOPOLOGY_ID* currentTopologyId);

  static QueryDisplayConfig_pfn
    SKIF_QueryDisplayConfig =
        (QueryDisplayConfig_pfn)GetProcAddress (LoadLibraryEx (L"user32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32),
        "QueryDisplayConfig");

  if (SKIF_QueryDisplayConfig == nullptr)
    return ERROR_NOT_SUPPORTED;

  return SKIF_QueryDisplayConfig (flags, numPathArrayElements, pathArray, numModeInfoArrayElements, modeInfoArray, currentTopologyId);
}

// This actually updates the underlying vector
static void
SKIF_UtilInt_UpdateMonitors (void)
{
  SK_RunOnce (PLOG_INFO << "SKIF_UtilInt_UpdateMonitors (...), First Call");

  if (! g_WantUpdateMonitors)
    return;

  g_WantUpdateMonitors = false;

  if (! SKIF_Util_IsWindows10v1709OrGreater ( ))
    return;

  // Remove any cached data
  g_Monitors.clear();

  std::vector<DISPLAYCONFIG_PATH_INFO> pathArray;
  std::vector<DISPLAYCONFIG_MODE_INFO> modeArray;
  DWORD result = ERROR_SUCCESS;

  do
  {
    // Determine how many path and mode structures to allocate
    UINT32 pathCount, modeCount;
    result = SKIF_Util_GetDisplayConfigBufferSizes (QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount);

    if (result != ERROR_SUCCESS)
    {
      PLOG_ERROR << "GetDisplayConfigBufferSizes failed: " << SKIF_Util_GetErrorAsWStr (result);
      return;
    }

    // Allocate the path and mode arrays
    pathArray.resize(pathCount);
    modeArray.resize(modeCount);

    // Get all active paths and their modes
    result = SKIF_Util_QueryDisplayConfig ( QDC_ONLY_ACTIVE_PATHS, &pathCount, pathArray.data(),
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
    return;
  }

  // Enumerate all monitors => (handle, device name)>
  std::vector<std::tuple<HMONITOR, std::wstring>> monitors;
  EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR hmon, HDC hdc, LPRECT rc, LPARAM lp)
  {
      UNREFERENCED_PARAMETER(hdc);
      UNREFERENCED_PARAMETER(rc);

      MONITORINFOEX mi = {};
      mi.cbSize = sizeof(MONITORINFOEX);
      GetMonitorInfo(hmon, &mi);
      auto monitors = (std::vector<std::tuple<HMONITOR, std::wstring>>*)lp;
      monitors->emplace_back( hmon, mi.szDevice );
      return TRUE;
  }, (LPARAM)&monitors);

  enum ReaderVersion { RV_Unknown, RV_Win32v1, RV_WinRT, RV_Win32v2, };
  ReaderVersion readerVersion = RV_Unknown;

  // WinRT objects for the Windows 10 1803+ reader below. Set up on first use and shared by every monitor,
  //   instead of loading combase.dll and activating the factory once per monitor
  HMODULE                            hCombase           = NULL;
  bool                               bComUninit         = false;
  bool                               bTriedStatics      = false;
  IDisplayInformationStaticsInterop* pDisplayStatics    = nullptr;

  auto _GetDisplayInformationStatics = [&](void) -> IDisplayInformationStaticsInterop*
  {
    if (bTriedStatics)
      return pDisplayStatics;

    bTriedStatics = true;

    // Dynamically interface with WinRT functions through combase.dll
    // Does not inhibit backwards compatible with Windows 7 and 8
    HRESULT hr = CoInitializeEx (nullptr, COINIT_APARTMENTTHREADED);
    bComUninit = SUCCEEDED (hr); // S_FALSE (already initialized) must also be balanced by CoUninitialize ( )

    hCombase = LoadLibraryEx (L"combase.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (hCombase != NULL)
    {
      const wchar_t* name = L"Windows.Graphics.Display.DisplayInformation";
      const UINT32   len  = (UINT32)wcslen (name);

      HSTRING        hClassName = nullptr;
      HSTRING_HEADER header;
      if (SUCCEEDED (SK_WindowsCreateStringReference (name, len, &header, &hClassName)) && hClassName != nullptr)
      {
        if (FAILED (SK_RoGetActivationFactory (hClassName, __uuidof (IDisplayInformationStaticsInterop), reinterpret_cast<void**>(&pDisplayStatics))))
          pDisplayStatics = nullptr;

        SK_WindowsDeleteString (hClassName);
      }
    }

    return pDisplayStatics;
  };

  // For each active path
  for (auto& path : pathArray)
  {
    ReaderVersion _rv = RV_Unknown;

    // Virtual Display Area
    UINT32 idx = (path.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE)
                ? path.sourceInfo.sourceModeInfoIdx
                : path.sourceInfo.modeInfoIdx;

    // The index can be invalid (DISPLAYCONFIG_PATH_MODE_IDX_INVALID) or not refer to a source mode
    if (idx >= modeArray.size ( ) || modeArray [idx].infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE)
      continue;

    DISPLAYCONFIG_SOURCE_MODE *pSourceMode =
                &modeArray [idx].sourceMode;

    RECT displayRect {
      pSourceMode->position.x, // Left
      pSourceMode->position.y, // Top
      pSourceMode->position.x, // Right
      pSourceMode->position.y  // Bottom
    };

    displayRect.right  += pSourceMode->width;
    displayRect.bottom += pSourceMode->height;

    // GDI Device Name
    DISPLAYCONFIG_SOURCE_DEVICE_NAME
      sourceName                  = {};
      sourceName.header.adapterId = path.targetInfo.adapterId;
      sourceName.header.id        = path.sourceInfo.id;
      sourceName.header.type      = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
      sourceName.header.size      =  sizeof (DISPLAYCONFIG_SOURCE_DEVICE_NAME);

    if (ERROR_SUCCESS != SKIF_Util_DisplayConfigGetDeviceInfo ((DISPLAYCONFIG_DEVICE_INFO_HEADER*)&sourceName))
        continue;

    // Find the monitor handle with the same device name
    auto tup_mon = std::find_if (monitors.begin(), monitors.end(), [&sourceName](std::tuple<HMONITOR, std::wstring> t)
    {
      return ! std::get<1>(t).compare (sourceName.viewGdiDeviceName);
    });

    // No match (e.g. a display was connected or removed in between, or GetMonitorInfo ( ) failed)
    if (tup_mon == monitors.end())
      continue;

    SKIF_Util_Monitor_s
      monitor { .handle = std::get<0>(*tup_mon), .display_rect = displayRect, .gdi_devicename = std::get<1>(*tup_mon) };

    // DISPLAYCONFIG_PATH_TARGET_INFO
    monitor.path_targetInfo.id        = path.targetInfo.id;
    monitor.path_targetInfo.adapterId = path.targetInfo.adapterId;

    // Friendly name of the display (the VidPN target)
    DISPLAYCONFIG_TARGET_DEVICE_NAME
      targetName                  = {};
      targetName.header.adapterId = path.targetInfo.adapterId;
      targetName.header.id        = path.targetInfo.id;
      targetName.header.type      = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
      targetName.header.size      =  sizeof (DISPLAYCONFIG_TARGET_DEVICE_NAME);

    if (ERROR_SUCCESS == SKIF_Util_DisplayConfigGetDeviceInfo ((DISPLAYCONFIG_DEVICE_INFO_HEADER*)&targetName))
      monitor.friendly_name = targetName.monitorFriendlyDeviceName;

    // Displays without a name in their EDID (e.g. the ones of laptops)
    if (monitor.friendly_name.empty ( ))
      monitor.friendly_name = (path.targetInfo.outputTechnology == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INTERNAL ||
                               path.targetInfo.outputTechnology == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_LVDS     ||
                               path.targetInfo.outputTechnology == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EMBEDDED)
                            ? L"Internal Display"
                            : L"Unknown";

    // Windows 11 24H2+ (Build 26100) or newer
    if (SKIF_Util_IsWindows11v24H2orGreater ( ))
    {
      DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2
        getDisplayHDR                   = { };
        getDisplayHDR.header.adapterId  = path.targetInfo.adapterId;
        getDisplayHDR.header.id         = path.targetInfo.id;
        getDisplayHDR.header.type       = DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2;
        getDisplayHDR.header.size       = sizeof (getDisplayHDR);

      if (ERROR_SUCCESS == SKIF_Util_DisplayConfigGetDeviceInfo (&getDisplayHDR.header))
      {
        _rv = RV_Win32v2;

        monitor.hdr.supported = getDisplayHDR.highDynamicRangeSupported &&
                             (! getDisplayHDR.advancedColorLimitedByPolicy);

        monitor.hdr.active    = getDisplayHDR.advancedColorActive         &&
                                getDisplayHDR.highDynamicRangeUserEnabled &&
                                getDisplayHDR.activeColorMode == DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
        monitor.wcg.supported = getDisplayHDR.wideColorSupported;
        monitor.wcg.active    = getDisplayHDR.activeColorMode == DISPLAYCONFIG_ADVANCED_COLOR_MODE_WCG;
      }

      if (monitor.hdr.supported)
      {
        DISPLAYCONFIG_SDR_WHITE_LEVEL
          getSDRWhiteLevel                  = { };
          getSDRWhiteLevel.header.adapterId = path.targetInfo.adapterId;
          getSDRWhiteLevel.header.id        = path.targetInfo.id;
          getSDRWhiteLevel.header.type      = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
          getSDRWhiteLevel.header.size      =         sizeof (DISPLAYCONFIG_SDR_WHITE_LEVEL);

        if (ERROR_SUCCESS == SKIF_Util_DisplayConfigGetDeviceInfo (&getSDRWhiteLevel.header))
        {
          // SDRWhiteLevel represents a multiplier for standard SDR white
          // peak value i.e. 80 nits represented as fixed point.
          // To get value in nits use the following conversion
          // SDRWhiteLevel in nits = (SDRWhiteLevel / 1000) * 80
          if (getSDRWhiteLevel.SDRWhiteLevel)
            monitor.sdr_whitelevel = (static_cast<float> (getSDRWhiteLevel.SDRWhiteLevel) / 1000.0f) * 80.0f;
        }
      }
    }

    // Windows 10 1803+ (Build 17134) or newer
    if (_rv == RV_Unknown && SKIF_Util_IsWindows10v1803OrGreater ( ))
    {
      if (IDisplayInformationStaticsInterop* pStatics = _GetDisplayInformationStatics ( ))
      {
        IDisplayInformation5* pDisp = nullptr;
        if (SUCCEEDED (pStatics->GetForMonitor (monitor.handle, IID_IDisplayInformation5, reinterpret_cast<void**>(&pDisp))) && pDisp != nullptr)
        {
          IAdvancedColorInfo* pAc = nullptr;
          if (SUCCEEDED (pDisp->GetAdvancedColorInfo (&pAc)) && pAc != nullptr)
          {
            _rv = RV_WinRT;

            BOOLEAN available = FALSE;

            if (SUCCEEDED (pAc->IsAdvancedColorKindAvailable (AdvancedColorKind_HighDynamicRange, &available)))
              monitor.hdr.supported = (available != FALSE);

            if (SUCCEEDED (pAc->IsAdvancedColorKindAvailable (AdvancedColorKind_WideColorGamut,   &available)))
              monitor.wcg.supported = (available != FALSE);

            AdvancedColorKind cur = AdvancedColorKind_StandardDynamicRange;
            if (SUCCEEDED (pAc->CurrentAdvancedColorKind (&cur)))
            {
              monitor.hdr.active = (monitor.hdr.supported && cur == AdvancedColorKind_HighDynamicRange);
              monitor.wcg.active = (monitor.wcg.supported && cur == AdvancedColorKind_WideColorGamut);
            }

            pAc->SdrWhiteLevelInNits (&monitor.sdr_whitelevel);

            pAc->Release();
          }
          pDisp->Release();
        }
      }
    }

    // Windows 10 1709+ (Build 16299) fallback
    if (_rv == RV_Unknown && SKIF_Util_IsWindows10v1709OrGreater ( ))
    {
      DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO
        getDisplayHDR                   = { };
        getDisplayHDR.header.adapterId  = path.targetInfo.adapterId;
        getDisplayHDR.header.id         = path.targetInfo.id;
        getDisplayHDR.header.type       = DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO;
        getDisplayHDR.header.size       = sizeof (getDisplayHDR);

      if (ERROR_SUCCESS == SKIF_Util_DisplayConfigGetDeviceInfo (&getDisplayHDR.header))
      {
        _rv = RV_Win32v1;

        // Technically incomplete since this also returns true
        //   for WCG capable SDR displays!
        if (getDisplayHDR.advancedColorSupported)
          monitor.hdr.supported = true;

        if (getDisplayHDR.advancedColorEnabled)
          monitor.hdr.active    = true;
      }

      if (monitor.hdr.supported)
      {
        DISPLAYCONFIG_SDR_WHITE_LEVEL
          getSDRWhiteLevel                  = { };
          getSDRWhiteLevel.header.adapterId = path.targetInfo.adapterId;
          getSDRWhiteLevel.header.id        = path.targetInfo.id;
          getSDRWhiteLevel.header.type      = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
          getSDRWhiteLevel.header.size      =         sizeof (DISPLAYCONFIG_SDR_WHITE_LEVEL);

        if (ERROR_SUCCESS == SKIF_Util_DisplayConfigGetDeviceInfo (&getSDRWhiteLevel.header))
        {
          // SDRWhiteLevel represents a multiplier for standard SDR white
          // peak value i.e. 80 nits represented as fixed point.
          // To get value in nits use the following conversion
          // SDRWhiteLevel in nits = (SDRWhiteLevel / 1000) * 80
          if (getSDRWhiteLevel.SDRWhiteLevel)
            monitor.sdr_whitelevel = (static_cast<float> (getSDRWhiteLevel.SDRWhiteLevel) / 1000.0f) * 80.0f;
        }
      }
    }

    readerVersion = std::max (readerVersion, _rv);
    g_Monitors.push_back (monitor);
  }

  // Release the shared WinRT objects (if they were used)
  if (pDisplayStatics != nullptr)
    pDisplayStatics->Release ();

  if (hCombase != NULL)
    FreeLibrary (hCombase);

  if (bComUninit)
    CoUninitialize ( );

  PLOG_DEBUG_IF(readerVersion == RV_Win32v2) << "HDR and WCG metadata was read using DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2.";
  PLOG_DEBUG_IF(readerVersion == RV_Win32v1) << "HDR and WCG metadata was read using DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO.";
  PLOG_DEBUG_IF(readerVersion == RV_WinRT)   << "HDR and WCG metadata was read using WinRT.";

  if (! g_Monitors.empty())
  {
    std::wstring
      logEntry = L"Detected display capabilities:";
    for (auto& monitor : g_Monitors)
      logEntry += L"\n+------------------+-------------------------------------+"
                  L"\n| Display          | " + std::   wstring (monitor.friendly_name)  +
                  L"\n| > GDI Name       | " + std::   wstring (monitor.gdi_devicename) +
                  L"\n| > HDR Support    | " + std::to_wstring (monitor.hdr.supported)  +
                  L"\n| > HDR Active     | " + std::to_wstring (monitor.hdr.active)     +
                  L"\n| > WCG Support    | " + std::to_wstring (monitor.wcg.supported)  +
                  L"\n| > WCG Active     | " + std::to_wstring (monitor.wcg.active)     + 
                  L"\n| > SDR Whitepoint | " + std::to_wstring (monitor.sdr_whitelevel);
      logEntry += L"\n+------------------+-------------------------------------+";
    PLOG_INFO << logEntry;
  }
}

// Return true if one of the connected displays supports HDR
bool
SKIF_Util_IsHDRSupported (HMONITOR hMonitor)
{
  if (! SKIF_Util_IsWindows10v1709OrGreater ( ))
    return false;

  SKIF_UtilInt_UpdateMonitors ( );

  for (auto& monitor : g_Monitors)
  {
    if (hMonitor == NULL && monitor.hdr.supported)
      return true;

    else if (hMonitor != NULL && hMonitor == monitor.handle )
      return monitor.hdr.supported;
  }

  return false;
}

// Return true if one of the connected displays has an active HDR mode
bool
SKIF_Util_IsHDRActive (HMONITOR hMonitor)
{
  if (! SKIF_Util_IsWindows10v1709OrGreater ( ))
    return false;

  SKIF_UtilInt_UpdateMonitors ( );

  for (auto& monitor : g_Monitors)
  {
    if (hMonitor == NULL && monitor.hdr.active)
      return true;

    else if (hMonitor != NULL && hMonitor == monitor.handle )
      return monitor.hdr.active;
  }

  return false;
}

// Get the SDR white level for a display
// Parts of this is CC BY-SA 4.0, https://stackoverflow.com/a/74605112
float
SKIF_Util_GetSDRWhiteLevel (HMONITOR hMonitor)
{
  SKIF_UtilInt_UpdateMonitors ( );

  for (auto& monitor : g_Monitors)
  {
    if (monitor.handle == hMonitor)
      return monitor.sdr_whitelevel;
  }

  // Only request one refresh per unknown monitor (until the next WM_DISPLAYCHANGE), as the full query
  //   would otherwise run again every time a monitor that is not in the list is asked about
  if (hMonitor != g_MissingMonitor)
  {
    g_MissingMonitor     = hMonitor;
    g_WantUpdateMonitors = true;
  }

  return 80.0f;
}

// Toggles the HDR state of the display the cursor is currently on
bool
SKIF_Util_EnableHDROutput (void)
{
  if (! SKIF_Util_IsWindows10v1709OrGreater ( ))
    return false;

  POINT mousePosition;

  // Retrieve the monitor the mouse cursor is currently located on
  // Use GetPhysicalCursorPos() instead of GetCursorPos() to ensure
  //   we do not get virtualized coordinates.
  if (GetPhysicalCursorPos (&mousePosition))
  {
    DWORD result = ERROR_SUCCESS;

    SKIF_UtilInt_UpdateMonitors ( );

    for (auto& monitor : g_Monitors)
    {
      if (! PtInRect (&monitor.display_rect, mousePosition))
        continue;

      if (! monitor.hdr.supported)
      {
        PLOG_WARNING << "HDR display output is not supported on the current display";
        return false;
      }

      // 24H2+ could also technically use DISPLAYCONFIG_SET_HDR_STATE
      DISPLAYCONFIG_SET_ADVANCED_COLOR_STATE
        setHDRState                     = { };
        setHDRState.enableAdvancedColor = ! monitor.hdr.active;
        setHDRState.header.adapterId    = monitor.path_targetInfo.adapterId;
        setHDRState.header.id           = monitor.path_targetInfo.id;
        setHDRState.header.type         = DISPLAYCONFIG_DEVICE_INFO_SET_ADVANCED_COLOR_STATE;
        setHDRState.header.size         =     sizeof (DISPLAYCONFIG_SET_ADVANCED_COLOR_STATE);

      result = SKIF_Util_DisplayConfigSetDeviceInfo ((DISPLAYCONFIG_DEVICE_INFO_HEADER*)&setHDRState);

      if (ERROR_SUCCESS != result)
      {
        PLOG_ERROR << "DisplayConfigSetDeviceInfo failed: " << SKIF_Util_GetErrorAsWStr (result);
        break;
      }

      PLOG_INFO << "Toggled HDR HDR display output on the current display to " << (! monitor.hdr.active);
      return true;
    }
  }

  return false;
}

void
SKIF_Util_UpdateMonitors (void)
{
  g_WantUpdateMonitors = true;
  g_MissingMonitor     = NULL; // The display configuration changed, so allow a new lookup for any monitor
}


// Global hotkeys

// Register a hotkey for toggling HDR on a per-display basis (WinKey + Ctrl + Shift + H)
bool
SKIF_Util_RegisterHotKeyHDRToggle (const SK_Keybind* binding)
{
  if (bHotKeyHDR)
    SKIF_Util_UnregisterHotKeyHDRToggle ( );

  if (binding->vKey == 0)
    return false;

  if (! SKIF_Util_IsWindows10v1709OrGreater ( ))
  {
    PLOG_INFO << "OS does not support HDR display output.";
    return false;
  }

  if (! SKIF_Util_IsHDRSupported (NULL))
  {
    PLOG_INFO << "No HDR capable display detected on the system.";
    return false;
  }

  /*
  * Re. MOD_WIN: Either WINDOWS key was held down. These keys are labeled with the Windows logo.
  *              Keyboard shortcuts that involve the WINDOWS key are reserved for use by the operating system.
  */

  UINT
    fsModifiers  = MOD_NOREPEAT;

  if (binding->ctrl)
    fsModifiers |= MOD_CONTROL;

  if (binding->super)
    fsModifiers |= MOD_WIN;

  if (binding->shift)
    fsModifiers |= MOD_SHIFT;

  if (binding->alt)
    fsModifiers |= MOD_ALT;

  if (RegisterHotKey (SKIF_Notify_hWnd, SKIF_HotKey_HDR, fsModifiers, binding->vKey))
  {
    bHotKeyHDR = true;
    PLOG_INFO << "Successfully registered hotkey (" << binding->human_readable_utf8 << ") for toggling HDR for individual displays.";
  }
  else
    PLOG_ERROR << "Failed to register hotkey for toggling HDR: " << SKIF_Util_GetErrorAsWStr ( );

  return bHotKeyHDR;
}

// Unregisters a hotkey for toggling HDR on a per-display basis (WinKey + Ctrl + Shift + H)
bool
SKIF_Util_UnregisterHotKeyHDRToggle (void)
{
  if (! bHotKeyHDR)
    return true;

  if (UnregisterHotKey (SKIF_Notify_hWnd, SKIF_HotKey_HDR))
  {
    bHotKeyHDR = false;
    PLOG_INFO << "Removed the HDR toggling hotkey.";
  }

  return ! bHotKeyHDR;
}

// Get the registration state of the hotkey for toggling HDR on a per-display basis (WinKey + Ctrl + Shift + H)
bool
SKIF_Util_GetHotKeyStateHDRToggle (void)
{
  return bHotKeyHDR;
}

// Register a hotkey for starting the service with auto-stop (WinKey + Shift + Insert)
bool
SKIF_Util_RegisterHotKeySVCTemp (const SK_Keybind* binding)
{
  if (bHotKeySVC)
    SKIF_Util_UnregisterHotKeySVCTemp ( );

  if (binding->vKey == 0)
    return false;

  /*
  * Re. MOD_WIN: Either WINDOWS key was held down. These keys are labeled with the Windows logo.
  *              Keyboard shortcuts that involve the WINDOWS key are reserved for use by the operating system.
  */

  UINT
    fsModifiers  = MOD_NOREPEAT;

  if (binding->ctrl)
    fsModifiers |= MOD_CONTROL;

  if (binding->super)
    fsModifiers |= MOD_WIN;

  if (binding->shift)
    fsModifiers |= MOD_SHIFT;

  if (binding->alt)
    fsModifiers |= MOD_ALT;

  if (RegisterHotKey (SKIF_Notify_hWnd, SKIF_HotKey_SVC, fsModifiers, binding->vKey))
  {
    bHotKeySVC = true;
    PLOG_INFO << "Successfully registered hotkey (" << binding->human_readable_utf8 << ") for starting the service with auto-stop.";
  }
  else
    PLOG_ERROR << "Failed to register hotkey for starting the service with auto-stop: " << SKIF_Util_GetErrorAsWStr ( );

  return bHotKeySVC;
}

// Unregisters a hotkey for starting the service with auto-stop (WinKey + Shift + Insert)
bool
SKIF_Util_UnregisterHotKeySVCTemp (void)
{
  if (! bHotKeySVC)
    return true;

  if (UnregisterHotKey (SKIF_Notify_hWnd, SKIF_HotKey_SVC))
  {
    bHotKeySVC = false;
    PLOG_INFO << "Removed the hotkey for starting the service with auto-stop.";
  }

  return ! bHotKeySVC;
}

// Get the registration state of the hotkey for starting the service with auto-stop (WinKey + Shift + Insert)
bool
SKIF_Util_GetHotKeyStateSVCTemp (void)
{
  return bHotKeySVC;
}


// Web

// Performs the request described by get, and saves the response to get->wszLocalPath and/or response_body.
//   status_code (optional) receives the HTTP status code; it is left untouched if no response was received.
//
// Takes ownership of get and deletes it before returning, so it must be heap-allocated (new) and must not be used
//   by the caller afterwards; never pass an object on the stack (e.g. one returned by SKIF_Util_CrackWebUrl).
//     This dates back to the function being a thread entry point (hence DWORD WINAPI), where the thread had to
//       own its request. Internal to this file, as SKIF_Util_GetWebResource ( ) is the only caller and handles that.
static
DWORD
WINAPI
SKIF_Util_GetWebUri (skif_get_web_uri_t* get, std::string* response_body, DWORD* status_code)
{
  static SKIF_RegistrySettings& _registry = SKIF_RegistrySettings::GetInstance ( );

  ULONG     ulTimeout        = 5000UL;
  PCWSTR rgpszAcceptTypes [] = { L"*/*", nullptr };
  HINTERNET hInetHTTPGetReq  = nullptr,
            hInetHost        = nullptr,
            hInetRoot        = nullptr;

  // Cleanup resources
  auto CLEANUP = [&](bool success = false) ->
  DWORD
  {
    if (! success)
      PLOG_ERROR << L"WinInet Failure: " << SKIF_Util_GetErrorAsWStr (GetLastError ( ), GetModuleHandle (L"wininet.dll"));

    if (hInetHTTPGetReq != nullptr) InternetCloseHandle (hInetHTTPGetReq);
    if (hInetHost       != nullptr) InternetCloseHandle (hInetHost);
    if (hInetRoot       != nullptr) InternetCloseHandle (hInetRoot);

    skif_get_web_uri_t* to_delete = nullptr;
    std::swap   (get,   to_delete);
    delete              to_delete;

    return 0;
  };

  PLOG_VERBOSE                                     << "Method: " << std::wstring(get->method);
  PLOG_VERBOSE                                     << "Target: " << ((get->https) ? "https://" : "http://") << get->wszHostName << get->wszHostPath;
  PLOG_VERBOSE_IF(  get->wszExtraInfo[0] != L'\0') << " Query: " << get->wszExtraInfo;
  PLOG_VERBOSE                                     << "   U-A: " << get->user_agent;
  PLOG_VERBOSE_IF(! get->header.empty())           << "Header: " << get->header;
  PLOG_VERBOSE_IF(! get->body.empty())             << "  Body: " << get->body;

  // Use the proxy configured in Windows unless disabled in the settings. Automatic proxy detection (WPAD) and
  //   setup scripts (PAC) are skipped, as they can stall the first request on networks where nothing answers them.
  hInetRoot =
    InternetOpen (
      get->user_agent.c_str(),
        (_registry.bUseSystemProxy) ? INTERNET_OPEN_TYPE_PRECONFIG_WITH_NO_AUTOPROXY
                                    : INTERNET_OPEN_TYPE_DIRECT,
          nullptr, nullptr,
            0x00 );

  if (hInetRoot == nullptr)
    return CLEANUP ( );

  DWORD_PTR dwInetCtx = 0;

  hInetHost =
    InternetConnect ( hInetRoot,
                        get->wszHostName,
                          (get->https) ? INTERNET_DEFAULT_HTTPS_PORT : INTERNET_DEFAULT_HTTP_PORT,
                            nullptr, nullptr,
                              INTERNET_SERVICE_HTTP,
                                0x00,
                                  (DWORD_PTR)&dwInetCtx );

  if (hInetHost == nullptr)
    return CLEANUP ( );

  // Certificate validation must stay enabled (no INTERNET_FLAG_IGNORE_CERT_CN_INVALID / _DATE_INVALID), and HTTPS -> HTTP
  //   downgrades must be refused (no INTERNET_FLAG_IGNORE_REDIRECT_TO_HTTP), as this also downloads repository.json and
  //     the Special K installers, whose checksums would otherwise be as easy to spoof as the files themselves
  int flags = ((get->https) ? INTERNET_FLAG_SECURE : 0x0) |
              INTERNET_FLAG_IGNORE_REDIRECT_TO_HTTPS; // HTTP -> HTTPS upgrades are fine

  if (_registry.bLowBandwidthMode)
    flags  |= INTERNET_FLAG_RESYNCHRONIZE            | INTERNET_FLAG_CACHE_IF_NET_FAIL        | INTERNET_FLAG_CACHE_ASYNC;
  else
    flags  |= INTERNET_FLAG_RELOAD                   | INTERNET_FLAG_NO_CACHE_WRITE           | INTERNET_FLAG_PRAGMA_NOCACHE;

  std::wstring full_path = std::wstring (get->wszHostPath);
  if (get->wszExtraInfo[0] != L'\0')
    full_path += std::wstring (get->wszExtraInfo);

  hInetHTTPGetReq =
    HttpOpenRequest ( hInetHost,
                        get->method,
                          full_path.c_str(),
                            L"HTTP/1.1",
                              nullptr,
                                rgpszAcceptTypes,
                                  flags,
                                    (DWORD_PTR)&dwInetCtx );

  // Wait 5000 msecs for a dead connection, then give up
  //
  InternetSetOptionW ( hInetHTTPGetReq, INTERNET_OPTION_RECEIVE_TIMEOUT,
                         &ulTimeout,    sizeof (ULONG) );

  if (hInetHTTPGetReq == nullptr)
    return CLEANUP ( );

  if ( HttpSendRequestW ( hInetHTTPGetReq,
                            get->header.c_str(),
                              static_cast<DWORD>(get->header.length()),
                                (LPVOID)get->body.c_str(),
                                  static_cast<DWORD>(get->body.size()) ) )
  {
    DWORD dwStatusCode        = 0;
    DWORD dwStatusCode_Len    = sizeof (DWORD);

    DWORD dwContentLength     = 0;
    DWORD dwContentLength_Len = sizeof (DWORD);
    DWORD dwSizeAvailable;

    HttpQueryInfo ( hInetHTTPGetReq,
                     HTTP_QUERY_STATUS_CODE |
                     HTTP_QUERY_FLAG_NUMBER,
                       &dwStatusCode,
                         &dwStatusCode_Len,
                           nullptr );

    if (status_code != nullptr)
      *status_code = dwStatusCode;

    if (dwStatusCode == 200)
    {
      HttpQueryInfo ( hInetHTTPGetReq,
                        HTTP_QUERY_CONTENT_LENGTH |
                        HTTP_QUERY_FLAG_NUMBER,
                          &dwContentLength,
                            &dwContentLength_Len,
                              nullptr );

      // The response is streamed to a temporary file (moved into place once complete, so a failed or
      //   partial download never leaves a truncated file at the target path), and only buffered in
      //     memory when the caller asked for the response body
      const bool         bToFile     = (get->wszLocalPath[0] != L'\0');
      const std::wstring wsLocalPath =  get->wszLocalPath;
      const std::wstring wsTempPath  = wsLocalPath + L".tmp";

      FILE*              fOut        = nullptr;
      std::string        body;
      std::vector <char> http_chunk;
      ULONGLONG          ullReceived = 0;
      bool               bFailed     = false;

      if (bToFile)
      {
        _wfopen_s (&fOut, wsTempPath.c_str (), L"wb" );

        if (fOut == nullptr)
        {
          PLOG_ERROR << "Failed to create the temporary file: " << wsTempPath;
          return CLEANUP ( );
        }
      }

      while (true)
      {
        // Returns TRUE with 0 bytes available once the whole response has been read
        if (! InternetQueryDataAvailable (hInetHTTPGetReq, &dwSizeAvailable, 0x00, NULL))
        {
          // ERROR_NO_MORE_FILES also marks the end of the response (the Content-Length check below catches truncation)
          bFailed = (GetLastError ( ) != ERROR_NO_MORE_FILES);
          break;
        }

        if (dwSizeAvailable == 0)
          break;

        if (http_chunk.size () < dwSizeAvailable)
            http_chunk.resize   (dwSizeAvailable);

        DWORD dwSizeRead = 0;

        if (! InternetReadFile (hInetHTTPGetReq, http_chunk.data (), dwSizeAvailable, &dwSizeRead))
        {
          bFailed = true;
          break;
        }

        // Keep reading until 0 bytes are reported, as a short read is not the end of the response
        if (dwSizeRead == 0)
          break;

        ullReceived += dwSizeRead;

        if (response_body != nullptr)
          body.append (http_chunk.data (), dwSizeRead);

        if (fOut != nullptr && fwrite (http_chunk.data (), dwSizeRead, 1, fOut) != 1)
        {
          PLOG_ERROR << "Failed to write to the temporary file: " << wsTempPath;
          bFailed = true;
          break;
        }
      }

      if (fOut != nullptr)
      {
        bFailed = (fflush (fOut) != 0) || bFailed;
        bFailed = (fclose (fOut) != 0) || bFailed;
      }

      // Never hand out (or leave on disk) a truncated response
      if (! bFailed && dwContentLength > 0 && ullReceived != dwContentLength)
      {
        PLOG_ERROR << "The response was incomplete! Received " << ullReceived << " of " << dwContentLength << " bytes.";
        bFailed = true;
      }

      if (! bFailed && bToFile && ! MoveFileExW (wsTempPath.c_str (), wsLocalPath.c_str (), MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED))
      {
        PLOG_ERROR << "Failed to move the downloaded file into place: " << wsLocalPath;
        bFailed = true;
      }

      if (bFailed)
      {
        if (bToFile)
          DeleteFileW (wsTempPath.c_str ());

        return CLEANUP ( );
      }

      if (response_body != nullptr)
        *response_body = std::move (body);

      CLEANUP (true);
      return 1;
    }

    else { // dwStatusCode != 200
      PLOG_WARNING << "HttpSendRequestW failed -> HTTP Status Code: " << dwStatusCode;
    }
  }

  return CLEANUP ( );
}

DWORD
SKIF_Util_GetWebResource (std::wstring url, std::wstring_view file_path, std::wstring method, std::wstring header, std::string body, std::wstring user_agent, std::string* response_body, DWORD* status_code)
{
  if (status_code != nullptr)
    *status_code = 0; // No response (yet)

  skif_get_web_uri_t* fallback = nullptr;
  skif_get_web_uri_t* get =
    new skif_get_web_uri_t { };

  URL_COMPONENTSW urlcomps = { };

  urlcomps.dwStructSize      = sizeof (URL_COMPONENTSW);

  urlcomps.lpszHostName      = get->wszHostName;
  urlcomps.dwHostNameLength  = INTERNET_MAX_HOST_NAME_LENGTH;

  urlcomps.lpszUrlPath       = get->wszHostPath;
  urlcomps.dwUrlPathLength   = INTERNET_MAX_PATH_LENGTH;

  urlcomps.lpszExtraInfo     = get->wszExtraInfo;
  urlcomps.dwExtraInfoLength = INTERNET_MAX_PATH_LENGTH;

  if (! method.empty())
    get->method = method.c_str();

  if (! user_agent.empty())
    get->user_agent = user_agent;

  if (! body.empty())
    get->body = body;

  if (! header.empty())
    get->header = header.c_str();

  DWORD dwRet = 0;

  if (InternetCrackUrl (url.c_str(), static_cast <DWORD> (url.length ()), 0x00, &urlcomps))
  {
    // A wstring_view is not guaranteed to be null-terminated, and a longer path would be silently truncated (saving to the wrong file)
    if (file_path.length () > MAX_PATH)
    {
      PLOG_ERROR << "The target path is too long: " << std::wstring (file_path);

      // Delete get manually on failure (fallback has not been allocated yet)
      skif_get_web_uri_t* to_delete = nullptr;
      std::swap   (get,   to_delete);
      delete              to_delete;

      return 0;
    }

    wcsncpy_s (get->wszLocalPath, _countof (get->wszLocalPath), file_path.data (), file_path.length ());
    get->https = (urlcomps.nScheme == INTERNET_SCHEME_HTTPS);

    // Set up the fallback
    if (_wcsicmp (get->wszHostName, L"sk-data.special-k.info") == 0)
    {
      fallback = new skif_get_web_uri_t { };
      fallback->https = get->https;

      wcsncpy (fallback->wszHostName,  L"sk-data.nyc3.digitaloceanspaces.com", INTERNET_MAX_HOST_NAME_LENGTH);
      wcsncpy (fallback->wszHostPath,  get->wszHostPath,  INTERNET_MAX_PATH_LENGTH);
      wcsncpy (fallback->wszExtraInfo, get->wszExtraInfo, INTERNET_MAX_PATH_LENGTH);
      wcsncpy (fallback->wszLocalPath, get->wszLocalPath, MAX_PATH);

      if (! method.empty())
        fallback->method = method.c_str();

      if (! user_agent.empty())
        fallback->user_agent = user_agent;

      if (! body.empty())
        fallback->body = body;

      if (! header.empty())
        fallback->header = header.c_str();
    }

    dwRet = SKIF_Util_GetWebUri (get, response_body, status_code); // This deletes the get variable

    if (fallback)
    {
      if (! dwRet)
      {
        PLOG_WARNING << "Failed to retrieve resource from subdomain endpoint (sk-data.special-k.info), retrying with CDN endpoint (sk-data.nyc3.digitaloceanspaces.com) (Cloudflare bypass)...";
        dwRet = SKIF_Util_GetWebUri (fallback, response_body, status_code); // This deletes the fallback variable
      }

      // Delete fallback manually if the first request was successful
      else {
        skif_get_web_uri_t*  to_delete = nullptr;
        std::swap (fallback, to_delete);
        delete               to_delete;
      }
    }
  }

  else {
    PLOG_ERROR << "Failed to cracks a URL into its component parts!";
    PLOG_VERBOSE_IF(! method.empty()) << "Method: " << method;
    PLOG_VERBOSE_IF(!    url.empty()) << "Target: " << url;
    PLOG_VERBOSE_IF(! header.empty()) << "Header: " << header;
    PLOG_VERBOSE_IF(!   body.empty()) << "  Body: " << body;

    // Delete get manually on failure
    skif_get_web_uri_t* to_delete = nullptr;
    std::swap   (get,   to_delete);
    delete              to_delete;
  }

  return dwRet;
}

skif_get_web_uri_t
SKIF_Util_CrackWebUrl (const std::wstring url)
{
  skif_get_web_uri_t cracked = { };
  URL_COMPONENTSW urlcomps   = { };

  urlcomps.dwStructSize      = sizeof (URL_COMPONENTSW);

  urlcomps.lpszHostName      = cracked.wszHostName;
  urlcomps.dwHostNameLength  = INTERNET_MAX_HOST_NAME_LENGTH;

  urlcomps.lpszUrlPath       = cracked.wszHostPath;
  urlcomps.dwUrlPathLength   = INTERNET_MAX_PATH_LENGTH;

  urlcomps.lpszExtraInfo     = cracked.wszExtraInfo;
  urlcomps.dwExtraInfoLength = INTERNET_MAX_PATH_LENGTH;

  if (! InternetCrackUrl (url.c_str(), static_cast <DWORD> (url.length ()), 0x00, &urlcomps))
    PLOG_ERROR << "Failed to cracks a URL into its component parts! URL: " << url;

#ifdef _DEBUG
  else {
    PLOG_VERBOSE << "Cracked URL:\n"
                 << "wszHostName : " << std::wstring (cracked.wszHostName) << "\n"
                 << "wszHostPath : " << std::wstring (cracked.wszHostPath) << "\n"
                 << "wszExtraInfo: " << std::wstring (cracked.wszExtraInfo);
  }
#endif

  return cracked;
}

std::string
SKIF_Util_URLEncode (const std::string & url)
{
  std::ostringstream out;
  out << std::uppercase << std::hex;

  for (unsigned char c : url)
  {
    if (std::isalnum(c) ||
        c == '-' || c == '_' ||
        c == '.' || c == '~')
    {
      out << c;
    }
    else
    {
      out << '%'
          << std::setw(2)
          << std::setfill('0')
          << static_cast<int>(c);
    }
  }

  return out.str();
}

std::wstring
SKIF_Util_URLEncode (const std::wstring & url)
{
  // Percent-encoding works on bytes, so encode the UTF-8 representation
  //   (encoding the UTF-16 code units directly turned e.g. U+3042 into the invalid "%3042")
  return SK_UTF8ToWideChar (SKIF_Util_URLEncode (SK_WideCharToUTF8 (url)));
}


// Directory Watch

// Adds a handle to the wait lists of the main loop (MsgWaitForMultipleObjects), which accepts at most
//   SKIF_MaxWatchHandles (63) handles. A tab that is already full is skipped, as going over the limit
//     would make every wait fail (WAIT_FAILED) and the main loop spin instead of sleeping.
bool
SKIF_Util_AddWatchHandle (HANDLE handle, UITab waitTab)
{
  if (handle == NULL || handle == INVALID_HANDLE_VALUE || waitTab == UITab_None)
    return false;

  bool added = true;

  auto _Add = [handle, &added](std::vector<HANDLE>& vWatchHandle, int tab)
  {
    // Already waited on for this tab
    if (std::find (vWatchHandle.begin (), vWatchHandle.end (), handle) != vWatchHandle.end ())
      return;

    if (vWatchHandle.size () >= SKIF_MaxWatchHandles)
    {
      PLOG_WARNING << "The wait list of tab " << tab << " is full (" << SKIF_MaxWatchHandles << " handles); "
                   << "the new watch will only be noticed when the app wakes up for other reasons!";
      added = false;
      return;
    }

    vWatchHandle.push_back (handle);
  };

  if (waitTab == UITab_ALL)
  {
    for (int tab = 0; tab < UITab_ALL; ++tab)
      _Add (vWatchHandles[tab], tab);
  }
  else
    _Add (vWatchHandles[waitTab], waitTab);

  return added;
}

// Removes a handle from the wait lists of the main loop (MsgWaitForMultipleObjects). Must be done before the handle
//   is closed, or the main loop would wait on a closed (or reused) handle and return WAIT_FAILED straight away
void
SKIF_Util_RemoveWatchHandle (HANDLE handle, UITab waitTab)
{
  if (handle == NULL || handle == INVALID_HANDLE_VALUE)
    return;

  auto _Remove = [handle](std::vector<HANDLE>& vWatchHandle)
  {
    vWatchHandle.erase (std::remove (vWatchHandle.begin (), vWatchHandle.end (), handle), vWatchHandle.end ());
  };

  if (waitTab == UITab_ALL)
  {
    for (auto& vWatchHandle : vWatchHandles)
      _Remove (vWatchHandle);
  }
  else if (waitTab != UITab_None)
    _Remove (vWatchHandles[waitTab]);
}

// Network paths

// Bumped whenever network paths that could not be reached should be tried again (see SKIF_Util_RetryNetworkPaths)
static std::atomic <unsigned int> SKIF_NetworkRetryGeneration { 1 };

// Servers that could not be reached: "S:" (a mapped drive) or "\\server" (lowercase), with the retry generation as of
//   the access that failed
static std::mutex                                     SKIF_NetworkServersMutex;
static std::unordered_map <std::wstring, unsigned int> SKIF_UnreachableNetworkServers;

void
SKIF_Util_RetryNetworkPaths (void)
{
  SKIF_NetworkRetryGeneration.fetch_add (1);
}

unsigned int
SKIF_Util_GetNetworkRetryGeneration (void)
{
  return SKIF_NetworkRetryGeneration.load ( );
}

bool
SKIF_Util_IsNetworkError (DWORD error)
{
  switch (error)
  {
    case ERROR_REM_NOT_LIST:         // 51
    case ERROR_BAD_NETPATH:          // 53
    case ERROR_NETWORK_BUSY:         // 54
    case ERROR_DEV_NOT_EXIST:        // 55
    case ERROR_UNEXP_NET_ERR:        // 59
    case ERROR_NETNAME_DELETED:      // 64
    case ERROR_BAD_NET_NAME:         // 67
    case ERROR_SEM_TIMEOUT:          // 121
    case ERROR_CONNECTION_UNAVAIL:   // 1201
    case ERROR_NO_NET_OR_BAD_PATH:   // 1203
    case ERROR_NO_NETWORK:           // 1222
    case ERROR_CONNECTION_REFUSED:   // 1225
    case ERROR_NETWORK_UNREACHABLE:  // 1231
    case ERROR_HOST_UNREACHABLE:     // 1232
    case ERROR_PROTOCOL_UNREACHABLE: // 1233
    case ERROR_PORT_UNREACHABLE:     // 1234
    case ERROR_HOST_DOWN:            // 1256
    case ERROR_NOT_CONNECTED:        // 2250
      return true;
  }

  return false;
}

// The server of a network path: "S:" for a mapped drive, "\\server" for a UNC path; empty for a local path.
//   GetDriveType ( ) does not contact the server, so this is fast (also for a disconnected drive).
static std::wstring
SKIF_UtilInt_GetNetworkServer (std::wstring_view path)
{
  // \\server\share, \\?\UNC\server\share, \??\UNC\server\share: the server's name, lowercase
  auto _Server = [](std::wstring_view rest) -> std::wstring
  {
    rest = rest.substr (0, rest.find_first_of (LR"(\/)"));

    return (rest.empty ( )) ? L"" : L"\\\\" + SKIF_Util_ToLowerW (std::wstring (rest));
  };

  if (path.starts_with (LR"(\\?\UNC\)") || path.starts_with (LR"(\??\UNC\)"))
    return _Server (path.substr (8));

  // \\?\C:\..., \\.\C:\..., \??\C:\... (\\?\Volume{GUID}\ and \\.\ devices are local, as they have no drive letter)
  if (path.starts_with (LR"(\\?\)") || path.starts_with (LR"(\\.\)") || path.starts_with (LR"(\??\)"))
    path.remove_prefix (4);

  else if (path.starts_with (LR"(\\)"))
    return _Server (path.substr (2));

  // A drive letter (also a disconnected network drive)
  if (path.size ( ) >= 2 && path [1] == L':' && std::iswalpha (path [0]))
  {
    const wchar_t root [] = { path [0], L':', L'\\', L'\0' };

    if (GetDriveTypeW (root) == DRIVE_REMOTE)
      return { static_cast <wchar_t> (std::towupper (path [0])), L':' };
  }

  // A local or relative path
  return L"";
}

bool
SKIF_Util_IsNetworkPath (std::wstring_view path)
{
  return ! SKIF_UtilInt_GetNetworkServer (path).empty ( );
}

bool
SKIF_Util_IsNetworkPathUnreachable (std::wstring_view path)
{
  const std::wstring server = SKIF_UtilInt_GetNetworkServer (path);

  if (server.empty ( ))
    return false;

  std::scoped_lock lock (SKIF_NetworkServersMutex);

  auto it = SKIF_UnreachableNetworkServers.find (server);

  return (it != SKIF_UnreachableNetworkServers.end ( ) && it->second == SKIF_NetworkRetryGeneration.load ( ));
}

void
SKIF_Util_ReportNetworkPath (std::wstring_view path, DWORD error, unsigned int generation)
{
  const std::wstring server = SKIF_UtilInt_GetNetworkServer (path);

  if (server.empty ( ) || (error != ERROR_SUCCESS && ! SKIF_Util_IsNetworkError (error)))
    return;

  std::scoped_lock lock (SKIF_NetworkServersMutex);

  if (error == ERROR_SUCCESS)
  {
    if (SKIF_UnreachableNetworkServers.erase (server) > 0)
      PLOG_INFO << "The network drive " << server << " can be reached again.";
  }

  else
  {
    auto [it, added] = SKIF_UnreachableNetworkServers.insert_or_assign (server, generation);

    PLOG_WARNING_IF (added) << "The network drive " << server << " could not be reached (" << SKIF_Util_GetErrorAsWStr (error, NULL)
                            << "). Its folders are skipped until a network drive is connected, the network changes, or the library is refreshed.";
  }
}

// Network changes, from iphlpapi.dll. Loaded dynamically: its headers clash with the winsock declarations Windows.h
//   pulls in, and NotifyNetworkConnectivityHintChange ( ) requires Windows 10 2004 (otherwise NotifyUnicastIpAddressChange)

struct SKIF_NL_NETWORK_CONNECTIVITY_HINT { // NL_NETWORK_CONNECTIVITY_HINT
  int     ConnectivityLevel;               //   NL_NETWORK_CONNECTIVITY_LEVEL_HINT
  int     ConnectivityCost;                //   NL_NETWORK_CONNECTIVITY_COST_HINT
  BOOLEAN ApproachingDataLimit;
  BOOLEAN OverDataLimit;
  BOOLEAN Roaming;
};

using NotifyNetworkConnectivityHintChange_pfn = DWORD (WINAPI *)(void (WINAPI *)(PVOID, SKIF_NL_NETWORK_CONNECTIVITY_HINT), PVOID, BOOLEAN, PHANDLE);
using NotifyUnicastIpAddressChange_pfn        = DWORD (WINAPI *)(USHORT, void (WINAPI *)(PVOID, PVOID, int), PVOID, BOOLEAN, PHANDLE);
using CancelMibChangeNotify2_pfn              = DWORD (WINAPI *)(HANDLE);

static HMODULE                    SKIF_hModIPHlpAPI          = NULL;
static HANDLE                     SKIF_hNetworkNotification  = NULL;
static CancelMibChangeNotify2_pfn SKIF_CancelMibChangeNotify2 = nullptr;

// Called on a thread pool thread
static void WINAPI
SKIF_UtilInt_OnConnectivityHintChange (PVOID, SKIF_NL_NETWORK_CONNECTIVITY_HINT hint)
{
  // NetworkConnectivityLevelHintLocalAccess (2), ...InternetAccess (3), ...ConstrainedInternetAccess (4)
  if (hint.ConnectivityLevel >= 2 && hint.ConnectivityLevel <= 4)
  {
    PLOG_VERBOSE << "The network connectivity changed (level " << hint.ConnectivityLevel << "); network folders that could not be reached are tried again.";
    SKIF_Util_RetryNetworkPaths ( );
  }
}

// Called on a thread pool thread
static void WINAPI
SKIF_UtilInt_OnUnicastIpAddressChange (PVOID, PVOID, int notificationType)
{
  // MibAddInstance (1): an IP address was added, e.g. as the network came up
  if (notificationType == 1)
  {
    PLOG_VERBOSE << "An IP address was added; network folders that could not be reached are tried again.";
    SKIF_Util_RetryNetworkPaths ( );
  }
}

bool
SKIF_Util_RegisterNetworkEvents (void)
{
  if (SKIF_hNetworkNotification != NULL)
    return true;

  if (SKIF_hModIPHlpAPI == NULL)
      SKIF_hModIPHlpAPI = LoadLibraryExW (L"iphlpapi.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);

  if (SKIF_hModIPHlpAPI == NULL)
    return false;

  auto NotifyNetworkConnectivityHintChange = (NotifyNetworkConnectivityHintChange_pfn) GetProcAddress (SKIF_hModIPHlpAPI, "NotifyNetworkConnectivityHintChange");
  auto NotifyUnicastIpAddressChange        = (NotifyUnicastIpAddressChange_pfn)        GetProcAddress (SKIF_hModIPHlpAPI, "NotifyUnicastIpAddressChange");
  SKIF_CancelMibChangeNotify2              = (CancelMibChangeNotify2_pfn)              GetProcAddress (SKIF_hModIPHlpAPI, "CancelMibChangeNotify2");

  if (SKIF_CancelMibChangeNotify2 == nullptr)
    return false;

  DWORD result = ERROR_PROC_NOT_FOUND;

  if (NotifyNetworkConnectivityHintChange != nullptr)
    result = NotifyNetworkConnectivityHintChange (SKIF_UtilInt_OnConnectivityHintChange, nullptr, FALSE, &SKIF_hNetworkNotification);

  else if (NotifyUnicastIpAddressChange != nullptr)
    result = NotifyUnicastIpAddressChange (0 /* AF_UNSPEC */, SKIF_UtilInt_OnUnicastIpAddressChange, nullptr, FALSE, &SKIF_hNetworkNotification);

  if (result != NO_ERROR)
  {
    PLOG_WARNING << "Could not register for network changes: " << SKIF_Util_GetErrorAsWStr (result);
    SKIF_hNetworkNotification = NULL;
    return false;
  }

  return true;
}

void
SKIF_Util_UnregisterNetworkEvents (void)
{
  if (SKIF_hNetworkNotification != NULL && SKIF_CancelMibChangeNotify2 != nullptr)
    SKIF_CancelMibChangeNotify2 (SKIF_hNetworkNotification);

  SKIF_hNetworkNotification = NULL;
}

// Directory Watch: network paths

struct SKIF_DirectoryWatch::NetworkAttempt
{
  std::mutex lock;
  bool       done      = false;                // The thread has finished (handle is its result)
  bool       abandoned = false;                // The watch was reset or destroyed: the thread closes the handle itself
  HANDLE     handle    = INVALID_HANDLE_VALUE;
};

void
SKIF_DirectoryWatch::registerNetworkAsync (void) const
{
  if (_attempt != nullptr || _path.empty ( ))
    return;

  const unsigned int generation =
    SKIF_NetworkRetryGeneration.load ( );

  // Failed, and nothing happened since that could have made the path available again
  if (_failed && _failedGeneration == generation)
    return;

  // The generation as of the start, so an event while the attempt is running leads to another one if this one fails
  _failedGeneration = generation;

  // Its server could not be reached by something else (e.g. the scan of a Steam library on it): no need to wait again
  if (SKIF_Util_IsNetworkPathUnreachable (_path))
  {
    _failed = true;
    return;
  }

  auto attempt = std::make_shared <NetworkAttempt> ( );

  try
  {
    std::thread ([attempt, path = _path, subtree = _watchSubtree, filter = _notifyFilter, generation]
    {
      SKIF_Util_SetThreadDescription (GetCurrentThread ( ), L"SKIF_NetworkWatchWorker");

      const DWORD dwStart = SKIF_Util_timeGetTime1 ( );

      HANDLE handle =
        FindFirstChangeNotificationW (path.c_str ( ), subtree, filter);

      const DWORD dwError = (handle != INVALID_HANDLE_VALUE) ? ERROR_SUCCESS : GetLastError ( );

      SKIF_Util_ReportNetworkPath (path, dwError, generation);

      if (handle != INVALID_HANDLE_VALUE)
      {
        FindNextChangeNotification (handle);

        PLOG_VERBOSE << "Watching the network folder " << path << " (set up in " << (SKIF_Util_timeGetTime1 ( ) - dwStart) << " ms).";
      }

      else
        PLOG_WARNING << "Could not watch the network folder " << path << " (after " << (SKIF_Util_timeGetTime1 ( ) - dwStart) << " ms): "
                     << SKIF_Util_GetErrorAsWStr (dwError) << " It is tried again when a network drive is connected, the network changes, or the library is refreshed.";

      {
        std::scoped_lock lock (attempt->lock);

        if (! attempt->abandoned)
        {
          attempt->handle = std::exchange (handle, INVALID_HANDLE_VALUE);
          attempt->done   = true;
        }
      }

      // The watch is gone
      if (handle != INVALID_HANDLE_VALUE)
        FindCloseChangeNotification (handle);
    }).detach ( );
  }

  catch (const std::exception&)
  {
    PLOG_ERROR << "Could not start a thread to watch the network folder " << _path;

    _failed = true;
    return;
  }

  _attempt = std::move (attempt);
}

void
SKIF_DirectoryWatch::adoptNetworkResult (void) const
{
  if (_attempt == nullptr)
    return;

  HANDLE handle = INVALID_HANDLE_VALUE;

  {
    std::scoped_lock lock (_attempt->lock);

    if (! _attempt->done)
      return;

    handle = std::exchange (_attempt->handle, INVALID_HANDLE_VALUE);
  }

  _attempt.reset ( );

  if (handle != INVALID_HANDLE_VALUE)
  {
    _hChangeNotification = handle;
    SKIF_Util_AddWatchHandle (_hChangeNotification, _waitTab);

    // Changes may have been missed while the folder could not be watched
    _restored = _failed;
    _failed   = false;
  }

  else
    _failed   = true;
}

void
SKIF_DirectoryWatch::dropBrokenNetworkWatch (void) const
{
  const DWORD dwError = GetLastError ( );

  PLOG_WARNING << "The watch on the network folder " << _path << " broke: " << SKIF_Util_GetErrorAsWStr (dwError)
               << " It is tried again when a network drive is connected, the network changes, or the library is refreshed.";

  SKIF_Util_ReportNetworkPath (_path, dwError, SKIF_NetworkRetryGeneration.load ( ));

  SKIF_Util_RemoveWatchHandle (_hChangeNotification, _waitTab);
  FindCloseChangeNotification (_hChangeNotification);

  _hChangeNotification = INVALID_HANDLE_VALUE;
  _failed              = true;
  _failedGeneration    = SKIF_NetworkRetryGeneration.load ( );
}

SKIF_DirectoryWatch::SKIF_DirectoryWatch (std::wstring_view wstrPath, UITab waitTab, BOOL bWatchSubtree, DWORD dwNotifyFilter)
{
  registerNotify (wstrPath, waitTab, bWatchSubtree, dwNotifyFilter);
}

SKIF_DirectoryWatch::~SKIF_DirectoryWatch (void)
{
  reset ( );
}

SKIF_DirectoryWatch::SKIF_DirectoryWatch (SKIF_DirectoryWatch&& other) noexcept
  : _hChangeNotification (std::exchange (other._hChangeNotification, INVALID_HANDLE_VALUE)),
    _waitTab             (std::exchange (other._waitTab,             UITab_None)),
    _path                (std::move     (other._path)),
    _watchSubtree        (other._watchSubtree),
    _notifyFilter        (other._notifyFilter),
    _network             (std::exchange (other._network,             false)),
    _attempt             (std::move     (other._attempt)),
    _failed              (std::exchange (other._failed,              false)),
    _failedGeneration    (other._failedGeneration),
    _restored            (std::exchange (other._restored,            false))
{
  other._path.clear ();
}

SKIF_DirectoryWatch& SKIF_DirectoryWatch::operator= (SKIF_DirectoryWatch&& other) noexcept
{
  if (this != &other)
  {
    // Release whatever we currently own (reset ( ) also removes it from vWatchHandles)
    reset ( );

    _hChangeNotification = std::exchange (other._hChangeNotification, INVALID_HANDLE_VALUE);
    _waitTab             = std::exchange (other._waitTab,             UITab_None);
    _path                = std::move     (other._path);
    _watchSubtree        = other._watchSubtree;
    _notifyFilter        = other._notifyFilter;
    _network             = std::exchange (other._network,             false);
    _attempt             = std::move     (other._attempt);
    _failed              = std::exchange (other._failed,              false);
    _failedGeneration    = other._failedGeneration;
    _restored            = std::exchange (other._restored,            false);
    other._path.clear ();
  }

  return *this;
}

SKIF_DirectoryWatch::SKIF_DirectoryWatch (const SKIF_DirectoryWatch& other)
  : _waitTab      (other._waitTab),
    _watchSubtree (other._watchSubtree),
    _notifyFilter (other._notifyFilter)
{
  if (! other._path.empty ())
    registerNotify (other._path, other._waitTab, other._watchSubtree, other._notifyFilter);
}

SKIF_DirectoryWatch& SKIF_DirectoryWatch::operator= (const SKIF_DirectoryWatch& other)
{
  if (this != &other)
  {
    // Copy-and-swap via move keeps this exception-safe and simple
    SKIF_DirectoryWatch tmp (other);
    *this = std::move (tmp);
  }

  return *this;
}

std::wstring
SKIF_DirectoryWatch::getPath (void) const
{
  return _path;
}

bool
SKIF_DirectoryWatch::isActive (void) const
{
  return (_hChangeNotification != INVALID_HANDLE_VALUE);
}

bool
SKIF_DirectoryWatch::isSignaled (void) const
{
  bool bRet = false;

  if (_network)
  {
    // Take over the result of a background attempt, or start one if it failed and a retry was asked for since
    adoptNetworkResult ( );

    if (_hChangeNotification == INVALID_HANDLE_VALUE)
    {
      registerNetworkAsync ( );
      return false;
    }

    // Set up again after it failed or broke: changes may have been missed meanwhile
    if (std::exchange (_restored, false))
      return true;
  }

  if (_hChangeNotification != INVALID_HANDLE_VALUE)
  {
    bRet =
      ( WAIT_OBJECT_0 ==
          WaitForSingleObject (_hChangeNotification, 0) );

    if (bRet)
    {
      // A watch on a network folder breaks when the connection to the server is lost (its handle is signaled, but it
      //   cannot be used to wait for further changes). That is not reported as a change, as the folder cannot be read.
      if (! FindNextChangeNotification (_hChangeNotification) && _network)
      {
        dropBrokenNetworkWatch ( );
        bRet = false;
      }
    }
  }

  return bRet;
}

bool
SKIF_DirectoryWatch::isSignaled (std::wstring_view wstrPath, UITab waitTab, BOOL bWatchSubtree, DWORD dwNotifyFilter)
{
  bool bRet = false;

  if (_hChangeNotification != INVALID_HANDLE_VALUE || _attempt != nullptr)
    bRet = isSignaled ( );

  // A network folder that could not be watched is not tried again every frame, only after a retry was asked for
  else if (_network && _failed && ! wstrPath.empty ( ) && SKIF_Util_NormalizeFullPath (std::wstring (wstrPath)) == _path)
    bRet = isSignaled ( );

  else if (! wstrPath.empty())
    registerNotify (wstrPath, waitTab, bWatchSubtree, dwNotifyFilter);

  return bRet;
}

void
SKIF_DirectoryWatch::reset (void)
{
  if (     _hChangeNotification != INVALID_HANDLE_VALUE)
  {
    // Remove it from the wait lists before closing it
    SKIF_Util_RemoveWatchHandle (_hChangeNotification, _waitTab);
    FindCloseChangeNotification (_hChangeNotification);
  }

  // A background attempt that is still running closes its handle itself once it finishes
  if (_attempt != nullptr)
  {
    HANDLE handle = INVALID_HANDLE_VALUE;

    {
      std::scoped_lock lock (_attempt->lock);

      if (_attempt->done)
        handle = std::exchange (_attempt->handle, INVALID_HANDLE_VALUE);
      else
        _attempt->abandoned = true;
    }

    if (handle != INVALID_HANDLE_VALUE)
      FindCloseChangeNotification (handle);

    _attempt.reset ( );
  }

  // Reset variables
  _hChangeNotification = INVALID_HANDLE_VALUE;
  _waitTab             = UITab_None;
  _path                = L"";
  _network             = false;
  _failed              = false;
  _restored            = false;
}

void
SKIF_DirectoryWatch::registerNotify (std::wstring_view wstrPath, UITab waitTab, BOOL bWatchSubtree, DWORD dwNotifyFilter)
{
  _path          = wstrPath;
  _waitTab       = waitTab;
  _watchSubtree  = bWatchSubtree;
  _notifyFilter  = dwNotifyFilter;

  if (! _path.empty())
  {
    // Normalize all paths (keeps the leading \\ of UNC paths)
    _path = SKIF_Util_NormalizeFullPath (_path);

    _network  = SKIF_Util_IsNetworkPath (_path);
    _failed   = false;
    _restored = false;

    // Opening a folder on a server that cannot be reached blocks until the connection times out (~20 seconds)
    if (_network)
    {
      registerNetworkAsync ( );
      return;
    }

    _hChangeNotification =
      FindFirstChangeNotificationW (
        _path.c_str(),
        _watchSubtree,
        _notifyFilter
      );

    if (_hChangeNotification != INVALID_HANDLE_VALUE)
    {
      FindNextChangeNotification (
        _hChangeNotification
      );

      SKIF_Util_AddWatchHandle (_hChangeNotification, _waitTab);
    }
  }

  else {
    PLOG_ERROR << "Unexpected empty string was received when trying to register for directory change notifications!";
  }
}


// Registry Watch

static std::wstring
SKIF_UtilInt_MakeUniqueEventName (const std::wstring& baseName)
{
  static std::atomic<unsigned long> counter { 0 };

  // The events are named so they are easy to identify when debugging (e.g. in Process Explorer).
  // The counter keeps every watch (including copies) distinct, and the PID keeps names distinct across
  //   multiple instances of the app if the base name lives in a shared namespace (e.g. "Local\\..." / "Global\\...").
  return baseName + L"_"
                  + std::to_wstring (GetCurrentProcessId ()) + L"_"
                  + std::to_wstring (++counter);
}

SKIF_RegistryWatch::SKIF_RegistryWatch ( HKEY hRootKey, const wchar_t* wszSubKey, const wchar_t* wszEventName, BOOL bWatchSubtree, DWORD dwNotifyFilter, UITab waitTab, bool bWOW6432Key, bool bWOW6464Key )
{
  _init.root          = hRootKey;
  _init.sub_key       = wszSubKey;
  _init.event_name    = (wszEventName) ? wszEventName : L"";
  _init.watch_subtree = bWatchSubtree;
  _init.filter_mask   = dwNotifyFilter;
  _init.wow64_32key   = bWOW6432Key;
  _init.wow64_64key   = bWOW6464Key;
  _waitTab            = waitTab;

  if (! _init.event_name.empty())
    _eventNameActual = SKIF_UtilInt_MakeUniqueEventName (_init.event_name);

  _hEvent             =
      CreateEvent ( nullptr, TRUE,
                            FALSE, (_eventNameActual.empty ()
                                  ? nullptr
                                  : _eventNameActual.c_str ()));

  reset ();

  if (_hEvent != NULL)
    SKIF_Util_AddWatchHandle (_hEvent, _waitTab);
}

SKIF_RegistryWatch::~SKIF_RegistryWatch (void)
{
  if (_hEvent != NULL)
  {
    SKIF_Util_RemoveWatchHandle (_hEvent, _waitTab);

    RegCloseKey (_hKeyBase);
    _hKeyBase = NULL;
    CloseHandle (_hEvent);
    _hEvent = NULL;
  }
}

SKIF_RegistryWatch::SKIF_RegistryWatch (const SKIF_RegistryWatch& other)
  : _init     (other._init),
    _hKeyBase (NULL),
    _hEvent   (NULL),
    _waitTab  (other._waitTab)
{
  // Copy of an empty/moved-from object is empty
  if (other._hEvent == NULL)
    return;

  if (! _init.event_name.empty())
    _eventNameActual = SKIF_UtilInt_MakeUniqueEventName (_init.event_name);

  _hEvent             =
      CreateEvent ( nullptr, TRUE,
                            FALSE, (_eventNameActual.empty ()
                                  ? nullptr
                                  : _eventNameActual.c_str ()));

  reset ();

  if (_hEvent != NULL)
    SKIF_Util_AddWatchHandle (_hEvent, _waitTab);
}

SKIF_RegistryWatch::SKIF_RegistryWatch (SKIF_RegistryWatch&& other) noexcept
  : _init            (std::move     (other._init)),
    _hKeyBase        (std::exchange (other._hKeyBase, nullptr)),
    _hEvent          (std::exchange (other._hEvent,   nullptr)),
    _waitTab         (std::exchange (other._waitTab,  UITab_None)),
    _eventNameActual (std::move     (other._eventNameActual)) // The name belongs to the event, so it moves along with it
{
  other._init.root = { };
  // The HANDLE value is unchanged, so its entry in vWatchHandles stays valid.
  // other._hEvent == NULL makes other's destructor a complete no-op.
}

void SKIF_RegistryWatch::swap (SKIF_RegistryWatch& other) noexcept
{
  std::swap (_init,            other._init);
  std::swap (_hKeyBase,        other._hKeyBase);
  std::swap (_hEvent,          other._hEvent);
  std::swap (_waitTab,         other._waitTab);
  std::swap (_eventNameActual, other._eventNameActual); // Keeps each name with the event it was created for
}

HKEY
SKIF_RegistryWatch::getKey (void) const
{
  return _hKeyBase;
}

HKEY
SKIF_RegistryWatch::getRootKey (void) const
{
  return _init.root;
}

const std::wstring&
SKIF_RegistryWatch::getSubKey (void) const
{
  return _init.sub_key;
}

bool
SKIF_RegistryWatch::isWOW6432Key (void) const
{
  return (_init.wow64_32key != FALSE);
}

bool
SKIF_RegistryWatch::isWOW6464Key (void) const
{
  return (_init.wow64_64key != FALSE);
}

SKIF_RegistryWatch& SKIF_RegistryWatch::operator= (const SKIF_RegistryWatch& other)
{
  if (this != &other)
  {
    SKIF_RegistryWatch tmp (other);
    swap (tmp); // tmp's destructor releases our old resources
  }
  return *this;
}

SKIF_RegistryWatch& SKIF_RegistryWatch::operator= (SKIF_RegistryWatch&& other) noexcept
{
  if (this != &other)
  {
    SKIF_RegistryWatch tmp (std::move (other));
    swap (tmp);
  }
  return *this;
}

LSTATUS
SKIF_RegistryWatch::registerNotify (void)
{
#ifndef REG_NOTIFY_THREAD_AGNOSTIC
#define REG_NOTIFY_THREAD_AGNOSTIC 0x10000000L
#endif

  // Without REG_NOTIFY_THREAD_AGNOSTIC (Windows 8+), the registration is silently removed once the thread that made it exits
  static const DWORD dwThreadAgnostic =
    (SKIF_Util_IsWindowsVersionOrGreater (6, 2, 0)) ? REG_NOTIFY_THREAD_AGNOSTIC : 0x0;

  return RegNotifyChangeKeyValue (_hKeyBase, _init.watch_subtree, _init.filter_mask | dwThreadAgnostic, _hEvent, TRUE);
}

void
SKIF_RegistryWatch::reset (void)
{
  if (_hKeyBase != NULL)
  {
    RegCloseKey (_hKeyBase);
    _hKeyBase = NULL;
  }

  if (_hEvent != NULL)
    ResetEvent (_hEvent);

  LSTATUS lStat =
    RegOpenKeyEx (_init.root, _init.sub_key.c_str (), 0, KEY_NOTIFY
                              | ((_init.wow64_32key)  ?  KEY_WOW64_32KEY : 0x0)
                              | ((_init.wow64_64key)  ?  KEY_WOW64_64KEY : 0x0), &_hKeyBase);

  if (lStat == ERROR_SUCCESS)
    lStat = registerNotify ( );

  if (lStat != ERROR_SUCCESS)
  {
    PLOG_ERROR << "Failed to register for registry notifications: "
               << ((_init.root == HKEY_LOCAL_MACHINE)  ? R"(HKLM\)" :
                   (_init.root == HKEY_CURRENT_USER)   ? R"(HKCU\)" :
                   (_init.root == HKEY_CLASSES_ROOT)   ? R"(HKCR\)" :
                   (_init.root == HKEY_USERS)          ? R"(HKU\)" :
                   (_init.root == HKEY_CURRENT_CONFIG) ? R"(HKEY_CURRENT_CONFIG\)" : "")
               << _init.sub_key
               << ", " << _init.watch_subtree
               << ", " << _init.filter_mask
               << ", " << _init.wow64_32key
               << ", " << _init.wow64_64key;

    if (_hKeyBase != NULL)
    {
      RegCloseKey (_hKeyBase);
      _hKeyBase = NULL;
    }

    if (_hEvent != NULL)
    {
      // Remove it from the wait lists before closing it, or the main loop would wait on a closed handle
      SKIF_Util_RemoveWatchHandle (_hEvent, _waitTab);
      CloseHandle (_hEvent);
      _hEvent   = NULL;
    }
  }
}

bool
SKIF_RegistryWatch::isSignaled (void)
{
  if (_hEvent == NULL)
    return false;

  bool signaled =
    WaitForSingleObjectEx (
      _hEvent, 0UL, FALSE
    ) == WAIT_OBJECT_0;

  if (signaled)
  {
    // Re-arm the notification on the key that is already open; only close and reopen it
    //   if that fails (e.g. ERROR_KEY_DELETED after the key was deleted or recreated)
    ResetEvent (_hEvent);

    if (_hKeyBase == NULL || registerNotify ( ) != ERROR_SUCCESS)
      reset ();
  }

  return signaled;
}


// Shortcuts (*.lnk)

//
// https://docs.microsoft.com/en-au/windows/win32/shell/links?redirectedfrom=MSDN#resolving-a-shortcut
//
// ResolveIt - Uses the Shell's IShellLink and IPersistFile interfaces
//             to retrieve the path and description from an existing shortcut.
//
// Returns the result of calling the member functions of the interfaces.
//
// Parameters:
// hwnd            - A handle to the parent window. The Shell uses this window to
//                   display a dialog box if it needs to prompt the user for more
//                   information while resolving the link.
// lpszLinkFile    - Address of a buffer that contains the path of the link to resolve,
//                   including the .lnk file name.
// lpszTarget      - Address of a buffer that receives the path of the link target,
//                   including the file name.
// lpszArguments   - Address of a buffer that receives the arguments of the Shell link.
// lpszWorkingDir  - Address of a buffer that receives the working directory of the Shell link.
// iPathBufferSize - Size in bytes of the buffers at lpszTarget and lpszWorkingDir. Typically MAX_PATH * sizeof (WCHAR).
// iArgumentsBufferSize
//                 - Size in bytes of the buffer at lpszArguments (arguments can be longer than MAX_PATH).
//
// Environment variables in the target and working directory (e.g. %ProgramFiles%) are expanded.
//

void
SKIF_Util_ResolveShortcut (HWND hwnd, LPCWSTR lpszLinkFile, LPWSTR lpszTarget, LPWSTR lpszArguments, LPWSTR lpszWorkingDir, int iPathBufferSize, int iArgumentsBufferSize)
{
  // Copies a path with its environment variables expanded (the source as-is if the expansion fails or does not fit)
  auto _CopyExpanded = [](LPWSTR lpszDest, int iDestSize, const wchar_t* wszSource)
  {
    WCHAR wszExpanded [MAX_PATH + 2] = { };
    DWORD dwChars = ExpandEnvironmentStringsW (wszSource, wszExpanded, ARRAYSIZE (wszExpanded));

    StringCbCopy (lpszDest, iDestSize, (dwChars > 0 && dwChars <= ARRAYSIZE (wszExpanded)) ? wszExpanded : wszSource);
  };

  IShellLink* psl = nullptr;

  WCHAR szArguments [1024 + 2]     = { }; // Must be at least as large as what GetArguments ( ) is told below
  WCHAR szTarget    [MAX_PATH + 2] = { };
  WCHAR szWorkingDir[MAX_PATH + 2] = { };

  *lpszTarget    = 0; // Assume failure
  *lpszArguments = 0; // Assume failure
  *lpszWorkingDir= 0; // Assume failure

  //CoInitializeEx (nullptr, 0x0);

  // Get a pointer to the IShellLink interface.
  if (SUCCEEDED (CoCreateInstance (CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, IID_IShellLink, (LPVOID*)&psl)))
  {
    IPersistFile* ppf = nullptr;

    // Get a pointer to the IPersistFile interface.
    if (SUCCEEDED (psl->QueryInterface (IID_IPersistFile, (void**)&ppf)))
    {
      //WCHAR wsz[MAX_PATH];

      // Ensure that the string is Unicode.
      //MultiByteToWideChar (CP_ACP, 0, lpszLinkFile, -1, wsz, MAX_PATH);

      // Add code here to check return value from MultiByteWideChar
      // for success.

      // Load the shortcut.
      if (SUCCEEDED (ppf->Load (lpszLinkFile, STGM_READ)))
      {
        // Disables the UI and hopefully sets a timeout duration of 10ms,
        //   since we don't actually care all that much about resolving the target.
        DWORD flags = MAKELONG (SLR_NO_UI | SLR_NOSEARCH | SLR_NOTRACK | SLR_NOLINKINFO, 10);

        // Resolve the link.
        if (SUCCEEDED (psl->Resolve (hwnd, flags)))
        {
          // Get the link target. Not SLGP_RAWPATH: that returns environment variables unexpanded (e.g. %ProgramFiles%\Game\Game.exe),
          //   which made the callers' PathFileExists checks fail. Anything left unexpanded is expanded below.
          if (SUCCEEDED (psl->GetPath (szTarget, MAX_PATH, NULL, 0)))
            _CopyExpanded (lpszTarget, iPathBufferSize, szTarget);

          // Get the working directory (stored as-is, so it can contain environment variables too).
          if (SUCCEEDED (psl->GetWorkingDirectory (szWorkingDir, MAX_PATH)))
            _CopyExpanded (lpszWorkingDir, iPathBufferSize, szWorkingDir);

          // Get the arguments of the target.
          // In the case of a Unicode string, there is no limitation on maximum string length.
          // In the case of an ANSI string, the maximum length of the returned string varies depending on the version of Windows; MAX_PATH prior to Windows 2000 and INFOTIPSIZE (defined in Commctrl.h) in Windows 2000 and later.
          if (SUCCEEDED (psl->GetArguments (szArguments, ARRAYSIZE (szArguments))))
            StringCbCopy (lpszArguments, iArgumentsBufferSize, szArguments);
        }
      }

      // Release the pointer to the IPersistFile interface.
      ppf->Release();
    }

    // Release the pointer to the IShellLink interface.
    psl->Release();
  }
}

// Shared by Add Game and Properties: resolves a picked or drag-and-dropped file to the executable to launch
SKIF_Util_ExecutableSelection_s
SKIF_Util_ResolveExecutableSelection (const std::wstring& file)
{
  SKIF_Util_ExecutableSelection_s ret;

  if (file.empty ( ))
    return ret;

  std::filesystem::path path      = file;
  std::wstring          extension = SKIF_Util_ToLowerW (path.extension ( ).wstring ( ));
  std::wstring          filename  = path.stem ( ).wstring ( ); // Without the extension

  if (extension == L".lnk")
  {
    WCHAR wszTarget    [MAX_PATH + 2] = { };
    WCHAR wszWorkingDir[MAX_PATH + 2] = { };
    WCHAR wszArguments [    1024 + 2] = { };

    SKIF_Util_ResolveShortcut (SKIF_ImGui_hWnd, file.c_str ( ), wszTarget, wszArguments, wszWorkingDir, MAX_PATH * sizeof (WCHAR), sizeof (wszArguments));

    if (PathFileExistsW (wszTarget))
    {
      std::wstring productName = SKIF_Util_GetProductName (wszTarget);

      ret.valid       = true;
      ret.shortcut    = true;
      ret.path        = wszTarget;
      ret.working_dir = wszWorkingDir;
      ret.args        = wszArguments;
      ret.name        = (! productName.empty ( )) ? productName : filename;
    }
  }

  else if (extension == L".exe")
  {
    std::wstring productName = SKIF_Util_GetProductName (file.c_str ( ));

    ret.valid       = true;
    ret.path        = file;
    ret.working_dir = path.parent_path ( ).lexically_normal ( ).wstring ( );
    ret.name        = (! productName.empty ( )) ? productName : filename;
  }

  else if (extension == L".bat")
  {
    ret.valid       = true;
    ret.path        = file;
    ret.working_dir = path.parent_path ( ).lexically_normal ( ).wstring ( );
  }

  return ret;
}

//
// https://docs.microsoft.com/en-au/windows/win32/shell/links?redirectedfrom=MSDN#creating-a-shortcut-and-a-folder-shortcut-to-a-file
//
// CreateLink - Uses the Shell's IShellLink and IPersistFile interfaces
//              to create and store a shortcut to the specified object.
//
// Returns true if successful; false if an error occurred.
//
// Parameters:
// lpszPathLink     - Address of a buffer that contains the full path where the
//                    Shell link is to be stored, including the .lnk file name.
// lpszTarget       - Address of a buffer that contains the path of the target,
//                    including the file name if relevant.
// lpszArgs         - Address of a buffer that contains any arguments for the
//                    target, if relevant.
// lpszWorkDir      - Address of a buffer that contains the working directory
//                    the target should launch in, if relevant.
// lpszDesc         - Address of a buffer that contains a description of the
//                    Shell link, stored in the Comment field of the link
//                    properties.
// lpszIconLocation - Address of a buffer that contains the full path of icon
//                    used for the shortcut, if relevant.
// iIcon            - Index for the icon at lpszIconLocation to use.
//

bool
SKIF_Util_CreateShortcut (LPCWSTR lpszPathLink, LPCWSTR lpszTarget, LPCWSTR lpszArgs, LPCWSTR lpszWorkDir, LPCWSTR lpszDesc, LPCWSTR lpszIconLocation, int iIcon)
{
  bool ret = false;
  IShellLink* psl = nullptr;

  //CoInitializeEx (nullptr, 0x0);

  // Get a pointer to the IShellLink interface. It is assumed that CoInitialize
  // has already been called.

  PLOG_INFO                                           << "Creating a desktop shortcut...";
  PLOG_INFO_IF(lpszPathLink != nullptr)               << "Shortcut    : " << std::wstring(lpszPathLink);
  PLOG_INFO_IF(lpszTarget   != nullptr)               << "Target      : " << std::wstring(lpszTarget);
  PLOG_INFO_IF(wcscmp (lpszArgs,         L"\0") != 0) << "Parameters  : " << std::wstring(lpszArgs);
  PLOG_INFO_IF(wcscmp (lpszWorkDir,      L"\0") != 0) << "Start in    : " << std::wstring(lpszWorkDir);
  PLOG_INFO_IF(wcscmp (lpszDesc,         L"\0") != 0) << "Description : " << std::wstring(lpszDesc);
  PLOG_INFO_IF(wcscmp (lpszIconLocation, L"\0") != 0) << "Icon        : " << std::wstring(lpszIconLocation);
  PLOG_INFO_IF(iIcon != 0)                            << "Icon index  : " << iIcon;

  if (SUCCEEDED (CoCreateInstance (CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, IID_IShellLink, (LPVOID*)&psl)))
  {
    IPersistFile* ppf = nullptr;

    // Set the specifics of the shortcut.
    psl->SetPath               (lpszTarget);

    if (wcscmp (lpszWorkDir, L"\0") == 0) // lpszWorkDir == L"\0"
      psl->SetWorkingDirectory (std::filesystem::path(lpszTarget).parent_path().c_str());
    else
      psl->SetWorkingDirectory (lpszWorkDir);

    if (wcscmp (lpszArgs, L"\0") != 0) // lpszArgs != L"\0"
      psl->SetArguments          (lpszArgs);

    if (wcscmp (lpszDesc, L"\0") != 0) // lpszDesc != L"\0"
      psl->SetDescription      (lpszDesc);

    if (wcscmp (lpszIconLocation, L"\0") != 0) // (lpszIconLocation != L"\0")
      psl->SetIconLocation     (lpszIconLocation, iIcon);

    // Query IShellLink for the IPersistFile interface, used for saving the
    // shortcut in persistent storage.
    //hres = psl->QueryInterface(IID_IPersistFile, (LPVOID*)&ppf);

    if (SUCCEEDED (psl->QueryInterface (IID_IPersistFile, (void**)&ppf)))
    {
      //WCHAR wsz[MAX_PATH];

      // Ensure that the string is Unicode.
      //MultiByteToWideChar (CP_ACP, 0, lpszPathLink, -1, wsz, MAX_PATH);

      // Save the link by calling IPersistFile::Save.
      if (SUCCEEDED (ppf->Save (lpszPathLink, FALSE)))
        ret = true;

      ppf->Release();
    }
    psl->Release();
  }

  if (ret)
    PLOG_INFO << "Shortcut was created successfully.";
  else
    PLOG_ERROR << "Failed to create shortcut!";

  return ret;
}

std::string
SKIF_Util_GetWindowMessageAsStr (UINT msg)
{
  // https://www.autoitscript.com/autoit3/docs/appendix/WinMsgCodes.htm

  // Some random defines that usually pops up every now and then
#define WM_UAHDESTROYWINDOW             0x0090
#define WM_UAHDRAWMENU                  0x0091
#define WM_UAHDRAWMENUITEM              0x0092
#define WM_UAHINITMENU                  0x0093
#define WM_UAHMEASUREMENUITEM           0x0094
#define WM_UAHNCPAINTMENUPOPUP          0x0095
#define WM_UAHUPDATE                    0x0096

  // Some are undefined with our current inclusions and so are excluded
  switch (msg)
  {
    case WM_NULL: return "WM_NULL";
    case WM_CREATE: return "WM_CREATE";
    case WM_DESTROY: return "WM_DESTROY";
    case WM_MOVE: return "WM_MOVE";
    case WM_SIZE: return "WM_SIZE";
    case WM_ACTIVATE: return "WM_ACTIVATE";
    case WM_SETFOCUS: return "WM_SETFOCUS";
    case WM_KILLFOCUS: return "WM_KILLFOCUS";
    case WM_ENABLE: return "WM_ENABLE";
    case WM_SETREDRAW: return "WM_SETREDRAW";
    case WM_SETTEXT: return "WM_SETTEXT";
    case WM_GETTEXT: return "WM_GETTEXT";
    case WM_GETTEXTLENGTH: return "WM_GETTEXTLENGTH";
    case WM_PAINT: return "WM_PAINT";
    case WM_CLOSE: return "WM_CLOSE";
    case WM_QUERYENDSESSION: return "WM_QUERYENDSESSION";
    case WM_QUIT: return "WM_QUIT";
    case WM_QUERYOPEN: return "WM_QUERYOPEN";
    case WM_ERASEBKGND: return "WM_ERASEBKGND";
    case WM_SYSCOLORCHANGE: return "WM_SYSCOLORCHANGE";
    case WM_ENDSESSION: return "WM_ENDSESSION";
    case WM_SHOWWINDOW: return "WM_SHOWWINDOW";
  //case WM_CTLCOLOR: return "WM_CTLCOLOR"; // 16-bit Windows
    case WM_SETTINGCHANGE: return "WM_SETTINGCHANGE";
  //case WM_WININICHANGE: return "WM_WININICHANGE"; // Alias of WM_SETTINGCHANGE
    case WM_DEVMODECHANGE: return "WM_DEVMODECHANGE";
    case WM_ACTIVATEAPP: return "WM_ACTIVATEAPP";
    case WM_FONTCHANGE: return "WM_FONTCHANGE";
    case WM_TIMECHANGE: return "WM_TIMECHANGE";
    case WM_CANCELMODE: return "WM_CANCELMODE";
    case WM_SETCURSOR: return "WM_SETCURSOR";
    case WM_MOUSEACTIVATE: return "WM_MOUSEACTIVATE";
    case WM_CHILDACTIVATE: return "WM_CHILDACTIVATE";
    case WM_QUEUESYNC: return "WM_QUEUESYNC";
    case WM_GETMINMAXINFO: return "WM_GETMINMAXINFO";
    case WM_PAINTICON: return "WM_PAINTICON";
    case WM_ICONERASEBKGND: return "WM_ICONERASEBKGND";
    case WM_NEXTDLGCTL: return "WM_NEXTDLGCTL";
    case WM_SPOOLERSTATUS: return "WM_SPOOLERSTATUS";
    case WM_DRAWITEM: return "WM_DRAWITEM";
    case WM_MEASUREITEM: return "WM_MEASUREITEM";
    case WM_DELETEITEM: return "WM_DELETEITEM";
    case WM_VKEYTOITEM: return "WM_VKEYTOITEM";
    case WM_CHARTOITEM: return "WM_CHARTOITEM";
    case WM_SETFONT: return "WM_SETFONT";
    case WM_GETFONT: return "WM_GETFONT";
    case WM_SETHOTKEY: return "WM_SETHOTKEY";
    case WM_GETHOTKEY: return "WM_GETHOTKEY";
    case WM_QUERYDRAGICON: return "WM_QUERYDRAGICON";
    case WM_COMPAREITEM: return "WM_COMPAREITEM";
    case WM_GETOBJECT: return "WM_GETOBJECT";
    case WM_COMPACTING: return "WM_COMPACTING";
    case WM_COMMNOTIFY: return "WM_COMMNOTIFY";
    case WM_WINDOWPOSCHANGING: return "WM_WINDOWPOSCHANGING";
    case WM_WINDOWPOSCHANGED: return "WM_WINDOWPOSCHANGED";
    case WM_POWER: return "WM_POWER";
  //case WM_COPYGLOBALDATA: return "WM_COPYGLOBALDATA";
    case WM_COPYDATA: return "WM_COPYDATA";
    case WM_CANCELJOURNAL: return "WM_CANCELJOURNAL";
    case WM_NOTIFY: return "WM_NOTIFY";
    case WM_INPUTLANGCHANGEREQUEST: return "WM_INPUTLANGCHANGEREQUEST";
    case WM_INPUTLANGCHANGE: return "WM_INPUTLANGCHANGE";
    case WM_TCARD: return "WM_TCARD";
    case WM_HELP: return "WM_HELP";
    case WM_USERCHANGED: return "WM_USERCHANGED";
    case WM_NOTIFYFORMAT: return "WM_NOTIFYFORMAT";
    case WM_CONTEXTMENU: return "WM_CONTEXTMENU";
    case WM_STYLECHANGING: return "WM_STYLECHANGING";
    case WM_STYLECHANGED: return "WM_STYLECHANGED";
    case WM_DISPLAYCHANGE: return "WM_DISPLAYCHANGE";
    case WM_GETICON: return "WM_GETICON";
    case WM_SETICON: return "WM_SETICON";
    case WM_NCCREATE: return "WM_NCCREATE";
    case WM_NCDESTROY: return "WM_NCDESTROY";
    case WM_NCCALCSIZE: return "WM_NCCALCSIZE";
    case WM_NCHITTEST: return "WM_NCHITTEST";
    case WM_NCPAINT: return "WM_NCPAINT";
    case WM_NCACTIVATE: return "WM_NCACTIVATE";
    case WM_GETDLGCODE: return "WM_GETDLGCODE";
    case WM_SYNCPAINT: return "WM_SYNCPAINT";
    case WM_UAHDESTROYWINDOW: "WM_UAHDESTROYWINDOW";
    case WM_UAHDRAWMENU: "WM_UAHDRAWMENU";
    case WM_UAHDRAWMENUITEM: "WM_UAHDRAWMENUITEM";
    case WM_UAHINITMENU: "WM_UAHINITMENU";
    case WM_UAHMEASUREMENUITEM: "WM_UAHMEASUREMENUITEM";
    case WM_UAHNCPAINTMENUPOPUP: "WM_UAHNCPAINTMENUPOPUP";
    case WM_UAHUPDATE: return "WM_UAHUPDATE";
    case WM_NCMOUSEMOVE: return "WM_NCMOUSEMOVE";
    case WM_NCLBUTTONDOWN: return "WM_NCLBUTTONDOWN";
    case WM_NCLBUTTONUP: return "WM_NCLBUTTONUP";
    case WM_NCLBUTTONDBLCLK: return "WM_NCLBUTTONDBLCLK";
    case WM_NCRBUTTONDOWN: return "WM_NCRBUTTONDOWN";
    case WM_NCRBUTTONUP: return "WM_NCRBUTTONUP";
    case WM_NCRBUTTONDBLCLK: return "WM_NCRBUTTONDBLCLK";
    case WM_NCMBUTTONDOWN: return "WM_NCMBUTTONDOWN";
    case WM_NCMBUTTONUP: return "WM_NCMBUTTONUP";
    case WM_NCMBUTTONDBLCLK: return "WM_NCMBUTTONDBLCLK";
    case WM_NCXBUTTONDOWN: return "WM_NCXBUTTONDOWN";
    case WM_NCXBUTTONUP: return "WM_NCXBUTTONUP";
    case WM_NCXBUTTONDBLCLK: return "WM_NCXBUTTONDBLCLK";
    case EM_GETSEL: return "EM_GETSEL";
    case EM_SETSEL: return "EM_SETSEL";
    case EM_GETRECT: return "EM_GETRECT";
    case EM_SETRECT: return "EM_SETRECT";
    case EM_SETRECTNP: return "EM_SETRECTNP";
    case EM_SCROLL: return "EM_SCROLL";
    case EM_LINESCROLL: return "EM_LINESCROLL";
    case EM_SCROLLCARET: return "EM_SCROLLCARET";
    case EM_GETMODIFY: return "EM_GETMODIFY";
    case EM_SETMODIFY: return "EM_SETMODIFY";
    case EM_GETLINECOUNT: return "EM_GETLINECOUNT";
    case EM_LINEINDEX: return "EM_LINEINDEX";
    case EM_SETHANDLE: return "EM_SETHANDLE";
    case EM_GETHANDLE: return "EM_GETHANDLE";
    case EM_GETTHUMB: return "EM_GETTHUMB";
    case EM_LINELENGTH: return "EM_LINELENGTH";
    case EM_REPLACESEL: return "EM_REPLACESEL";
  //case EM_SETFONT: return "EM_SETFONT";
    case EM_GETLINE: return "EM_GETLINE";
    case EM_LIMITTEXT: return "EM_LIMITTEXT / EM_SETLIMITTEXT";
    case EM_CANUNDO: return "EM_CANUNDO";
    case EM_UNDO: return "EM_UNDO";
    case EM_FMTLINES: return "EM_FMTLINES";
    case EM_LINEFROMCHAR: return "EM_LINEFROMCHAR";
  //case EM_SETWORDBREAK: return "EM_SETWORDBREAK";
    case EM_SETTABSTOPS: return "EM_SETTABSTOPS";
    case EM_SETPASSWORDCHAR: return "EM_SETPASSWORDCHAR";
    case EM_EMPTYUNDOBUFFER: return "EM_EMPTYUNDOBUFFER";
    case EM_GETFIRSTVISIBLELINE: return "EM_GETFIRSTVISIBLELINE";
    case EM_SETREADONLY: return "EM_SETREADONLY";
    case EM_SETWORDBREAKPROC: return "EM_SETWORDBREAKPROC";
    case EM_GETWORDBREAKPROC: return "EM_GETWORDBREAKPROC";
    case EM_GETPASSWORDCHAR: return "EM_GETPASSWORDCHAR";
    case EM_SETMARGINS: return "EM_SETMARGINS";
    case EM_GETMARGINS: return "EM_GETMARGINS";
    case EM_GETLIMITTEXT: return "EM_GETLIMITTEXT";
    case EM_POSFROMCHAR: return "EM_POSFROMCHAR";
    case EM_CHARFROMPOS: return "EM_CHARFROMPOS";
    case EM_SETIMESTATUS: return "EM_SETIMESTATUS";
    case EM_GETIMESTATUS: return "EM_GETIMESTATUS";
    case SBM_SETPOS: return "SBM_SETPOS";
    case SBM_GETPOS: return "SBM_GETPOS";
    case SBM_SETRANGE: return "SBM_SETRANGE";
    case SBM_GETRANGE: return "SBM_GETRANGE";
    case SBM_ENABLE_ARROWS: return "SBM_ENABLE_ARROWS";
    case SBM_SETRANGEREDRAW: return "SBM_SETRANGEREDRAW";
    case SBM_SETSCROLLINFO: return "SBM_SETSCROLLINFO";
    case SBM_GETSCROLLINFO: return "SBM_GETSCROLLINFO";
    case SBM_GETSCROLLBARINFO: return "SBM_GETSCROLLBARINFO";
    case BM_GETCHECK: return "BM_GETCHECK";
    case BM_SETCHECK: return "BM_SETCHECK";
    case BM_GETSTATE: return "BM_GETSTATE";
    case BM_SETSTATE: return "BM_SETSTATE";
    case BM_SETSTYLE: return "BM_SETSTYLE";
    case BM_CLICK: return "BM_CLICK";
    case BM_GETIMAGE: return "BM_GETIMAGE";
    case BM_SETIMAGE: return "BM_SETIMAGE";
    case BM_SETDONTCLICK: return "BM_SETDONTCLICK";
    case WM_INPUT: return "WM_INPUT";
    case WM_KEYDOWN: return "WM_KEYDOWN";
  //case WM_KEYFIRST: return "WM_KEYFIRST"; // Alias for WM_KEYDOWN
    case WM_KEYUP: return "WM_KEYUP";
    case WM_CHAR: return "WM_CHAR";
    case WM_DEADCHAR: return "WM_DEADCHAR";
    case WM_SYSKEYDOWN: return "WM_SYSKEYDOWN";
    case WM_SYSKEYUP: return "WM_SYSKEYUP";
    case WM_SYSCHAR: return "WM_SYSCHAR";
    case WM_SYSDEADCHAR: return "WM_SYSDEADCHAR";
    case WM_UNICHAR: return "WM_UNICHAR";
  //case WM_KEYLAST: return "WM_KEYLAST"; // Alias for WM_UNICHAR
  //case WM_WNT_CONVERTREQUESTEX: return "WM_WNT_CONVERTREQUESTEX";
  //case WM_CONVERTREQUEST: return "WM_CONVERTREQUEST";
  //case WM_CONVERTRESULT: return "WM_CONVERTRESULT";
  //case WM_INTERIM: return "WM_INTERIM";
    case WM_IME_STARTCOMPOSITION: return "WM_IME_STARTCOMPOSITION";
    case WM_IME_ENDCOMPOSITION: return "WM_IME_ENDCOMPOSITION";
    case WM_IME_COMPOSITION: return "WM_IME_COMPOSITION";
  //case WM_IME_KEYLAST: return "WM_IME_KEYLAST"; // Alias for WM_IME_COMPOSITION
    case WM_INITDIALOG: return "WM_INITDIALOG";
    case WM_COMMAND: return "WM_COMMAND";
    case WM_SYSCOMMAND: return "WM_SYSCOMMAND";
    case WM_TIMER: return "WM_TIMER";
    case WM_HSCROLL: return "WM_HSCROLL";
    case WM_VSCROLL: return "WM_VSCROLL";
    case WM_INITMENU: return "WM_INITMENU";
    case WM_INITMENUPOPUP: return "WM_INITMENUPOPUP";
  //case WM_SYSTIMER: return "WM_SYSTIMER"; // Undocumented, used for caret blinks
    case WM_MENUSELECT: return "WM_MENUSELECT";
    case WM_MENUCHAR: return "WM_MENUCHAR";
    case WM_ENTERIDLE: return "WM_ENTERIDLE";
    case WM_MENURBUTTONUP: return "WM_MENURBUTTONUP";
    case WM_MENUDRAG: return "WM_MENUDRAG";
    case WM_MENUGETOBJECT: return "WM_MENUGETOBJECT";
    case WM_UNINITMENUPOPUP: return "WM_UNINITMENUPOPUP";
    case WM_MENUCOMMAND: return "WM_MENUCOMMAND";
    case WM_CHANGEUISTATE: return "WM_CHANGEUISTATE";
    case WM_UPDATEUISTATE: return "WM_UPDATEUISTATE";
    case WM_QUERYUISTATE: return "WM_QUERYUISTATE";
  //case WM_LBTRACKPOINT: return "WM_LBTRACKPOINT";
    case WM_CTLCOLORMSGBOX: return "WM_CTLCOLORMSGBOX";
    case WM_CTLCOLOREDIT: return "WM_CTLCOLOREDIT";
    case WM_CTLCOLORLISTBOX: return "WM_CTLCOLORLISTBOX";
    case WM_CTLCOLORBTN: return "WM_CTLCOLORBTN";
    case WM_CTLCOLORDLG: return "WM_CTLCOLORDLG";
    case WM_CTLCOLORSCROLLBAR: return "WM_CTLCOLORSCROLLBAR";
    case WM_CTLCOLORSTATIC: return "WM_CTLCOLORSTATIC";
    case CB_GETEDITSEL: return "CB_GETEDITSEL";
    case CB_LIMITTEXT: return "CB_LIMITTEXT";
    case CB_SETEDITSEL: return "CB_SETEDITSEL";
    case CB_ADDSTRING: return "CB_ADDSTRING";
    case CB_DELETESTRING: return "CB_DELETESTRING";
    case CB_DIR: return "CB_DIR";
    case CB_GETCOUNT: return "CB_GETCOUNT";
    case CB_GETCURSEL: return "CB_GETCURSEL";
    case CB_GETLBTEXT: return "CB_GETLBTEXT";
    case CB_GETLBTEXTLEN: return "CB_GETLBTEXTLEN";
    case CB_INSERTSTRING: return "CB_INSERTSTRING";
    case CB_RESETCONTENT: return "CB_RESETCONTENT";
    case CB_FINDSTRING: return "CB_FINDSTRING";
    case CB_SELECTSTRING: return "CB_SELECTSTRING";
    case CB_SETCURSEL: return "CB_SETCURSEL";
    case CB_SHOWDROPDOWN: return "CB_SHOWDROPDOWN";
    case CB_GETITEMDATA: return "CB_GETITEMDATA";
    case CB_SETITEMDATA: return "CB_SETITEMDATA";
    case CB_GETDROPPEDCONTROLRECT: return "CB_GETDROPPEDCONTROLRECT";
    case CB_SETITEMHEIGHT: return "CB_SETITEMHEIGHT";
    case CB_GETITEMHEIGHT: return "CB_GETITEMHEIGHT";
    case CB_SETEXTENDEDUI: return "CB_SETEXTENDEDUI";
    case CB_GETEXTENDEDUI: return "CB_GETEXTENDEDUI";
    case CB_GETDROPPEDSTATE: return "CB_GETDROPPEDSTATE";
    case CB_FINDSTRINGEXACT: return "CB_FINDSTRINGEXACT";
    case CB_SETLOCALE: return "CB_SETLOCALE";
    case CB_GETLOCALE: return "CB_GETLOCALE";
    case CB_GETTOPINDEX: return "CB_GETTOPINDEX";
    case CB_SETTOPINDEX: return "CB_SETTOPINDEX";
    case CB_GETHORIZONTALEXTENT: return "CB_GETHORIZONTALEXTENT";
    case CB_SETHORIZONTALEXTENT: return "CB_SETHORIZONTALEXTENT";
    case CB_GETDROPPEDWIDTH: return "CB_GETDROPPEDWIDTH";
    case CB_SETDROPPEDWIDTH: return "CB_SETDROPPEDWIDTH";
    case CB_INITSTORAGE: return "CB_INITSTORAGE";
  //case CB_MULTIPLEADDSTRING: return "CB_MULTIPLEADDSTRING";
    case CB_GETCOMBOBOXINFO: return "CB_GETCOMBOBOXINFO";
    case CB_MSGMAX: return "CB_MSGMAX";
  //case WM_MOUSEFIRST: return "WM_MOUSEFIRST"; // Alias for WM_MOUSEMOVE
    case WM_MOUSEMOVE: return "WM_MOUSEMOVE";
    case WM_LBUTTONDOWN: return "WM_LBUTTONDOWN";
    case WM_LBUTTONUP: return "WM_LBUTTONUP";
    case WM_LBUTTONDBLCLK: return "WM_LBUTTONDBLCLK";
    case WM_RBUTTONDOWN: return "WM_RBUTTONDOWN";
    case WM_RBUTTONUP: return "WM_RBUTTONUP";
    case WM_RBUTTONDBLCLK: return "WM_RBUTTONDBLCLK";
    case WM_MBUTTONDOWN: return "WM_MBUTTONDOWN";
    case WM_MBUTTONUP: return "WM_MBUTTONUP";
    case WM_MBUTTONDBLCLK: return "WM_MBUTTONDBLCLK";
    case WM_MOUSEWHEEL: return "WM_MOUSEWHEEL";
    case WM_XBUTTONDOWN: return "WM_XBUTTONDOWN";
    case WM_XBUTTONUP: return "WM_XBUTTONUP";
    case WM_XBUTTONDBLCLK: return "WM_XBUTTONDBLCLK";
    case WM_MOUSEHWHEEL: return "WM_MOUSEHWHEEL";
  //case WM_MOUSELAST: return "WM_MOUSELAST"; // Alias for WM_MOUSEHWHEEL
    case WM_PARENTNOTIFY: return "WM_PARENTNOTIFY";
    case WM_ENTERMENULOOP: return "WM_ENTERMENULOOP";
    case WM_EXITMENULOOP: return "WM_EXITMENULOOP";
    case WM_NEXTMENU: return "WM_NEXTMENU";
    case WM_SIZING: return "WM_SIZING";
    case WM_CAPTURECHANGED: return "WM_CAPTURECHANGED";
    case WM_MOVING: return "WM_MOVING";
    case WM_POWERBROADCAST: return "WM_POWERBROADCAST";
    case WM_DEVICECHANGE: return "WM_DEVICECHANGE";
    case WM_MDICREATE: return "WM_MDICREATE";
    case WM_MDIDESTROY: return "WM_MDIDESTROY";
    case WM_MDIACTIVATE: return "WM_MDIACTIVATE";
    case WM_MDIRESTORE: return "WM_MDIRESTORE";
    case WM_MDINEXT: return "WM_MDINEXT";
    case WM_MDIMAXIMIZE: return "WM_MDIMAXIMIZE";
    case WM_MDITILE: return "WM_MDITILE";
    case WM_MDICASCADE: return "WM_MDICASCADE";
    case WM_MDIICONARRANGE: return "WM_MDIICONARRANGE";
    case WM_MDIGETACTIVE: return "WM_MDIGETACTIVE";
    case WM_MDISETMENU: return "WM_MDISETMENU";
    case WM_ENTERSIZEMOVE: return "WM_ENTERSIZEMOVE";
    case WM_EXITSIZEMOVE: return "WM_EXITSIZEMOVE";
    case WM_DROPFILES: return "WM_DROPFILES";
    case WM_MDIREFRESHMENU: return "WM_MDIREFRESHMENU";
  //case WM_IME_REPORT: return "WM_IME_REPORT";
    case WM_IME_SETCONTEXT: return "WM_IME_SETCONTEXT";
    case WM_IME_NOTIFY: return "WM_IME_NOTIFY";
    case WM_IME_CONTROL: return "WM_IME_CONTROL";
    case WM_IME_COMPOSITIONFULL: return "WM_IME_COMPOSITIONFULL";
    case WM_IME_SELECT: return "WM_IME_SELECT";
    case WM_IME_CHAR: return "WM_IME_CHAR";
    case WM_IME_REQUEST: return "WM_IME_REQUEST";
  // case WM_IMEKEYDOWN: return "WM_IMEKEYDOWN";
    case WM_IME_KEYDOWN: return "WM_IME_KEYDOWN";
  //case WM_IMEKEYUP: return "WM_IMEKEYUP";
    case WM_IME_KEYUP: return "WM_IME_KEYUP";
    case WM_NCMOUSEHOVER: return "WM_NCMOUSEHOVER";
    case WM_MOUSEHOVER: return "WM_MOUSEHOVER";
    case WM_NCMOUSELEAVE: return "WM_NCMOUSELEAVE";
    case WM_MOUSELEAVE: return "WM_MOUSELEAVE";
    case WM_DPICHANGED: return "WM_DPICHANGED";
    case WM_DPICHANGED_BEFOREPARENT: return "WM_DPICHANGED_BEFOREPARENT";
    case WM_DPICHANGED_AFTERPARENT: return "WM_DPICHANGED_AFTERPARENT";
    case WM_GETDPISCALEDSIZE: return "WM_GETDPISCALEDSIZE";
    case WM_CUT: return "WM_CUT";
    case WM_COPY: return "WM_COPY";
    case WM_PASTE: return "WM_PASTE";
    case WM_CLEAR: return "WM_CLEAR";
    case WM_UNDO: return "WM_UNDO";
    case WM_RENDERFORMAT: return "WM_RENDERFORMAT";
    case WM_RENDERALLFORMATS: return "WM_RENDERALLFORMATS";
    case WM_DESTROYCLIPBOARD: return "WM_DESTROYCLIPBOARD";
    case WM_DRAWCLIPBOARD: return "WM_DRAWCLIPBOARD";
    case WM_PAINTCLIPBOARD: return "WM_PAINTCLIPBOARD";
    case WM_VSCROLLCLIPBOARD: return "WM_VSCROLLCLIPBOARD";
    case WM_SIZECLIPBOARD: return "WM_SIZECLIPBOARD";
    case WM_ASKCBFORMATNAME: return "WM_ASKCBFORMATNAME";
    case WM_CHANGECBCHAIN: return "WM_CHANGECBCHAIN";
    case WM_HSCROLLCLIPBOARD: return "WM_HSCROLLCLIPBOARD";
    case WM_QUERYNEWPALETTE: return "WM_QUERYNEWPALETTE";
    case WM_PALETTEISCHANGING: return "WM_PALETTEISCHANGING";
    case WM_PALETTECHANGED: return "WM_PALETTECHANGED";
    case WM_HOTKEY: return "WM_HOTKEY";
    case WM_PRINT: return "WM_PRINT";
    case WM_PRINTCLIENT: return "WM_PRINTCLIENT";
    case WM_APPCOMMAND: return "WM_APPCOMMAND";
    case WM_HANDHELDFIRST: return "WM_HANDHELDFIRST";
    case WM_HANDHELDLAST: return "WM_HANDHELDLAST";
    case WM_AFXFIRST: return "WM_AFXFIRST";
    case WM_AFXLAST: return "WM_AFXLAST";
    case WM_PENWINFIRST: return "WM_PENWINFIRST";
#if 0
    case WM_RCRESULT: return "WM_RCRESULT";
    case WM_HOOKRCRESULT: return "WM_HOOKRCRESULT";
    case WM_GLOBALRCCHANGE: return "WM_GLOBALRCCHANGE";
    case WM_PENMISCINFO: return "WM_PENMISCINFO";
    case WM_SKB: return "WM_SKB";
    case WM_HEDITCTL: return "WM_HEDITCTL";
    case WM_PENCTL: return "WM_PENCTL";
    case WM_PENMISC: return "WM_PENMISC";
    case WM_CTLINIT: return "WM_CTLINIT";
    case WM_PENEVENT: return "WM_PENEVENT";
#endif
    case WM_PENWINLAST: return "WM_PENWINLAST";
  // Some remaining reserved undefined system messages...
  // And then the end of the 0-1023 system messages (0 - (WM_USER-1)).

  //       0 - (WM_USER � 1)  Messages reserved for use by the system.
  // WM_USER -  0x7FFF        Integer messages for use by private window classes.
  //  WM_APP -  0xBFFF        Messages available for use by applications.
  //  0xC000 -  0xFFFF        String messages for use by applications.
  //          > 0xFFFF        Reserved by the system.
  //
  // https://learn.microsoft.com/en-us/windows/win32/winmsg/wm-app
    default:
    {
      if      (      0    <= msg && msg <= (WM_USER-1))
        return "SYSTEM UNKNOWN";

      else if ( WM_USER   <= msg && msg <= 0x7FFF)
        return std::format ("WM_USER+0x{:x}", (msg - WM_USER));

      else if ( WM_APP    <= msg && msg <= 0xBFFF)
        return std::format ( "WM_APP+0x{:x}", (msg - WM_APP));

      // https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-registerwindowmessagea
      else if ( 0xC000    <= msg && msg <= 0xFFFF)
      {
        if      (msg == SHELL_TASKBAR_RESTART)
          return "TaskbarCreated";
        else if (msg == SHELL_TASKBAR_BUTTON_CREATED)
          return "TaskbarButtonCreated";
        else
          return "APP WINDOW MESSAGE";
      }

      else
        return "SYSTEM RESERVED";
    }
  }

  return "UNKNOWN";
}