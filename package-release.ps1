<#
.SYNOPSIS
  Packs the built mod into two zips in dist\, one per loader.

.DESCRIPTION
  Run build-release.ps1 -Package; it builds and checks the DLLs first. The version comes from
  assets\mod.json.

    Enshrouded-Minimap-Plus-v<version>-shroudtopia.zip   mods/minimap_mod/... for the game folder
    Enshrouded-Minimap-Plus-v<version>-esl.zip           esl.mod.json in the root, for the Enshrouded
                                                         Modloader. The manifest is made from
                                                         packaging\esl.mod.template.json, the
                                                         version and the hashes of all files.

  Both hold the same DLL bytes. Text files get LF line ends, entries have forward slashes and a
  fixed time stamp, so the same inputs give the same zips. The SHA-256 of each zip and of both DLLs
  is printed and written next to the zip.
#>
param(
  [string]$Configuration = "Release",
  [string]$Platform = "x64"
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$outDir = Join-Path $root "dist"
$utf8 = New-Object System.Text.UTF8Encoding($false)

$modJson = [System.IO.File]::ReadAllText((Join-Path $root "assets\mod.json"), $utf8) | ConvertFrom-Json
$version = $modJson.version
if ($version -notmatch '^\d+\.\d+\.\d+$') { throw "assets\mod.json has no version of the form x.y.z" }

function Get-Sha256([byte[]]$Bytes) {
  $sha = [System.Security.Cryptography.SHA256]::Create()
  try { return -join ($sha.ComputeHash($Bytes) | ForEach-Object { $_.ToString("x2") }) } finally { $sha.Dispose() }
}

function Read-PackageFile([string]$RelativePath) {
  $path = Join-Path $root $RelativePath
  if (-not (Test-Path -LiteralPath $path)) { throw "Missing file: $RelativePath" }
  if ($path -notmatch '\.(txt|md|json|lua)$' -and (Split-Path -Leaf $path) -ne "LICENSE") {
    return ,[System.IO.File]::ReadAllBytes($path)
  }
  $text = [System.IO.File]::ReadAllText($path, $utf8).Replace("`r`n", "`n").Replace("@VERSION@", $version)
  return ,$utf8.GetBytes($text)
}

# The settings page must offer the defaults of mod.json. "active" belongs to Shroudtopia,
# "legacy_render_hooks" has no effect.
function Test-Settings {
  $fields = ([System.IO.File]::ReadAllText((Join-Path $root "packaging\esl.settings.json"), $utf8) | ConvertFrom-Json).fields
  $defaults = $modJson.shroudtopia.default
  $wanted = @($defaults.PSObject.Properties.Name | Where-Object { $_ -notin "active", "legacy_render_hooks" } | Sort-Object)
  $offered = @($fields | ForEach-Object { $_.key } | Sort-Object)
  if (Compare-Object $wanted $offered) { throw "esl.settings.json and mod.json have different keys" }
  foreach ($field in $fields) {
    if (-not $field.default.Equals($defaults.($field.key))) { throw "esl.settings.json: other default for $($field.key)" }
  }
}

function Write-Zip([string]$Name, $Files) {
  New-Item -ItemType Directory -Path $outDir -Force | Out-Null
  $zipPath = Join-Path $outDir "$Name.zip"
  $stamp = [DateTimeOffset]::new(2026, 1, 1, 0, 0, 0, [TimeSpan]::Zero)
  $stream = [System.IO.File]::Open($zipPath, [System.IO.FileMode]::Create)
  try {
    $zip = New-Object System.IO.Compression.ZipArchive($stream, [System.IO.Compression.ZipArchiveMode]::Create)
    try {
      foreach ($entry in $Files.GetEnumerator()) {
        $zipEntry = $zip.CreateEntry($entry.Key, [System.IO.Compression.CompressionLevel]::Optimal)
        $zipEntry.LastWriteTime = $stamp
        $out = $zipEntry.Open()
        try { $out.Write($entry.Value, 0, $entry.Value.Length) } finally { $out.Dispose() }
      }
    } finally { $zip.Dispose() }
  } finally { $stream.Dispose() }

  $lines = @("$(Get-Sha256 ([System.IO.File]::ReadAllBytes($zipPath)))  $Name.zip")
  $lines += "$(Get-Sha256 $mod)  minimap_mod.dll"
  $lines += "$(Get-Sha256 $layer)  minimap_layer.dll"
  [System.IO.File]::WriteAllText((Join-Path $outDir "$Name.sha256.txt"), ($lines -join "`n") + "`n", $utf8)
  Write-Host "Zip: dist\$Name.zip"
  $lines | ForEach-Object { Write-Host "  $_" }
}

Add-Type -AssemblyName System.IO.Compression
Test-Settings
$mod = Read-PackageFile "build\$Platform\$Configuration\mods\minimap_mod.dll"
$layer = Read-PackageFile "build\layer\minimap_layer.dll"
$runtime = [ordered]@{
  "minimap_mod.dll" = $mod
  "minimap_layer.dll" = $layer
  "minimap_layer.json" = Read-PackageFile "src\vk_layer\minimap_layer.json"
}
Get-ChildItem -LiteralPath (Join-Path $root "assets") -File | Where-Object { $_.Name -ne "mod.json" } | Sort-Object Name | ForEach-Object {
  $runtime[$_.Name] = Read-PackageFile "assets\$($_.Name)"
}

# Shroudtopia: the documents have a prefix, because other mods use the same folder.
$files = [ordered]@{}
foreach ($entry in $runtime.GetEnumerator()) { $files["mods/minimap_mod/$($entry.Key)"] = $entry.Value }
$files["mods/minimap_mod/mod.json"] = Read-PackageFile "assets\mod.json"
$files["mods/minimap_mod/src/mod.lua"] = Read-PackageFile "assets\src\mod.lua"
$files["Enshrouded-Minimap-Plus-LICENSE.txt"] = Read-PackageFile "LICENSE"
$files["Enshrouded-Minimap-Plus-THIRD-PARTY-NOTICES.md"] = Read-PackageFile "THIRD-PARTY-NOTICES.md"
$files["Enshrouded-Minimap-Plus-ANLEITUNG.txt"] = Read-PackageFile "packaging\ANLEITUNG-shroudtopia.txt"
$files["Enshrouded-Minimap-Plus-INSTALL.txt"] = Read-PackageFile "INSTALL.txt"
Write-Zip "Enshrouded-Minimap-Plus-v$version-shroudtopia" $files

# Enshrouded Modloader
$package = [ordered]@{}
foreach ($entry in $runtime.GetEnumerator()) { $package[$entry.Key] = $entry.Value }
$package["esl.settings.json"] = Read-PackageFile "packaging\esl.settings.json"
$package["LICENSE.txt"] = Read-PackageFile "LICENSE"
$package["THIRD-PARTY-NOTICES.md"] = Read-PackageFile "THIRD-PARTY-NOTICES.md"
$package["ANLEITUNG.txt"] = Read-PackageFile "packaging\ANLEITUNG-esl.txt"
$hashes = @($package.GetEnumerator() | ForEach-Object { "    `"$($_.Key)`": `"$(Get-Sha256 $_.Value)`"" })
$template = $utf8.GetString((Read-PackageFile "packaging\esl.mod.template.json"))
$manifest = $template.Replace('"files": {}', "`"files`": {`n" + ($hashes -join ",`n") + "`n  }")
$parsed = $manifest | ConvertFrom-Json
if ($parsed.version -ne $version -or @($parsed.files.PSObject.Properties).Count -ne $package.Count) { throw "esl.mod.json does not fit the package" }
$files = [ordered]@{ "esl.mod.json" = $utf8.GetBytes($manifest) }
foreach ($entry in $package.GetEnumerator()) { $files[$entry.Key] = $entry.Value }
Write-Zip "Enshrouded-Minimap-Plus-v$version-esl" $files
