<#
.SYNOPSIS
  Builds and runs the offline tests (no game, no GPU, no window).

.DESCRIPTION
  -Only <name,...>   run a part, e.g. -Only cave_map_test,tracking_test
  -Exe <path,...>    copies of enshrouded.exe for the fog, markers and marks tests (tests\README.md);
                     without it they run with --no-exe
  -Trails <folder>   a folder with trail files (cave_trails) for cave_map_test and cave_levels_test;
                     it is only read
  -NoRun             build only
  The GPU tests (gpu_offscreen_test, present_gpu_test) are only built, and only when -Only names them.
  -LowPriority       idle priority for this script and everything it starts

  One compiler process at a time. Output: build\tests, objects: build\obj.
#>
param(
  [string[]]$Only = @(),
  [string[]]$Exe = @(),
  [string]$Trails,
  [switch]$NoRun,
  [switch]$LowPriority
)

$ErrorActionPreference = "Stop"
if ($LowPriority) { (Get-Process -Id $PID).PriorityClass = "Idle" }
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
# powershell -File hands "a,b" over as one string.
$Only = @($Only | ForEach-Object { $_ -split "," } | Where-Object { $_ })
$Exe = @($Exe | ForEach-Object { $_ -split "," } | Where-Object { $_ })
$exeArgs = @(if ($Exe.Count) { $Exe } else { "--no-exe" })

$version = (Get-Content -LiteralPath (Join-Path $root "assets\mod.json") -Raw | ConvertFrom-Json).version
# cl gets the version the way version.props hands it to MSBuild.
$parts = $version -split "\."
$versionDefines = @("/DMINIMAP_VERSION_MAJOR=$($parts[0])", "/DMINIMAP_VERSION_MINOR=$($parts[1])", "/DMINIMAP_VERSION_PATCH=$($parts[2])")
$modDll = "build\x64\Release\mods\minimap_mod.dll"
$cave = "cave_map", "cave_levels", "cave_detect", "map_layers"
# cl: sources from src\rework; msbuild: tests\<name>.vcxproj, which compiles src\dllmain.cpp.
$tests = @(
  @{ Name = "rework_fog_test"; Sources = @("live_fog"); Args = $exeArgs },
  @{ Name = "rework_markers_test"; Sources = @("live_map_markers"); Args = $exeArgs },
  @{ Name = "rework_layers_test"; Sources = @("map_layers"); Args = @(".") },
  @{ Name = "rework_marks_test"; Sources = @("live_waypoint", "live_altars", "live_map_markers"); Args = $exeArgs },
  @{ Name = "cave_detect_test"; Sources = @("cave_detect", "map_layers"); Args = @(".") },
  @{ Name = "cave_map_test"; Sources = $cave; Args = @(".", "build\cave_map_test") + @($Trails | Where-Object { $_ }) },
  @{ Name = "cave_layout_test"; Sources = @("cave_layout") + $cave; Args = @(".") },
  @{ Name = "cave_levels_test"; Sources = @("cave_layout") + $cave; Args = @(".", "build\cave_levels_test") + @($Trails | Where-Object { $_ }) },
  @{ Name = "cave_worlds_test"; Sources = @("cave_worlds") + $cave; Args = @("build\cave_worlds_test") },
  @{ Name = "layer_test"; Layer = $true; Args = @() },
  @{ Name = "entry_test"; NeedsMod = $true; Options = @("user32.lib", "version.lib"); Args = @($modDll, "build\entry_test", $version) },
  @{ Name = "tracking_test"; Project = $true; Args = @() },
  @{ Name = "markers_test"; Project = $true; Args = @() },
  @{ Name = "map_features_test"; Project = $true; Args = @() },
  @{ Name = "renderer_test"; Project = $true; Args = @() }
)
$gpuTests = @(
  @{ Name = "gpu_offscreen_test"; Folder = "tools"; Sources = @("gpu_minimap", "cave_layout") + $cave; BuildOnly = $true },
  @{ Name = "present_gpu_test"; Sources = @("live_fog", "live_map_markers", "live_waypoint", "live_altars", "cave_worlds", "gpu_minimap", "cave_layout") + $cave;
    Options = @("/EHa", "/W3", "/DUNICODE", "/D_UNICODE", "user32.lib") + $versionDefines; BuildOnly = $true }
)
if ($Only.Count) {
  $tests += $gpuTests
  $unknown = @($Only | Where-Object { $_ -notin $tests.Name })
  if ($unknown.Count) { throw "Unknown test: $($unknown -join ', ')" }
  $tests = @($tests | Where-Object { $_.Name -in $Only })
}

$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path -LiteralPath $vswhere)) { throw "vswhere.exe not found. Install Visual Studio 2022 or its Build Tools." }
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
if (-not $vs) { throw "No Visual Studio installation with the MSVC x64 tools was found." }
$msbuild = Join-Path $vs "MSBuild\Current\Bin\amd64\MSBuild.exe"
$env:PATH = "$env:PATH;" + (Split-Path $vswhere) # vcvars64.bat calls vswhere.exe
foreach ($line in (& $env:ComSpec /d /c "`"$vs\VC\Auxiliary\Build\vcvars64.bat`" >nul && set")) {
  $name, $value = $line -split "=", 2
  if ($name -in "INCLUDE", "LIB", "LIBPATH", "PATH") { Set-Item -Path "env:$name" -Value $value }
}

function Invoke-Cl([string]$ObjName, [string[]]$Arguments) {
  $obj = "build\obj\$ObjName"                          # relative: the root may contain spaces
  New-Item -ItemType Directory -Path $obj -Force | Out-Null
  & cl.exe /nologo /EHsc /W4 /std:c++17 "/Fo:$obj\" @Arguments | Out-Host
  return $LASTEXITCODE -eq 0
}

function Invoke-MSBuild([string]$Project, [string]$Target) {
  & $msbuild $Project /nologo /v:minimal /m:1 /nodeReuse:false "/t:$Target" /p:Configuration=Release /p:Platform=x64 | Out-Host
  return $LASTEXITCODE -eq 0
}

Push-Location $root
try {
  New-Item -ItemType Directory -Path "build\tests", "build\layer_test" -Force | Out-Null
  $failed = @()
  foreach ($test in $tests) {
    $name = $test.Name
    Write-Host "== $name"
    $program = "build\tests\$name.exe"
    if ($test.NeedsMod -and -not (Invoke-MSBuild "minimap_mod.vcxproj" "Build")) { $failed += "$name (minimap_mod.dll)"; continue }
    if ($test.Project) {
      $built = Invoke-MSBuild "tests\$name.vcxproj" "Rebuild"
    } elseif ($test.Layer) {
      $program = "build\layer_test\layer_test.exe"
      $built = (Invoke-Cl "layer_test_mod" @("/LD", "/DLAYER_TEST_MOD", "tests\layer_test.cpp", "/Fe:build\layer_test\minimap_mod.dll")) -and
        (Invoke-Cl "layer_test" @("tests\layer_test.cpp", "/Fe:$program"))
    } else {
      $folder = if ($test.Folder) { $test.Folder } else { "tests" }
      $sources = @("$folder\$name.cpp") + @($test.Sources | Where-Object { $_ } | ForEach-Object { "src\rework\$_.cpp" })
      $built = Invoke-Cl $name (@("/O2", "/I", "src", "/I", "tools", "/I", "include") + $sources + @("/Fe:$program") + @($test.Options | Where-Object { $_ }))
    }
    if (-not $built) { $failed += "$name (build)"; continue }
    if ($NoRun -or $test.BuildOnly) { continue }
    $arguments = $test.Args
    & ".\$program" @arguments | Out-Host
    if ($LASTEXITCODE -ne 0) { $failed += "$name (exit $LASTEXITCODE)" }
  }
} finally {
  Pop-Location
}
if ($failed.Count) {
  Write-Host "FAILED: $($failed -join ', ')"
  exit 1
}
$ran = @($tests | Where-Object { -not ($NoRun -or $_.BuildOnly) }).Count
Write-Host "OK: $ran tests passed, $($tests.Count - $ran) only built"
