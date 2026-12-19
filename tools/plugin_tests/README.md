# Test packages for the plug-in installer

Special K plug-in files (`.skplugin`) that take SKIF's plug-in installer (`src\utility\skplugin.cpp`) down each of
its paths: installing, updating, leaving a plug-in for Special K, and refusing a package that is broken or not what
it claims to be.

* `packages\` holds them. Open them from Explorer (or `SKIF.exe "<file>"`), in the order of their numbers: some of
  them test what happens to a copy that an earlier one installed.
* `make_packages.ps1` makes them again (see below).
* `remove_installed.ps1` removes what they installed, or left in Special K's plug-in inbox.

The plug-ins hold no DLL, and their `plugin.json` names none, so Special K has nothing to load from them. Their
names start with `SKIF_Test_`. They are for NieR:Automata from Steam and Xbox (as FAR is), unless made for other
games (see below).

The window shows what it does; its details (the button left of the window buttons) show each step, and so does
`SKIF_plugin.log`, next to `SKIF.log`.

## The packages

| File | What it is | What SKIF should do |
|---|---|---|
| `01-pointer` | A pointer (a `plugin.json` alone) for `SKIF_Test_Game` | Copies it into the plug-in inbox (`PlugIns\Inbox\SKIF_Test_Game.skplugin`) without asking, and says that Special K asks to install it when the game starts |
| `02-signed` | `SKIF_Test_Game` 1.0.0, signed with test key A, with a file in a folder | Asks once, for each copy of the game and the folder it goes into, and shows it as signed. Installs it into `Profiles\<game>\PlugIns\SKIF_Test_Game` (`data\config.ini` included), and removes the copy that 01 left in the inbox |
| `03-signed-update` | 1.1.0, the same key, with a file more | After 02: "Already installed … signed with the same key: replacing it". Installs over it |
| `04-other-key` | The same plug-in, signed with test key B | After 02: refuses it, as the copy installed is signed with another key |
| `05-unsigned-over-signed` | The same plug-in, unsigned | After 02: refuses it, as the copy installed is signed |
| `06-unsigned` | `SKIF_Test_Unsigned`, unsigned | Asks, warning that nothing ties it to its publisher. Installs it |
| `07-signed-over-unsigned` | `SKIF_Test_Unsigned`, signed with key A | After 06: "Already installed … (unsigned): replacing it". Installs over it |
| `08-by-executable` | `SKIF_Test_Exe`, for whichever game has `NieRAutomata.exe` | Finds every game of the library with that executable, of any store (a custom entry of the game included) |
| `09-every-game` | `SKIF_Test_Global`, for every game | Installs it into `PlugIns\ThirdParty\SKIF_Test_Global`, and says to turn it on for a game in Special K's control panel |
| `10-unicode` | `SKIF_Test_Unicode`: a Japanese title and publisher, Japanese and Greek file names | Shows them. The details show the lines with Japanese in SKIF's own font (Consolas lacks it), and the rest in Consolas. The file names (UTF-8 in `files.sha256`) match |
| `11-many-files` | `SKIF_Test_Many`: 120 files in 12 folders | A long details log. Installs them all |
| `12-game-not-in-library` | `SKIF_Test_Missing`, for Steam app 1 | Says that SKIF found none of its games, and leaves it in the inbox |
| `13-executable-not-found` | `SKIF_Test_NoExe`, for the first game, but with an executable it does not have | "Not \<game\>: it has none of the executables" in the details. Leaves it in the inbox, as 12 |
| `14-no-games-named` | `SKIF_Test_NoGames`, for a game, but naming none | Leaves it in the inbox, as ready to install |
| `15-not-a-plugin` | A text file | Copies it into the inbox under its own name, and says that it is ready to install (the details warn that it is not a valid `plugin.json`) |
| `16-empty-file` | An empty file | An error: "The Special K plug-in file could not be found" |
| `17-broken-archive` | A 7z whose header has a wrong checksum | An error: it is not a valid 7z archive |
| `18-damaged-file` | A 7z with a file whose checksum is wrong | An error: it cannot be unpacked (`readme.txt`) |
| `19-no-plugin-json` | No `plugin.json` | An error: it has no valid `plugin.json` |
| `20-bad-name` | `plugin.json` names it `SKIF Test/Bad` (not a folder name) | An error: it has no valid `plugin.json` |
| `21-outside-folder` | A file named `../SKIF_Test_Escape.txt` | An error: the package holds a file outside its own folder |
| `22-absolute-path` | A file named `C:/SKIF_Test_Escape.txt` | The same error |
| `23-root-path` | A file named `/SKIF_Test_Escape.txt` (from the root of the drive, as an archive made on Linux can hold) | The same error |
| `24-bad-signature` | Signed with key B, while `plugin.json` names key A | An error: the signature does not match its signing key |
| `25-tampered-file` | `readme.txt` changed once it was signed | An error: `readme.txt` does not match `files.sha256` |
| `26-unlisted-file` | A file added once it was signed | An error: the package holds files that `files.sha256` does not list |
| `27-no-signature` | Signed, but without `files.sig` | An error: the package has no `files.sha256` / `files.sig` |
| `28-listed-file-missing` | `files.sha256` lists a file the package does not hold | An error: `data/missing.txt` does not match `files.sha256` |
| `29-large` | Only with `-Large`: 256 MB (ignored by git) | The window while a package takes a while to unpack and check |

## What else to try

* Open a package while SKIF runs: it opens a window of its own, next to the mouse cursor, and SKIF itself stays as
  it is. Start SKIF while that window is open: SKIF comes up, not the plug-in's window.
* Open several at once (select them in Explorer, and press Enter): a window for each.
* Close the window while it asks: that answers no, and nothing is left in `%TEMP%\SKIF-PlugIn-*`.
* A game with a local install of Special K (in the game's folder): the plug-in goes into the game's `PlugIns`
  folder ("(local Special K)" after the game's name). `remove_installed.ps1` does not look there.
* The details: switch to them and back, while it asks ("Waiting for your answer" goes back to the question), and
  copy them.

## Cleaning up

```powershell
powershell -ExecutionPolicy Bypass -File tools\plugin_tests\remove_installed.ps1 -WhatIf
powershell -ExecutionPolicy Bypass -File tools\plugin_tests\remove_installed.ps1
```

It removes the `SKIF_Test_*` plug-ins from the profiles and `PlugIns\ThirdParty`, what the tests left in the
inbox, and `SKIF_Test_Escape.txt` where a package that reaches outside its folder would write it. It finds Special
K's folder from a running SKIF, or else uses `Documents\My Mods\SpecialK`; give it with `-SpecialK` otherwise.

## Making them again

```powershell
powershell -ExecutionPolicy Bypass -File tools\plugin_tests\make_packages.ps1
powershell -ExecutionPolicy Bypass -File tools\plugin_tests\make_packages.ps1 -Games steam:1245620 -Exe eldenring.exe -Large
```

`-Games` takes the games of the game plug-ins as `store:ID`: SKIF's store (`steam`, `xbox`, `epic`, `gog`, `ea`,
`ubisoft`, `itch`, `custom`) and the ID SKIF keys the game by (the Steam app ID, the Xbox package name, ...).
`-Exe` is an executable of one of them, for 08.

The script writes the 7z archives itself (uncompressed), so it needs nothing but PowerShell, and it can write what
no archiver would. It signs them as Special K does: `files.sha256` lists each file with its SHA-256, and
`files.sig` is the ECDSA P-256 signature of the SHA-256 of `files.sha256`, by the key whose public half is
`update.signing_key` in `plugin.json`.

The test keys are in `keys\`, made the first time. They are for testing only (anyone can sign with them). With
new keys, copies installed by packages made before count as another publisher's: remove them first.
