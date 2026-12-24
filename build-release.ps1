<#
.SYNOPSIS
  Builds and checks minimap_mod.dll and the Vulkan layer minimap_layer.dll (Release|x64).

.DESCRIPTION
  Needs Visual Studio 2022 (Community or Build Tools) with the "Desktop development
  with C++" workload (MSVC v143 and a Windows 10/11 SDK).

  Output:
    build\x64\Release\mods\minimap_mod.dll
    build\layer\minimap_layer.dll

  Checks: the frozen files in sdk\ before the build; after it the version in the DLLs, the entry
  points under both loaders (tests\entry_test.cpp), that the DLLs hold no local path and
  nothing of the menu that left this mod in 2.0.0, and that minimap_mod.dll starts with an
  older Visual C++ runtime.

  -Package      also runs package-release.ps1 and writes both release zips to dist\
  -LowPriority  one compiler process at idle priority (for building while a game runs)
#>
param(
  [string]$Configuration = "Release",
  [string]$Platform = "x64",
  [string]$Toolset = "v143",
  [switch]$Package,
  [switch]$LowPriority
)

$ErrorActionPreference = "Stop"
if ($LowPriority) { (Get-Process -Id $PID).PriorityClass = "Idle" }
$root = Split-Path -Parent $MyInvocation.MyCommand.Path

foreach ($line in Get-Content -LiteralPath (Join-Path $root "sdk\SHA256SUMS")) {
  $hash, $name = $line -split "\s+", 2
  if ((Get-FileHash -LiteralPath (Join-Path $root "sdk\$name") -Algorithm SHA256).Hash -ne $hash) { throw "sdk\$name was changed" }
}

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

$processes = if ($LowPriority) { "/m:1" } else { "/m" }
foreach ($project in "minimap_mod.vcxproj", "minimap_layer.vcxproj") {
  Write-Host "Building $project ($Configuration|$Platform, $Toolset)"
  & $msbuild (Join-Path $root $project) /nologo /v:minimal $processes /nodeReuse:false /t:Rebuild "/p:Configuration=$Configuration" "/p:Platform=$Platform" "/p:PlatformToolset=$Toolset"
  if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

$version = (Get-Content -LiteralPath (Join-Path $root "assets\mod.json") -Raw | ConvertFrom-Json).version
$latin1 = [System.Text.Encoding]::GetEncoding(28591)
foreach ($name in "build\$Platform\$Configuration\mods\minimap_mod.dll", "build\layer\minimap_layer.dll") {
  $dll = Join-Path $root $name
  $found = (Get-Item -LiteralPath $dll).VersionInfo.FileVersion
  if ($found -ne $version) { throw "$name has version $found, assets\mod.json has $version" }
  # Every byte is one character. Without the zero bytes UTF-16 text reads like ASCII.
  $text = $latin1.GetString([System.IO.File]::ReadAllBytes($dll)).Replace("`0", "")
  foreach ($word in "loot", "beute", ":\users\", $root) {
    if ($text.IndexOf($word, [StringComparison]::OrdinalIgnoreCase) -ge 0) { throw "$name contains '$word'" }
  }
  # Only the std::mutex that also works with an older Visual C++ runtime imports this function.
  # entry_test cannot see the difference: it runs with the current runtime of this PC.
  if ($name -like "*minimap_mod.dll" -and $text.IndexOf("_Mtx_init_in_situ", [StringComparison]::Ordinal) -lt 0) {
    throw "$name was built without _DISABLE_CONSTEXPR_MUTEX_CONSTRUCTOR and crashes with a Visual C++ runtime older than 14.38"
  }
}
if ($Configuration -eq "Release") {
  & (Join-Path $root "tests\run-tests.ps1") -Only entry_test -LowPriority:$LowPriority
  if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}
Write-Host "Built: build\$Platform\$Configuration\mods\minimap_mod.dll"
Write-Host "Built: build\layer\minimap_layer.dll"

if ($Package) {
  & (Join-Path $root "package-release.ps1") -Configuration $Configuration -Platform $Platform
}
