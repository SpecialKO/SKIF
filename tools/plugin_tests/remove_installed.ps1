<#
.SYNOPSIS
  Removes what the test packages of make_packages.ps1 installed, or left for Special K.

.DESCRIPTION
  Removes, from the folder where SKIF keeps Special K's data:

    * The test plug-ins (named SKIF_Test_*) in the PlugIns folder of each game's profile, and in PlugIns\ThirdParty.
    * What the tests left in the plug-in inbox (PlugIns\Inbox): SKIF_Test_*.skplugin, and copies of the test
      files themselves (a file that is not a plug-in is left there under its own name).

  And the files the packages that reach outside their folder would write, if SKIF let them (SKIF_Test_Escape.txt
  in the temporary folder, and at the root of its drive).

  A plug-in installed into a game's own folder (for a game with a local install of Special K) is not found here:
  remove its PlugIns\SKIF_Test_* folder there.

  The folder is the one SKIF runs from, when it can write there, or else Documents\My Mods\SpecialK. Found from a
  running SKIF, else that last one; or give it with -SpecialK. Use -WhatIf to see what would be removed.

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File tools\plugin_tests\remove_installed.ps1 -WhatIf

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File tools\plugin_tests\remove_installed.ps1 -SpecialK "D:\Games\Special K"
#>

[CmdletBinding(SupportsShouldProcess = $true)]
param (
  # The folder where SKIF keeps Special K's data (its Profiles and PlugIns folders)
  [string] $SpecialK
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

if (-not $SpecialK) {
  $running = Get-Process -Name 'SKIF' -ErrorAction SilentlyContinue | Where-Object { $_.Path } | Select-Object -First 1

  if ($null -ne $running -and (Test-Path (Join-Path (Split-Path $running.Path) 'Profiles'))) {
    $SpecialK = Split-Path $running.Path
  }
  else {
    $SpecialK = Join-Path ([Environment]::GetFolderPath('MyDocuments')) 'My Mods\SpecialK'
  }
}

if (-not (Test-Path $SpecialK)) {
  throw "Special K's folder was not found: $SpecialK (give it with -SpecialK)"
}

Write-Host "Special K's folder: $SpecialK"

$found = New-Object System.Collections.Generic.List[string]

# The test plug-ins, in the profiles and for every game
foreach ($pattern in @('Profiles\*\PlugIns\SKIF_Test_*', 'PlugIns\ThirdParty\SKIF_Test_*')) {
  Get-ChildItem -Path (Join-Path $SpecialK $pattern) -Directory -ErrorAction SilentlyContinue |
    ForEach-Object { $found.Add($_.FullName) }
}

# What waits in the inbox: the test plug-ins, and copies of the test files (named as in packages\)
$inbox = Join-Path $SpecialK 'PlugIns\Inbox'

if (Test-Path $inbox) {
  $testFiles = @(Get-ChildItem (Join-Path $PSScriptRoot 'packages') -Filter '*.skplugin' -ErrorAction SilentlyContinue |
                   ForEach-Object { $_.Name })

  Get-ChildItem $inbox -File | Where-Object { $_.Name -like 'SKIF_Test_*' -or $testFiles -contains $_.Name } |
    ForEach-Object { $found.Add($_.FullName) }
}

# What a package that reaches outside its folder would have written
$temp = [System.IO.Path]::GetTempPath()

foreach ($escape in @((Join-Path $temp 'SKIF_Test_Escape.txt'),
                      (Join-Path ([System.IO.Path]::GetPathRoot($temp)) 'SKIF_Test_Escape.txt'),
                      'C:\SKIF_Test_Escape.txt')) {
  if ((Test-Path $escape) -and -not $found.Contains($escape)) {
    $found.Add($escape)
  }
}

if ($found.Count -eq 0) {
  Write-Host 'Nothing of the tests was found.'
  return
}

foreach ($path in $found) {
  if ($PSCmdlet.ShouldProcess($path, 'Remove')) {
    Remove-Item -LiteralPath $path -Recurse -Force
    Write-Host "Removed $path"
  }
}
