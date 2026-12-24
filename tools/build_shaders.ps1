param(
    # dxcompiler.dll built with the SPIR-V backend (not shipped in the repo).
    [Parameter(Mandatory = $true)][string]$DxCompiler,
    # Compile only the modules whose name matches one of these patterns; the others keep the words they
    # have in the header now. Another DXC version gives other bytes for the same source, and a module
    # that was not changed should not change (for example -Only kPergamentCaveLevels*).
    [string[]]$Only = @('*')
)
# Compiles the shaders in shaders\ to SPIR-V (Vulkan 1.0) and regenerates
# src\rework\minimap_shaders_spv.h. The HDR10 variants are modules of their own, compiled with
# shaders\hdr10_output.hlsl in front and -DOUTPUT_PQ=1, so they cannot change the SDR modules.
# The generated header is committed, so a
# normal build never needs DXC. Run from any directory: paths are relative to this script.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$outDir = Join-Path $root 'build\shaders'
New-Item -ItemType Directory -Force $outDir | Out-Null
if (-not (Test-Path $DxCompiler)) { throw "dxcompiler.dll not found: $DxCompiler" }

$jobs = @(
    @{ Name = 'kPergamentMapVertSpv';    Source = 'shaders\pergament_map.hlsl';    Entry = 'vsmain'; Profile = 'vs_6_0'; File = 'pergament_map.vert.spv' },
    @{ Name = 'kPergamentMapFragSpv';    Source = 'shaders\pergament_map.hlsl';    Entry = 'psmain'; Profile = 'ps_6_0'; File = 'pergament_map.frag.spv' },
    @{ Name = 'kPergamentSpriteVertSpv'; Source = 'shaders\pergament_sprite.hlsl'; Entry = 'vsmain'; Profile = 'vs_6_0'; File = 'pergament_sprite.vert.spv' },
    @{ Name = 'kPergamentSpriteFragSpv'; Source = 'shaders\pergament_sprite.hlsl'; Entry = 'psmain'; Profile = 'ps_6_0'; File = 'pergament_sprite.frag.spv' },
    @{ Name = 'kPergamentMapHdrFragSpv';    Source = 'shaders\pergament_map.hlsl';     Entry = 'psmain'; Profile = 'ps_6_0'; File = 'pergament_map_hdr.frag.spv';    Hdr = $true },
    @{ Name = 'kPergamentSpriteHdrFragSpv'; Source = 'shaders\pergament_sprite.hlsl';  Entry = 'psmain'; Profile = 'ps_6_0'; File = 'pergament_sprite_hdr.frag.spv'; Hdr = $true },
    @{ Name = 'kClassicFrameHdrFragSpv';    Source = 'shaders\classic_frame_hdr.hlsl'; Entry = 'psmain'; Profile = 'ps_6_0'; File = 'classic_frame_hdr.frag.spv';    Hdr = $true },
    # Cave view (docs/cave-map.md 3.4), appended so the seven modules above stay as they are.
    @{ Name = 'kPergamentCaveFragSpv';      Source = 'shaders\pergament_cave.hlsl';    Entry = 'psmain'; Profile = 'ps_6_0'; File = 'pergament_cave.frag.spv' },
    @{ Name = 'kPergamentCaveHdrFragSpv';   Source = 'shaders\pergament_cave.hlsl';    Entry = 'psmain'; Profile = 'ps_6_0'; File = 'pergament_cave_hdr.frag.spv';   Hdr = $true },
    # All cave levels at once (docs/cave-map.md 3.2): the same source with CAVE_LEVELS=1.
    @{ Name = 'kPergamentCaveLevelsFragSpv';    Source = 'shaders\pergament_cave.hlsl'; Entry = 'psmain'; Profile = 'ps_6_0'; File = 'pergament_cave_levels.frag.spv';     Levels = $true },
    @{ Name = 'kPergamentCaveLevelsHdrFragSpv'; Source = 'shaders\pergament_cave.hlsl'; Entry = 'psmain'; Profile = 'ps_6_0'; File = 'pergament_cave_levels_hdr.frag.spv'; Levels = $true; Hdr = $true }
)

$header = Join-Path $root 'src\rework\minimap_shaders_spv.h'
$headerText = [IO.File]::ReadAllText($header) -replace "`r`n", "`n"
$dxcScript = Join-Path $PSScriptRoot 'dxc_spirv.ps1'
foreach ($job in $jobs) {
    if (-not ($Only | Where-Object { $job.Name -like $_ })) {
        $start = $headerText.IndexOf("    const std::uint32_t $($job.Name)[] = {")
        $sizeText = "constexpr std::size_t $($job.Name)Size = "
        $sizeAt = $headerText.IndexOf($sizeText)
        if ($start -lt 0 -or $sizeAt -lt $start) { throw "not in the header, so it must be compiled: $($job.Name)" }
        $job.Kept = $headerText.Substring($start, $headerText.IndexOf(";`n", $sizeAt) + 2 - $start)
        Write-Host ("{0,-30} kept" -f $job.Name)
        continue
    }
    $src = Join-Path $root $job.Source
    $out = Join-Path $outDir $job.File
    if (Test-Path $out) { Remove-Item $out }
    $extra = "'-fspv-entrypoint-name=main'"
    if ($job.Hdr) {
        $text = [IO.File]::ReadAllText((Join-Path $root 'shaders\hdr10_output.hlsl')) + [IO.File]::ReadAllText($src)
        $src = "$out.hlsl"
        [IO.File]::WriteAllText($src, $text)
        $extra += ",'-DOUTPUT_PQ=1'"
    }
    if ($job.Levels) { $extra += ",'-DCAVE_LEVELS=1'" }
    # A child process per shader: dxc_spirv.ps1 defines its helper type with Add-Type.
    # -Command, because -File passes only one string for -Extra.
    $log = & powershell -NoProfile -ExecutionPolicy Bypass -Command ("& '$dxcScript' -DxCompiler '$DxCompiler' -Source '$src' " +
        "-Entry $($job.Entry) -Profile $($job.Profile) -Output '$out' -Extra @($extra)")
    $log | ForEach-Object { Write-Host "  $_" }
    if (-not (Test-Path $out)) { throw "compile failed: $($job.Source) $($job.Entry)" }
    $bytes = [IO.File]::ReadAllBytes($out)
    if ($bytes.Length -lt 20 -or ($bytes.Length % 4) -ne 0 -or [BitConverter]::ToUInt32($bytes, 0) -ne 0x07230203) {
        throw "not SPIR-V: $out"
    }
    $job.Bytes = $bytes
    Write-Host ("{0,-30} {1,6} bytes  {2} {3}" -f $job.Name, $bytes.Length, $job.Source, $job.Entry)
}

# Of the text with LF line ends (as stored in git), so a CRLF checkout gives the same header.
function Get-Sha256([string]$path) {
    $sha = [Security.Cryptography.SHA256]::Create()
    $text = [IO.File]::ReadAllText($path) -replace "`r`n", "`n"
    try { return ([BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($text))) -replace '-', '').ToLowerInvariant() }
    finally { $sha.Dispose() }
}

$sb = New-Object Text.StringBuilder
[void]$sb.Append("#pragma once`n`n")
[void]$sb.Append("// Generated by tools/build_shaders.ps1 -- do not edit.`n")
[void]$sb.Append("// DXC -spirv -fspv-target-env=vulkan1.0 -O3 -fspv-entrypoint-name=main`n")
foreach ($s in @('shaders\pergament_map.hlsl', 'shaders\pergament_sprite.hlsl', 'shaders\hdr10_output.hlsl', 'shaders\classic_frame_hdr.hlsl', 'shaders\pergament_cave.hlsl')) {
    [void]$sb.Append(("// {0} sha256 {1}`n" -f ($s -replace '\\', '/'), (Get-Sha256 (Join-Path $root $s))))
}
[void]$sb.Append("`n#include <cstddef>`n#include <cstdint>`n`nnamespace MinimapGpu`n{`n")
foreach ($job in $jobs) {
    if ($job.Kept) { [void]$sb.Append($job.Kept + "`n"); continue }
    $b = $job.Bytes
    $words = $b.Length / 4
    [void]$sb.Append(("    const std::uint32_t {0}[] = {{`n" -f $job.Name))
    for ($i = 0; $i -lt $words; $i += 12) {
        $line = New-Object Collections.Generic.List[string]
        for ($j = $i; $j -lt [Math]::Min($i + 12, $words); ++$j) {
            $line.Add(('0x{0:X8}' -f [BitConverter]::ToUInt32($b, $j * 4)))
        }
        [void]$sb.Append('        ' + ($line -join ', ') + ",`n")
    }
    [void]$sb.Append("    };`n")
    [void]$sb.Append(("    constexpr std::size_t {0}Size = {1};`n`n" -f $job.Name, $b.Length))
}
[void]$sb.Append("}`n")

[IO.File]::WriteAllText($header, $sb.ToString(), (New-Object Text.UTF8Encoding($false)))
Write-Host "wrote $header"
