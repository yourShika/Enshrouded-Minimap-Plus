<#
.SYNOPSIS
  Builds minimap_mod.dll and the Vulkan layer minimap_layer.dll (Release|x64).

.DESCRIPTION
  Needs Visual Studio 2022 (Community or Build Tools) with the "Desktop development
  with C++" workload (MSVC v143 and a Windows 10/11 SDK).

  Output:
    build\x64\Release\mods\minimap_mod.dll
    build\layer\minimap_layer.dll

  -Package also runs package-release.ps1 and writes the release zip to dist\.
#>
param(
  [string]$Configuration = "Release",
  [string]$Platform = "x64",
  [string]$Toolset = "v143",
  [switch]$Package
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $MyInvocation.MyCommand.Path

$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path -LiteralPath $vswhere)) {
  throw "vswhere.exe not found. Install Visual Studio 2022 or the Build Tools for Visual Studio 2022."
}
$installPath = & $vswhere -latest -products * -requires Microsoft.Component.MSBuild Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
if (-not $installPath) {
  throw "No Visual Studio installation with MSBuild and the MSVC x64 tools was found."
}
$msbuild = Join-Path $installPath "MSBuild\Current\Bin\amd64\MSBuild.exe"
if (-not (Test-Path -LiteralPath $msbuild)) { throw "MSBuild not found: $msbuild" }

$projects = @(
  (Join-Path $root "minimap_mod.vcxproj"),
  (Join-Path $root "minimap_layer.vcxproj")
)
foreach ($project in $projects) {
  Write-Host "Building $(Split-Path -Leaf $project) ($Configuration|$Platform, $Toolset)"
  & $msbuild $project /nologo /v:minimal /m "/p:Configuration=$Configuration" "/p:Platform=$Platform" "/p:PlatformToolset=$Toolset"
  if ($LASTEXITCODE -ne 0) {
    exit $LASTEXITCODE
  }
}

Write-Host "Built: build\$Platform\$Configuration\mods\minimap_mod.dll"
Write-Host "Built: build\layer\minimap_layer.dll"

if ($Package) {
  & (Join-Path $root "package-release.ps1") -Configuration $Configuration -Platform $Platform
  if ($LASTEXITCODE -ne 0) {
    exit $LASTEXITCODE
  }
}
