<#
.SYNOPSIS
  Makes Special K plug-in files (.skplugin) that test each way SKIF's plug-in installer (src\utility\skplugin.cpp)
  can go: installing, updating, leaving a plug-in for Special K, and refusing a package that is broken or not what
  it claims to be.

.DESCRIPTION
  Writes one file per scenario to packages\ (README.md lists them, with what SKIF should do). Open them from
  Explorer, or with SKIF.exe "<file>", in the order of their numbers: some test what happens to a copy that an
  earlier one installed.

  The 7z archives are written by this script, uncompressed (the Copy method, which SKIF's LZMA SDK reads), so it
  needs nothing else, and it can write what no archiver would: names outside the package's folder, and wrong
  checksums. Signed packages are signed as Special K signs them: files.sha256 lists every file of the package with
  its SHA-256, and files.sig is the ECDSA P-256 signature (r and s, base64) of the SHA-256 of files.sha256, made
  with the key whose public half (X and Y, base64) is plugin.json's update.signing_key.

  The test keys are kept in keys\, made the first time. They are for testing only: they are no secret, so a
  package signed with one proves nothing.

  The plug-ins hold no DLL (and plugin.json names none), so Special K has nothing to load from them. Their names
  start with SKIF_Test_, and remove_installed.ps1 removes them (and what the tests leave in the plug-in inbox).

  Needs nothing but Windows PowerShell 5.1 (included in Windows) or PowerShell 7.

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File tools\plugin_tests\make_packages.ps1

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File tools\plugin_tests\make_packages.ps1 -Games steam:1245620 -Exe eldenring.exe -Large
#>

[CmdletBinding()]
param (
  # The games the game plug-ins are for, as store:ID, with SKIF's store names (steam, xbox, epic, gog, ea, ubisoft,
  #   itch, custom) and the ID SKIF keys a game by (Steam app ID, Xbox package name, Epic AppName, ...). The first
  #   one is also used by the package whose executable is not found. Default: NieR:Automata from Steam and Xbox
  [string[]] $Games = @('steam:524220', 'xbox:39EA002F.NieRAutomataPC'),

  # The file name of an executable of one of those games, for the package that finds its game by executable
  [string] $Exe = 'NieRAutomata.exe',

  # Also make a large package (256 MB, ignored by git), to see the window while a package takes a while to check
  [switch] $Large
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$here     = $PSScriptRoot
$keys     = Join-Path $here 'keys'
$packages = Join-Path $here 'packages'

$utf8     = New-Object System.Text.UTF8Encoding $false
$sha256   = [System.Security.Cryptography.SHA256]::Create()
$curve    = [System.Security.Cryptography.ECCurve+NamedCurves]::nistP256


###########################################################################
# 7z: uncompressed, a folder (with the Copy coder) and a CRC for each file
###########################################################################

if (-not ('SkifTest7z' -as [type])) {
  Add-Type -Language CSharp -TypeDefinition @'
using System;
using System.IO;
using System.Text;

public static class SkifTest7z
{
  static readonly uint[] table = MakeTable ();

  static uint[] MakeTable ()
  {
    uint[] t = new uint[256];

    for (uint i = 0; i < 256; i++)
    {
      uint c = i;

      for (int k = 0; k < 8; k++)
        c = ((c & 1) != 0) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);

      t[i] = c;
    }

    return t;
  }

  public static uint Crc (byte[] data)
  {
    uint c = 0xFFFFFFFFu;

    for (int i = 0; i < data.Length; i++)
      c = table[(c ^ data[i]) & 0xFF] ^ (c >> 8);

    return c ^ 0xFFFFFFFFu;
  }

  // 7z's variable-length number: the leading 1 bits of the first byte count the bytes that follow (little-endian)
  static void Number (Stream s, ulong value)
  {
    byte first = 0;
    byte mask  = 0x80;
    int  i;

    for (i = 0; i < 8; i++)
    {
      if (value < (1UL << (7 * (i + 1))))
      {
        first |= (byte)(value >> (8 * i));
        break;
      }

      first |= mask;
      mask >>= 1;
    }

    s.WriteByte (first);

    for (; i > 0; i--)
    {
      s.WriteByte ((byte)value);
      value >>= 8;
    }
  }

  static void Le32 (Stream s, uint  v) { for (int i = 0; i < 4; i++) { s.WriteByte ((byte)v); v >>= 8; } }
  static void Le64 (Stream s, ulong v) { for (int i = 0; i < 8; i++) { s.WriteByte ((byte)v); v >>= 8; } }

  // names [i]: stored as given; datas [i]: its contents, not empty. brokenHeader: a wrong checksum of the header;
  //   brokenFile: the index of a file whose checksum is wrong (-1: none)
  public static void Write (string path, string[] names, byte[][] datas, bool brokenHeader, int brokenFile)
  {
    int n = names.Length;

    MemoryStream h = new MemoryStream ();

    h.WriteByte (0x01);                  // Header
    h.WriteByte (0x04);                  //   MainStreamsInfo
    h.WriteByte (0x06);                  //     PackInfo
    Number (h, 0);                       //       Pack position
    Number (h, (ulong)n);                //       Pack streams
    h.WriteByte (0x09);                  //       Size
    foreach (byte[] d in datas)
      Number (h, (ulong)d.Length);
    h.WriteByte (0x00);                  //     End
    h.WriteByte (0x07);                  //     UnpackInfo
    h.WriteByte (0x0B);                  //       Folder
    Number (h, (ulong)n);                //       Folders
    h.WriteByte (0x00);                  //       Not external
    for (int i = 0; i < n; i++)
    {
      Number (h, 1);                     //       Coders
      h.WriteByte (0x01);                //         An ID of 1 byte, one stream in and out, no properties
      h.WriteByte (0x00);                //         Copy
    }
    h.WriteByte (0x0C);                  //       CodersUnpackSize
    foreach (byte[] d in datas)
      Number (h, (ulong)d.Length);
    h.WriteByte (0x00);                  //     End
    h.WriteByte (0x08);                  //     SubStreamsInfo (one stream in each folder)
    h.WriteByte (0x0A);                  //       CRC
    h.WriteByte (0x01);                  //       All defined
    for (int i = 0; i < n; i++)
      Le32 (h, Crc (datas[i]) ^ ((i == brokenFile) ? 1u : 0u));
    h.WriteByte (0x00);                  //     End
    h.WriteByte (0x00);                  //   End
    h.WriteByte (0x05);                  //   FilesInfo
    Number (h, (ulong)n);

    MemoryStream names16 = new MemoryStream ();
    foreach (string name in names)
    {
      byte[] b = Encoding.Unicode.GetBytes (name);
      names16.Write (b, 0, b.Length);
      names16.WriteByte (0);
      names16.WriteByte (0);
    }

    h.WriteByte (0x11);                  //     Name
    Number (h, (ulong)names16.Length + 1);
    h.WriteByte (0x00);                  //     Not external
    names16.WriteTo (h);
    h.WriteByte (0x00);                  //   End
    h.WriteByte (0x00);                  // End

    byte[] header = h.ToArray ();
    long   packed = 0;
    foreach (byte[] d in datas)
      packed += d.Length;

    MemoryStream start = new MemoryStream ();
    Le64 (start, (ulong)packed);         // Where the header is, after the start header
    Le64 (start, (ulong)header.Length);
    Le32 (start, Crc (header) ^ (brokenHeader ? 1u : 0u));
    byte[] startHeader = start.ToArray ();

    using (FileStream o = new FileStream (path, FileMode.Create, FileAccess.Write))
    {
      o.Write (new byte[] { (byte)'7', (byte)'z', 0xBC, 0xAF, 0x27, 0x1C, 0x00, 0x04 }, 0, 8);
      Le32 (o, Crc (startHeader));
      o.Write (startHeader, 0, startHeader.Length);
      foreach (byte[] d in datas)
        o.Write (d, 0, d.Length);
      o.Write (header, 0, header.Length);
    }
  }
}
'@
}


###########################################################################
# Helpers
###########################################################################

function ConvertTo-Utf8 ([string] $Text)
{
  return ,([byte[]] $script:utf8.GetBytes($Text))
}

function ConvertFrom-CodePoint ([int[]] $Codes)
{
  return (-join ($Codes | ForEach-Object { [char] $_ }))
}

function Get-Sha256Hex ([byte[]] $Data)
{
  return [BitConverter]::ToString($script:sha256.ComputeHash($Data)).Replace('-', '').ToLowerInvariant()
}

# A test key, made the first time; .Public is plugin.json's signing_key
function Get-TestKey ([string] $Name)
{
  $file = Join-Path $script:keys "$Name.json"

  if (-not (Test-Path $file)) {
    $new = [System.Security.Cryptography.ECDsa]::Create($script:curve)
    $p   = $new.ExportParameters($true)

    $json = [ordered]@{
      note = 'A key to sign the test packages of SKIF with. For testing only: it is no secret.'
      d    = [Convert]::ToBase64String($p.D)
      x    = [Convert]::ToBase64String($p.Q.X)
      y    = [Convert]::ToBase64String($p.Q.Y)
    } | ConvertTo-Json

    New-Item -ItemType Directory -Force $script:keys | Out-Null
    [System.IO.File]::WriteAllText($file, $json + "`n", $script:utf8)
    Write-Host "Made the test key $file"
  }

  $saved = Get-Content -Raw $file | ConvertFrom-Json

  $q   = New-Object System.Security.Cryptography.ECPoint
  $q.X = [Convert]::FromBase64String($saved.x)
  $q.Y = [Convert]::FromBase64String($saved.y)

  $p       = New-Object System.Security.Cryptography.ECParameters
  $p.Curve = $script:curve
  $p.D     = [Convert]::FromBase64String($saved.d)
  $p.Q     = $q

  return [pscustomobject] @{
    Name   = $Name
    Ecdsa  = [System.Security.Cryptography.ECDsa]::Create($p)
    Public = [Convert]::ToBase64String([byte[]] ($q.X + $q.Y))
  }
}

# plugin.json. Scope: game (the games given) or global (every game); Key: its signing_key (none: unsigned)
function New-Manifest
{
  param (
    [string] $Name,
    [string] $Title,
    [string] $Scope     = 'game',
    [object[]] $For     = $null,
    $Key                = $null,
    [string] $Version   = '1.0.0',
    [string] $Publisher = 'SKIF tests'
  )

  $m = [ordered]@{
    name      = $Name
    title     = $Title
    publisher = $Publisher
    scope     = $Scope
  }

  if ($null -ne $For) {
    $m.games = @($For)
  }

  $m.version = $Version
  $m.update  = [ordered]@{ manifest = 'https://example.invalid/skif-tests/version.ini' }

  if ($null -ne $Key) {
    $m.update.signing_key = $Key.Public
  }

  return ,(ConvertTo-Utf8 (($m | ConvertTo-Json -Depth 5) + "`n"))
}

function Get-Readme ([string] $What)
{
  return ,(ConvertTo-Utf8 ("A test plug-in of SKIF: $What`r`n`r`n" +
                           "It does nothing: it has no DLL. tools\plugin_tests\remove_installed.ps1 removes it.`r`n"))
}

# The games of -Games, as plugin.json lists them
function Get-GameList
{
  foreach ($game in $script:Games) {
    $store, $id = $game -split ':', 2

    if (-not $id) {
      throw "-Games takes store:ID, not $game"
    }

    [ordered]@{ platform = $store; id = $id }
  }
}

# Writes a package. Files: path in the package -> contents. Key: signs it (files.sha256, files.sig).
#   The rest breaks it: SignWith signs it with another key than the one plugin.json names; After: files changed or
#   added once it is signed; ListMissing: a file files.sha256 lists, which the package does not hold; NoSignature:
#   no files.sig; BrokenHeader: a wrong checksum of the 7z's header; BrokenFile: a file whose checksum is wrong
function Write-Package
{
  param (
    [string] $File,
    [System.Collections.Specialized.OrderedDictionary] $Files,
    $Key                = $null,
    $SignWith           = $null,
    [System.Collections.Specialized.OrderedDictionary] $After = $null,
    [string] $ListMissing,
    [switch] $NoSignature,
    [switch] $BrokenHeader,
    [string] $BrokenFile
  )

  $entries = [ordered]@{}

  foreach ($path in $Files.Keys) {
    $entries[$path] = $Files[$path]
  }

  if ($null -ne $Key) {
    $list = New-Object System.Text.StringBuilder

    foreach ($path in $Files.Keys) {
      [void] $list.Append((Get-Sha256Hex $Files[$path]) + '  ' + ($path -replace '\\', '/') + "`n")
    }

    if ($ListMissing) {
      [void] $list.Append((Get-Sha256Hex (ConvertTo-Utf8 'missing')) + '  ' + ($ListMissing -replace '\\', '/') + "`n")
    }

    $listBytes = ConvertTo-Utf8 $list.ToString()
    $entries['files.sha256'] = $listBytes

    if (-not $NoSignature) {
      $signer = $Key
      if ($null -ne $SignWith) { $signer = $SignWith }

      $signature = $signer.Ecdsa.SignHash($script:sha256.ComputeHash($listBytes))
      $entries['files.sig'] = ConvertTo-Utf8 ([Convert]::ToBase64String($signature) + "`n")
    }
  }

  if ($null -ne $After) {
    foreach ($path in $After.Keys) {
      $entries[$path] = $After[$path]
    }
  }

  # 7z separates folders with /, as archivers write and read it (SKIF, on Windows, takes \ as well)
  $paths = [string[]] @($entries.Keys)
  $names = [string[]] @($paths | ForEach-Object { $_ -replace '\\', '/' })
  $datas = New-Object 'byte[][]' $names.Count

  for ($i = 0; $i -lt $names.Count; $i++) {
    $datas[$i] = [byte[]] $entries[$paths[$i]]

    if ($datas[$i].Length -eq 0) {
      throw "$File`: $($names[$i]) is empty (this script writes no empty files)"
    }
  }

  $brokenIndex = -1
  if ($BrokenFile) { $brokenIndex = [Array]::IndexOf($names, $BrokenFile) }

  $path = Join-Path $script:packages $File
  [SkifTest7z]::Write($path, $names, $datas, $BrokenHeader.IsPresent, $brokenIndex)

  Write-Host ('  {0,-34} {1,10:N0} bytes' -f $File, (Get-Item $path).Length)
}

# A file that is not a 7z (a pointer, or not a plug-in at all)
function Write-Plain ([string] $File, [byte[]] $Data)
{
  $path = Join-Path $script:packages $File
  [System.IO.File]::WriteAllBytes($path, $Data)

  Write-Host ('  {0,-34} {1,10:N0} bytes' -f $File, $Data.Length)
}


###########################################################################
# The packages
###########################################################################

$keyA = Get-TestKey 'test_key_a'
$keyB = Get-TestKey 'test_key_b'

New-Item -ItemType Directory -Force $packages | Out-Null
Get-ChildItem $packages -Filter '*.skplugin' | Remove-Item

$forGames = @(Get-GameList)
$first    = $forGames[0]

Write-Host "Writing the packages to $packages"

# Installing, and updating what is installed (SKIF_Test_Game, in the order of the numbers)

Write-Plain '01-pointer.skplugin' (New-Manifest 'SKIF_Test_Game' 'SKIF Test: Game' -For $forGames -Key $keyA -Version '0.9.0')

Write-Package '02-signed.skplugin' -Key $keyA -Files ([ordered]@{
  'plugin.json'     = New-Manifest 'SKIF_Test_Game' 'SKIF Test: Game' -For $forGames -Key $keyA
  'readme.txt'      = Get-Readme 'signed, for the games of the test (version 1.0.0).'
  'data\config.ini' = ConvertTo-Utf8 "[SKIF.Test]`r`nVersion=1.0.0`r`n"
})

Write-Package '03-signed-update.skplugin' -Key $keyA -Files ([ordered]@{
  'plugin.json'     = New-Manifest 'SKIF_Test_Game' 'SKIF Test: Game' -For $forGames -Key $keyA -Version '1.1.0'
  'readme.txt'      = Get-Readme 'signed, for the games of the test (version 1.1.0, an update).'
  'data\config.ini' = ConvertTo-Utf8 "[SKIF.Test]`r`nVersion=1.1.0`r`n"
  'data\new.txt'    = ConvertTo-Utf8 "A file that version 1.1.0 adds.`r`n"
})

Write-Package '04-other-key.skplugin' -Key $keyB -Files ([ordered]@{
  'plugin.json'     = New-Manifest 'SKIF_Test_Game' 'SKIF Test: Game' -For $forGames -Key $keyB -Version '1.2.0'
  'readme.txt'      = Get-Readme 'the same plug-in, signed with another key (as by someone else).'
})

Write-Package '05-unsigned-over-signed.skplugin' -Files ([ordered]@{
  'plugin.json'     = New-Manifest 'SKIF_Test_Game' 'SKIF Test: Game' -For $forGames -Version '1.3.0'
  'readme.txt'      = Get-Readme 'the same plug-in, unsigned.'
})

Write-Package '06-unsigned.skplugin' -Files ([ordered]@{
  'plugin.json'     = New-Manifest 'SKIF_Test_Unsigned' 'SKIF Test: Unsigned' -For $forGames
  'readme.txt'      = Get-Readme 'unsigned.'
})

Write-Package '07-signed-over-unsigned.skplugin' -Key $keyA -Files ([ordered]@{
  'plugin.json'     = New-Manifest 'SKIF_Test_Unsigned' 'SKIF Test: Unsigned' -For $forGames -Key $keyA -Version '1.1.0'
  'readme.txt'      = Get-Readme 'the unsigned plug-in, now signed.'
})

Write-Package '08-by-executable.skplugin' -Key $keyA -Files ([ordered]@{
  'plugin.json'     = New-Manifest 'SKIF_Test_Exe' 'SKIF Test: By executable' -For @([ordered]@{ exe = $Exe }) -Key $keyA
  'readme.txt'      = Get-Readme "for whichever game has $Exe (any store)."
})

Write-Package '09-every-game.skplugin' -Key $keyA -Files ([ordered]@{
  'plugin.json'     = New-Manifest 'SKIF_Test_Global' 'SKIF Test: Every game' -Scope 'global' -Key $keyA
  'readme.txt'      = Get-Readme 'for every game (PlugIns\ThirdParty).'
})

# Japanese (which Consolas lacks, so the details show it in SKIF's own font) and Greek (which it has)
$japanese = ConvertFrom-CodePoint @(0x30C6, 0x30B9, 0x30C8, 0x7528, 0x30D7, 0x30E9, 0x30B0, 0x30A4, 0x30F3) # Test plug-in
$katakana = ConvertFrom-CodePoint @(0x30B9, 0x30DA, 0x30B7, 0x30E3, 0x30EB)                                 # Special
$data     = ConvertFrom-CodePoint @(0x30C7, 0x30FC, 0x30BF)                                                 # Data
$greek    = ConvertFrom-CodePoint @(0x0395, 0x03BB, 0x03BB, 0x03B7, 0x03BD, 0x03B9, 0x03BA, 0x03AC)         # Greek

Write-Package '10-unicode.skplugin' -Key $keyA -Files ([ordered]@{
  'plugin.json'     = New-Manifest 'SKIF_Test_Unicode' "$japanese (SKIF Test)" -For $forGames -Key $keyA -Publisher "${katakana}K"
  'readme.txt'      = Get-Readme 'with a title, publisher and file names that are not Latin.'
  "data\$data.txt"  = ConvertTo-Utf8 "$japanese`r`n"
  "data\$greek.txt" = ConvertTo-Utf8 "$greek`r`n"
})

$many = [ordered]@{
  'plugin.json'     = New-Manifest 'SKIF_Test_Many' 'SKIF Test: Many files' -For $forGames -Key $keyA
}
for ($set = 1; $set -le 12; $set++) {
  for ($n = 1; $n -le 10; $n++) {
    $many[('data\set{0:D2}\file{1:D2}.txt' -f $set, $n)] = ConvertTo-Utf8 ("Set $set, file $n`r`n")
  }
}
Write-Package '11-many-files.skplugin' -Key $keyA -Files $many

# Left for Special K: in its plug-in inbox

Write-Package '12-game-not-in-library.skplugin' -Key $keyA -Files ([ordered]@{
  'plugin.json'     = New-Manifest 'SKIF_Test_Missing' 'SKIF Test: Game not in the library' -For @([ordered]@{ platform = 'steam'; id = '1' }) -Key $keyA
  'readme.txt'      = Get-Readme 'for a game that is in no library (Steam app 1).'
})

Write-Package '13-executable-not-found.skplugin' -Key $keyA -Files ([ordered]@{
  'plugin.json'     = New-Manifest 'SKIF_Test_NoExe' 'SKIF Test: Executable not found' -Key $keyA `
                        -For @([ordered]@{ platform = $first.platform; id = $first.id; exe = 'SKIF_Test_NotTheGame.exe' })
  'readme.txt'      = Get-Readme 'for a game of the library, but an executable it does not have.'
})

Write-Package '14-no-games-named.skplugin' -Key $keyA -Files ([ordered]@{
  'plugin.json'     = New-Manifest 'SKIF_Test_NoGames' 'SKIF Test: No games named' -Key $keyA
  'readme.txt'      = Get-Readme 'for a game, but naming none.'
})

# Not a plug-in, or broken

Write-Plain '15-not-a-plugin.skplugin' (ConvertTo-Utf8 "This is not a Special K plug-in.`r`n")
Write-Plain '16-empty-file.skplugin'   ([byte[]] @())

$plain = [ordered]@{
  'plugin.json'     = New-Manifest 'SKIF_Test_Broken' 'SKIF Test: Broken' -For $forGames
  'readme.txt'      = Get-Readme 'broken on purpose.'
}

Write-Package '17-broken-archive.skplugin' -Files $plain -BrokenHeader
Write-Package '18-damaged-file.skplugin'   -Files $plain -BrokenFile 'readme.txt'

Write-Package '19-no-plugin-json.skplugin' -Files ([ordered]@{
  'readme.txt'      = Get-Readme 'with no plugin.json.'
})

Write-Package '20-bad-name.skplugin' -Files ([ordered]@{
  'plugin.json'     = New-Manifest 'SKIF Test/Bad' 'SKIF Test: Bad name' -For $forGames
  'readme.txt'      = Get-Readme 'with a name that is not a folder name.'
})

$escape = ConvertTo-Utf8 "If you can read this outside of a SKIF-PlugIn-* folder of the temporary folder, SKIF wrote a file of a package outside the folder it unpacks it into.`r`n"

# Names outside the folder it is unpacked into: up from it, with a drive, and from the root (of the drive it is on)
Write-Package '21-outside-folder.skplugin' -Files ([ordered]@{
  'plugin.json'                = $plain['plugin.json']
  '../SKIF_Test_Escape.txt'    = $escape
})

Write-Package '22-absolute-path.skplugin' -Files ([ordered]@{
  'plugin.json'                = $plain['plugin.json']
  'C:/SKIF_Test_Escape.txt'    = $escape
})

Write-Package '23-root-path.skplugin' -Files ([ordered]@{
  'plugin.json'                = $plain['plugin.json']
  '/SKIF_Test_Escape.txt'      = $escape
})

$signedBroken = [ordered]@{
  'plugin.json'     = New-Manifest 'SKIF_Test_Broken' 'SKIF Test: Broken' -For $forGames -Key $keyA
  'readme.txt'      = Get-Readme 'signed, and broken on purpose.'
}

Write-Package '24-bad-signature.skplugin'      -Files $signedBroken -Key $keyA -SignWith $keyB
Write-Package '25-tampered-file.skplugin'      -Files $signedBroken -Key $keyA -After ([ordered]@{ 'readme.txt' = Get-Readme 'changed once it was signed.' })
Write-Package '26-unlisted-file.skplugin'      -Files $signedBroken -Key $keyA -After ([ordered]@{ 'extra.txt'  = Get-Readme 'added once it was signed.' })
Write-Package '27-no-signature.skplugin'       -Files $signedBroken -Key $keyA -NoSignature
Write-Package '28-listed-file-missing.skplugin' -Files $signedBroken -Key $keyA -ListMissing 'data\missing.txt'

if ($Large) {
  $big = New-Object byte[] (256MB)
  (New-Object System.Random 1).NextBytes($big)

  Write-Package '29-large.skplugin' -Key $keyA -Files ([ordered]@{
    'plugin.json'     = New-Manifest 'SKIF_Test_Large' 'SKIF Test: Large' -For $forGames -Key $keyA
    'readme.txt'      = Get-Readme 'large (256 MB), to see the window while it is checked.'
    'data\large.bin'  = $big
  })
}

Write-Host 'Done. README.md says what SKIF should do with each.'
