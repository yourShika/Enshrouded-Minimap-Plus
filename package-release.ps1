<#
.SYNOPSIS
  Packs the built mod into dist\Enshrouded-Minimap-Plus-v<version>.zip.

.DESCRIPTION
  Run build-release.ps1 first (or build-release.ps1 -Package). The version comes from
  assets\mod.json. The zip contains:

    mods\minimap_mod\minimap_mod.dll, minimap_layer.dll, minimap_layer.json, mod.json,
                     every runtime file from assets\ (map textures, icons, layers,
                     cave floor plans) and src\mod.lua
    Enshrouded-Minimap-Plus-LICENSE.txt, Enshrouded-Minimap-Plus-THIRD-PARTY-NOTICES.md,
    Enshrouded-Minimap-Plus-INSTALL.txt (prefixed, so they do not collide with the files of
    other mods extracted into the same game folder)

  Entries use forward slashes and a fixed timestamp, so the same inputs give the same zip.
  The SHA256 of the zip and of both DLLs is printed and written next to the zip.
#>
param(
  [string]$Configuration = "Release",
  [string]$Platform = "x64",
  [string]$OutDir = ""
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
if (-not $OutDir) { $OutDir = Join-Path $root "dist" }

$modJson = Get-Content -LiteralPath (Join-Path $root "assets\mod.json") -Raw | ConvertFrom-Json
$version = $modJson.version
if (-not $version) { throw "assets\mod.json has no version" }
$name = "Enshrouded-Minimap-Plus-v$version"

$files = [ordered]@{}
$modDir = "mods/minimap_mod"
$files["$modDir/minimap_mod.dll"] = Join-Path $root "build\$Platform\$Configuration\mods\minimap_mod.dll"
$files["$modDir/minimap_layer.dll"] = Join-Path $root "build\layer\minimap_layer.dll"
$files["$modDir/minimap_layer.json"] = Join-Path $root "src\vk_layer\minimap_layer.json"
Get-ChildItem -LiteralPath (Join-Path $root "assets") -File | Sort-Object Name | ForEach-Object {
  $files["$modDir/$($_.Name)"] = $_.FullName
}
$files["$modDir/src/mod.lua"] = Join-Path $root "assets\src\mod.lua"
$files["Enshrouded-Minimap-Plus-LICENSE.txt"] = Join-Path $root "LICENSE"
$files["Enshrouded-Minimap-Plus-THIRD-PARTY-NOTICES.md"] = Join-Path $root "THIRD-PARTY-NOTICES.md"
$files["Enshrouded-Minimap-Plus-INSTALL.txt"] = Join-Path $root "INSTALL.txt"

foreach ($entry in $files.GetEnumerator()) {
  if (-not (Test-Path -LiteralPath $entry.Value)) { throw "Missing file for $($entry.Key): $($entry.Value)" }
}

New-Item -ItemType Directory -Path $OutDir -Force | Out-Null
$zipPath = Join-Path $OutDir "$name.zip"
if (Test-Path -LiteralPath $zipPath) { Remove-Item -LiteralPath $zipPath -Force }

Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
$stamp = [DateTimeOffset]::new(2026, 1, 1, 0, 0, 0, [TimeSpan]::Zero)
$stream = [System.IO.File]::Open($zipPath, [System.IO.FileMode]::CreateNew)
try {
  $zip = New-Object System.IO.Compression.ZipArchive($stream, [System.IO.Compression.ZipArchiveMode]::Create)
  try {
    foreach ($entry in $files.GetEnumerator()) {
      $zipEntry = $zip.CreateEntry($entry.Key, [System.IO.Compression.CompressionLevel]::Optimal)
      $zipEntry.LastWriteTime = $stamp
      $out = $zipEntry.Open()
      try {
        $bytes = [System.IO.File]::ReadAllBytes($entry.Value)
        $out.Write($bytes, 0, $bytes.Length)
      } finally {
        $out.Dispose()
      }
    }
  } finally {
    $zip.Dispose()
  }
} finally {
  $stream.Dispose()
}

$lines = @()
foreach ($path in @($zipPath, $files["$modDir/minimap_mod.dll"], $files["$modDir/minimap_layer.dll"])) {
  $hash = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
  $lines += "$hash  $(Split-Path -Leaf $path)"
}
$lines | Set-Content -LiteralPath (Join-Path $OutDir "$name.sha256.txt") -Encoding ascii
Write-Host "Release zip: $zipPath"
$lines | ForEach-Object { Write-Host $_ }
