# Builds cordinal on Windows. Invoke it through build.bat (the supported entry point):
#
#   build.bat                 local experimental packed build (with the address filter)
#   build.bat stock-nrv       stock UPX packed build
#   build.bat unpacked        development build: plain executables, no UPX download
#   build.bat fast            fast dev build: separate build\obj-fast\ & build\fast\, skips /GL & /LTCG
#   build.bat test-only       link only cordinal-test.exe (skips cordinal.exe; combines with fast/unpacked)
#   build.bat full            ignore the incremental record and rebuild everything
#   build.bat experimental  use the sibling UPX research decoder for a local development build
#   build.bat experimental-addresses  also use its smaller x64 address-filter format
#   build.bat cdpack          release build: cordinal's own packer (cdpack/; LLVM-MinGW clang, Python)
#   build.bat themes          also include the themes beyond Light and Dark (combines with the others)
#
# What it produces:
#   build\unpacked\cordinal.exe        the player (src\*.cpp + src\chiptune\*.cpp, no tests)
#   build\unpacked\cordinal-test.exe   console diagnostics with src\tests\*.cpp (no player window)
#   build\fast\cordinal-test.exe       fast non-LTCG dev pair (when built with `fast`)
#   build\cordinal.exe                 the published pair: packed, or copied for "unpacked"
#
# Incremental model: build\obj\build.json (or build\obj-fast\build.json for -Fast) records per-file
# SHA-256, compile-flags hash, and included-header hashes (cl /sourceDependencies). Each .cpp
# recompiles only when its source, flags, or an included header changes, and each compiled group is
# checkpointed so a mid-build error never discards earlier compiled objects.
#
# To add a source file: drop a .cpp in src\ (or src\chiptune, src\tests). It is picked up by the globs
# below and compiled with the default app flags. Only the codecs in $SlowCodecs / $HotCodecs and the
# two files with their own SIMD/MDCT flags need an entry here.

[CmdletBinding()]
param(
    [switch]$Unpacked,
    [switch]$Fast,
    [switch]$TestOnly,
    [switch]$Full,
    [switch]$Experimental,
    [switch]$ExperimentalAddresses,
    [switch]$Cdpack,
    [switch]$StockNrv,
    [switch]$Themes,
    [switch]$Lite,
    [switch]$Launcher,
    [switch]$VerboseBuild
)

$ErrorActionPreference = 'Stop'
if ($Launcher) {
    & (Join-Path $PSScriptRoot 'build-launcher.ps1') -Unpacked:$Unpacked -Cdpack:$Cdpack -Full:$Full -VerboseBuild:$VerboseBuild
    return
}
if ($Lite -and $Themes) {
    throw '-Lite and -Themes cannot be combined (lite ships Light and Dark only).'
}
. (Join-Path $PSScriptRoot 'packing-mode.ps1')
if ($Fast) {
    if ($Experimental -or $ExperimentalAddresses -or $Cdpack -or $StockNrv) {
        throw 'Choose one build mode (-Fast cannot combine with packed modes).'
    }
    $mode = 'fast'
    $Unpacked = $true
} else {
    $mode = Resolve-PackingMode -Unpacked:$Unpacked -Experimental:$Experimental `
        -ExperimentalAddresses:$ExperimentalAddresses -Cdpack:$Cdpack -StockNrv:$StockNrv
}
if ($TestOnly -and !$Unpacked) {
    throw '-TestOnly is only for development builds (-Fast or -Unpacked).'
}
$Experimental = $mode -eq 'experimental'
$ExperimentalAddresses = $mode -eq 'experimental-addresses'
$StockNrv = $mode -eq 'pack'
$useResearch = $Experimental -or $ExperimentalAddresses
$root = Split-Path -Parent $PSScriptRoot
Set-Location -LiteralPath $root
$timer = [Diagnostics.Stopwatch]::StartNew()

$objDir = if ($Lite) {
    if ($Fast) { 'build\obj-lite-fast' } else { 'build\obj-lite' }
} else {
    if ($Fast) { 'build\obj-fast' } else { 'build\obj' }
}
$outDir = if ($Lite) {
    if ($Fast) { 'build\lite-fast' } else { 'build\lite\unpacked' }
} else {
    if ($Fast) { 'build\fast' } else { 'build\unpacked' }
}
$publishDir = if ($Lite) { 'build\lite' } else { 'build' }
$appName = if ($Lite) { 'cordinal-lite.exe' } else { 'cordinal.exe' }
$testName = if ($Lite) { 'cordinal-lite-test.exe' } else { 'cordinal-test.exe' }
$mapPath = if ($Lite) { 'build\lite\cordinal-lite.map' } else { 'build\cordinal.map' }
New-Item -ItemType Directory -Force -Path $objDir, $outDir, $publishDir | Out-Null
$manifestPath = Join-Path $objDir 'build.json'
# The packed player's size budget in decimal bytes (PRINCIPLES.md: fast and small are features). A
# release build over it fails: a change that needs more raises this number and says why in docs\size.md.
$SizeBudget = if ($Lite) { 1500000 } else { 2520000 }

function Write-Step([string]$Text) { Write-Host "==> $Text" }
function Fail([string]$Message) { throw $Message }

# Repo-relative paths are used for every tool argument, so a checkout below a path with spaces never
# needs shell quoting. Forward slashes keep the manifest stable; Windows tools accept backslashes.
function Get-Relative([string]$FullName) {
    return $FullName.Substring($root.Length + 1).Replace('\', '/')
}
function Get-NativeRelative([string]$FullName) {
    return (Get-Relative $FullName).Replace('/', '\')
}

# One SHA-256 instance reused for every file: hashing the whole tree takes a few milliseconds.
$sha = [Security.Cryptography.SHA256]::Create()
function Get-ContentHash([string]$Path) {
    $stream = [IO.File]::OpenRead($Path)
    try { return [BitConverter]::ToString($sha.ComputeHash($stream)).Replace('-', '') }
    finally { $stream.Dispose() }
}
function Get-SetHash([string[]]$Lines) {
    # Ordinal sort: Sort-Object's culture-aware order differs between Windows PowerShell and pwsh,
    # which would give the same tree two hashes and force a full rebuild when the host changes.
    [string[]]$sorted = @($Lines).Clone()
    [Array]::Sort($sorted, [StringComparer]::Ordinal)
    $bytes = [Text.Encoding]::UTF8.GetBytes($sorted -join "`n")
    return [BitConverter]::ToString($sha.ComputeHash($bytes)).Replace('-', '')
}

# --- toolchain ---------------------------------------------------------------------------------

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (!(Test-Path -LiteralPath $vswhere)) {
    Fail 'vswhere.exe not found. Install Visual Studio Build Tools with the C++ x64 workload.'
}
$vsDir = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vsDir) { Fail 'MSVC x64 tools not found. Install the Visual Studio C++ x64 workload.' }
$toolsetDir = Get-ChildItem -LiteralPath (Join-Path $vsDir 'VC\Tools\MSVC') -Directory |
    Sort-Object Name -Descending | Select-Object -First 1
$toolset = if ($toolsetDir) { $toolsetDir.Name } else { 'unknown' }

# vcvars64.bat writes the complete MSVC environment; caching the env diff keyed by (vsDir, toolset)
# saves ~1.5-2s on every compile/link invocation instead of re-running cmd + vcvars64.bat each time.
$script:msvcReady = $false
function Initialize-Msvc {
    if ($script:msvcReady) { return }
    $cachePath = Join-Path 'build' '.msvc-env-cache.json'
    if (Test-Path -LiteralPath $cachePath) {
        try {
            $cached = Get-Content -LiteralPath $cachePath -Raw | ConvertFrom-Json
            if ($cached.vsDir -eq $vsDir -and $cached.toolset -eq $toolset -and $cached.env) {
                $clProbe = Join-Path $vsDir "VC\Tools\MSVC\$toolset\bin\Hostx64\x64\cl.exe"
                if (Test-Path -LiteralPath $clProbe) {
                    foreach ($prop in $cached.env.PSObject.Properties) {
                        [Environment]::SetEnvironmentVariable($prop.Name, [string]$prop.Value, 'Process')
                    }
                    $script:msvcReady = $true
                    return
                }
            }
        } catch {}
    }
    $before = @{}
    foreach ($entry in [Environment]::GetEnvironmentVariables('Process').GetEnumerator()) {
        $before[$entry.Key.ToUpperInvariant()] = [string]$entry.Value
    }
    $vcvars = Join-Path $vsDir 'VC\Auxiliary\Build\vcvars64.bat'
    $envFile = Join-Path $objDir '.msvc-env.cmd'
    Set-Content -LiteralPath $envFile -Encoding Default -Value @(
        "@call `"$vcvars`" >nul 2>nul",
        '@set'
    )
    try {
        $lines = & cmd.exe /d /c $envFile
        if ($LASTEXITCODE -ne 0) { Fail 'vcvars64.bat failed.' }
    } finally {
        Remove-Item -LiteralPath $envFile -Force -ErrorAction SilentlyContinue
    }
    $diff = [ordered]@{}
    foreach ($line in $lines) {
        $line = $line.TrimEnd("`r")
        if ($line -match '^([^=]+)=(.*)$') {
            $k = $matches[1]; $v = $matches[2]
            [Environment]::SetEnvironmentVariable($k, $v, 'Process')
            $uk = $k.ToUpperInvariant()
            if (!$before.ContainsKey($uk) -or $before[$uk] -ne $v) { $diff[$k] = $v }
        }
    }
    try {
        [ordered]@{ vsDir = $vsDir; toolset = $toolset; env = $diff } |
            ConvertTo-Json -Depth 3 | Set-Content -LiteralPath $cachePath -Encoding UTF8
    } catch {}
    $script:msvcReady = $true
}

$script:quietBuild = !$VerboseBuild -and !$env:CORDINAL_VERBOSE_BUILD
function Invoke-Tool([string]$Exe, [string[]]$Arguments, [switch]$AllowFailure) {
    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $output = & $Exe @Arguments 2>&1
        $code = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $prevEap
    }
    foreach ($item in $output) {
        $line = if ($item -is [Management.Automation.ErrorRecord]) { $item.ToString() } else { [string]$item }
        if ($script:quietBuild) {
            if ($Exe -eq 'cl.exe' -and $line -match '^\s*[^\s:\\/]+\.(cpp|c|cc|cxx)\s*$') { continue }
            if ($Exe -eq 'link.exe' -and $line -match '^\s*(Generating code|Finished generating code)\s*$') { continue }
        }
        Write-Host $line
    }
    if ($code -ne 0 -and !$AllowFailure) { Fail "$Exe failed with exit code $code." }
    return $code
}

# Stock UPX has one filter for win64, 0x49 (upx src/filter/ctok.h and getcto.h). Loaded lazily
# inside Test-CallFilter so fast/unpacked/cdpack builds never pay Add-Type's C# compile cost (~1s).
function Test-CallFilter([string]$Exe) {
    if (!('CordinalCallFilter' -as [type])) {
        Add-Type -TypeDefinition @'
public static class CordinalCallFilter {
    public static bool HasFreeMarker(byte[] file) {
        int pe = System.BitConverter.ToInt32(file, 0x3c), opt = pe + 24;
        int codeSize = System.BitConverter.ToInt32(file, opt + 4), codeBase = System.BitConverter.ToInt32(file, opt + 20);
        int sections = System.BitConverter.ToUInt16(file, pe + 6), table = opt + System.BitConverter.ToUInt16(file, pe + 20);
        byte[] b = new byte[codeSize];
        for (int i = 0; i < sections; i++) {
            int at = table + 40 * i;
            int va = System.BitConverter.ToInt32(file, at + 12), raw = System.BitConverter.ToInt32(file, at + 16);
            int pointer = System.BitConverter.ToInt32(file, at + 20);
            int lo = System.Math.Max(va, codeBase), hi = System.Math.Min(va + raw, codeBase + codeSize);
            if (lo < hi) System.Array.Copy(file, pointer + lo - va, b, lo - codeBase, hi - lo);
        }
        bool[] taken = new bool[256];
        for (int ic = 0; ic < codeSize - 5; ic++) {
            byte x = b[ic];
            if (!(x == 0xE8 || x == 0xE9 || (ic > 0 && b[ic - 1] == 0x0F && x >= 0x80 && x <= 0x8F))) continue;
            uint target = System.BitConverter.ToUInt32(b, ic + 1) + (uint)ic + 1;
            if (target < (uint)codeSize) {
                if (target + (uint)(codeBase - 0x1000) >= (1u << 24)) return false;
            } else {
                taken[b[ic + 1]] = true;
            }
        }
        foreach (bool t in taken) if (!t) return true;
        return false;
    }
}
'@
    }
    return [CordinalCallFilter]::HasFreeMarker([IO.File]::ReadAllBytes((Join-Path $root $Exe)))
}

# Functions to try moving to the front of the code, from the last link's map: external ones (an
# anonymous-namespace name can change between links) that ICF kept apart, spread across the image.
function Get-OrderCandidates([string]$Map, [int]$Count) {
    $rows = foreach ($line in [IO.File]::ReadLines((Join-Path $root $Map))) {
        if ($line -match '^\s*0001:([0-9a-f]{8})\s+(\S+)\s+[0-9a-f]{16}\s+f\s' -and $matches[2] -notmatch '\?A0x|^\?\?__') {
            [pscustomobject]@{ At = [Convert]::ToInt64($matches[1], 16); Name = $matches[2] }
        }
    }
    $rows = @($rows | Sort-Object At)
    $unique = for ($i = 0; $i -lt $rows.Count; ++$i) {
        $alone = ($i -eq 0 -or $rows[$i - 1].At -ne $rows[$i].At) -and
            ($i + 1 -eq $rows.Count -or $rows[$i + 1].At -ne $rows[$i].At)
        if ($alone -and $rows[$i].Name.Length -lt 200) { $rows[$i] }
    }
    $unique = @($unique)
    for ($k = 1; $k -le $Count -and $unique.Count; ++$k) { $unique[[int]($unique.Count * $k / ($Count + 1))].Name }
}

# --- what changed ------------------------------------------------------------------------------

New-Item -ItemType Directory -Force -Path $objDir, 'build\unpacked' | Out-Null

$scriptHash = Get-ContentHash (Join-Path $PSScriptRoot 'build.ps1')
# Which files build without unwinding is not in the incremental record, so the switch rebuilds all.
if ($env:CORDINAL_UNWIND_ALL) { $scriptHash += ':unwind-all' }
if ($env:CORDINAL_NO_ICF) { $scriptHash += ':no-icf' }
# Repack when either the packing policy or the research executable changes, even with no relink.
$packingHash = Get-ContentHash (Join-Path $PSScriptRoot 'pack-release.ps1')
$packingHash += ':' + (Get-ContentHash (Join-Path $PSScriptRoot 'packing-mode.ps1'))
if ($Cdpack) {
    $cdpackRoot = Join-Path $root 'cdpack'
    if (!(Test-Path -LiteralPath $cdpackRoot)) { Fail 'The bundled cdpack source directory is missing.' }
    $packingHash += ':' + (Get-ContentHash (Join-Path $PSScriptRoot 'pack-cdpack.ps1'))
    $packingHash += ':' + (Get-SetHash @(Get-ChildItem -LiteralPath $cdpackRoot -Recurse -File |
        Where-Object { $_.Extension -in @('.h', '.cpp', '.ps1', '.py') } |
        ForEach-Object { $_.FullName + '=' + (Get-ContentHash $_.FullName) }))
}
if ($useResearch) {
    $researchUpx = Join-Path (Split-Path -Parent $root) 'upx\build\upx.exe'
    if (!(Test-Path -LiteralPath $researchUpx)) {
        Fail 'Build the sibling upx research checkout first: cmake --build ..\upx\build --config Release'
    }
    $packingHash += ':' + (Get-ContentHash $researchUpx)
    $packingHash += ':' + (Get-ContentHash (Join-Path $PSScriptRoot 'research-packing.ps1'))
}
$hashCachePath = Join-Path $objDir '.hash-cache.json'
$hashCache = @{}
$hashCacheDirty = $false
if (!$Full -and (Test-Path -LiteralPath $hashCachePath)) {
    try {
        $hc = Get-Content -LiteralPath $hashCachePath -Raw | ConvertFrom-Json
        foreach ($prop in $hc.PSObject.Properties) { $hashCache[$prop.Name] = [string]$prop.Value }
    } catch {}
}
$files = @(Get-ChildItem -LiteralPath 'src' -Recurse -File)
$hashes = @{}
foreach ($file in $files) {
    $rel = Get-Relative $file.FullName
    $stamp = "$($file.LastWriteTimeUtc.Ticks):$($file.Length):"
    $cached = $hashCache[$rel]
    if ($cached -and $cached.StartsWith($stamp)) {
        $hashes[$rel] = $cached.Substring($stamp.Length)
    } else {
        $h = Get-ContentHash $file.FullName
        $hashes[$rel] = $h
        $hashCache[$rel] = $stamp + $h
        $hashCacheDirty = $true
    }
}
if ($hashCacheDirty) {
    try { $hashCache | ConvertTo-Json -Compress | Set-Content -LiteralPath $hashCachePath -Encoding ASCII } catch {}
}

# cordinal.rc includes resource.h, so that header belongs to the resources as well as to the code.
$resourceExtensions = @('.rc', '.ico', '.manifest', '.png', '.ttf', '.wav', '.flac', '.txt')
$resourceHash = Get-SetHash @($hashes.Keys |
    Where-Object { $resourceExtensions -contains [IO.Path]::GetExtension($_) -or $_ -eq 'src/resource.h' } |
    ForEach-Object { "$_=$($hashes[$_])" })

$old = $null
$oldCompiled = @{}
if (Test-Path -LiteralPath $manifestPath) {
    $old = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
    if ($old.compiled) {
        foreach ($property in $old.compiled.PSObject.Properties) { $oldCompiled[$property.Name] = $property.Value }
    }
}

$rebuildAll = [bool]$Full
$reason = 'requested on the command line'
if (!$rebuildAll -and !$old) { $rebuildAll = $true; $reason = 'no record of a previous build' }
if (!$rebuildAll -and $old.version -ne 4) { $rebuildAll = $true; $reason = 'incremental manifest upgraded' }
if (!$rebuildAll -and $old.toolset -ne $toolset) { $rebuildAll = $true; $reason = 'MSVC toolset changed' }
if (!$rebuildAll -and !$old.compiled) { $rebuildAll = $true; $reason = 'no per-file compile record' }
if (!$rebuildAll -and [bool]$old.themes -ne [bool]$Themes) { $rebuildAll = $true; $reason = 'the theme set changed' }
if ($rebuildAll) { Write-Step "Rebuilding everything: $reason." }

$resPath = Join-Path $objDir 'cordinal.res'
$resourceStale = $rebuildAll -or $old.resources -ne $resourceHash -or !(Test-Path -LiteralPath $resPath)
$oldMode = if ($old) { $old.mode } else { '' }

# --- compile plan ------------------------------------------------------------------------------

# Flags shared by every translation unit. The groups below add only what differs, so a new .cpp needs
# no flag copy: put it in src\ and it builds with the app set.
$common = @('/nologo', '/std:c++20', '/Zc:throwingNew', '/W4', '/EHsc', '/GR-', '/MT', '/utf-8', '/GF', '/DNOMINMAX')
# Releases ship Light and Dark only; `themes` compiles in the others and embeds their art (theme_palette.h).
$themeDefine = if ($Themes) { @('/DCORDINAL_EXTRA_THEMES') } else { @() }
$liteDefines = @()
$liteExcluded = @()
if ($Lite) {
    $liteDefines += '/DCORDINAL_LITE'
    $liteDefines += '/DCORDINAL_AUDIO_NO_AVX2'
    $manifestFile = Join-Path $PSScriptRoot 'features.txt'
    foreach ($line in Get-Content -LiteralPath $manifestFile) {
        $trimmed = $line.Trim()
        if (!$trimmed -or $trimmed.StartsWith('#')) { continue }
        $cols = $trimmed -split '\|'
        if ($cols.Count -lt 4) { continue }
        $featDef = $cols[1].Trim()
        $featLite = $cols[2].Trim()
        if ($featLite -eq 'off') {
            if ($featDef) { $liteDefines += "/D$featDef" }
            foreach ($pat in ($cols[3].Trim() -split '\s+')) {
                if ($pat) { $liteExcluded += $pat }
            }
        }
    }
}
function Test-LiteIncluded($File) {
    if (!$Lite) { return $true }
    $rel = Get-Relative $File.FullName
    foreach ($pat in $liteExcluded) {
        if ($rel -like $pat) { return $false }
    }
    return $true
}
$common += $themeDefine + $liteDefines
$size = @('/O1', '/Oi', '/Gy', '/Gw', '/D_USE_STD_VECTOR_ALGORITHMS=0')
$hot = @('/O1', '/Ob2', '/GL', '/Oi', '/Gy', '/Gw', '/D_USE_STD_VECTOR_ALGORITHMS=0')
$unicode = @('/DUNICODE', '/D_UNICODE')
$slowCodecs = @('audio_pcm', 'cord_encode', 'engine', 'audio_ac3', 'audio_sbr', 'audio_wma',
    'audio_tta', 'audio_wavpack', 'audio_ape', 'audio_alac')
$hotCodecs = @('audio_flac', 'audio_mpeg', 'audio_aac', 'audio_resample', 'audio_cord',
    'audio_vorbis', 'audio_opus_celt', 'audio_opus_silk')

$groups = [ordered]@{}
function Add-Group([string]$Name, [string]$ObjSubdir, [string[]]$Flags, $Sources) {
    $out = if ($ObjSubdir) { Join-Path $objDir $ObjSubdir } else { $objDir }
    if ($Fast) { $Flags = @($Flags | Where-Object { $_ -ne '/GL' }) }
    $groups[$Name] = @{ ObjDir = $out; Flags = $Flags; Sources = @($Sources) }
}

$appSources = @(Get-ChildItem -LiteralPath 'src' -Filter *.cpp -File | Where-Object { Test-LiteIncluded $_ })
$plainApp = @($appSources | Where-Object {
    $name = $_.BaseName
    $name -ne 'audio_avx' -and $name -ne 'audio_mdct' -and
    $slowCodecs -notcontains $name -and $hotCodecs -notcontains $name
})
# These files build without C++ unwinding (no /EHsc). None of their code runs between a throw and a
# catch: an exception thrown through them has no handler, so it goes straight to the crash handler
# (crashdump.cpp) and no destructor runs, with or without unwind tables. Those tables and cleanup
# funclets were dead weight, 25 KB of the packed player (docs/size.md, "Unwinding only where a catch
# can see it"). tools/check-unwind.py proves the list against the linked player: rerun it after adding
# a try block, a worker job or a callback that runs inside one. A listed file that throws or catches
# keeps unwinding anyway. The group links last, so a template that code with unwinding also uses keeps
# the copy that unwinds. CORDINAL_UNWIND_ALL=1 builds every file with unwinding, the checker's baseline.
$noUnwindNames = @(
    'album_editions_edit', 'album_editions_title', 'album_maker', 'album_tagger',
    'app', 'app_albummaker', 'app_albumtag', 'app_apollo', 'app_art', 'app_artistinfo', 'app_autoplaylist',
    'app_badges', 'app_big', 'app_browser', 'app_chapters_online', 'app_columns', 'app_commands', 'app_controls',
    'app_convert', 'app_copy', 'app_coverfetch', 'app_custom', 'app_deltarune', 'app_dialogs', 'app_discover',
    'app_duplicates', 'app_eq', 'app_editions', 'app_foobar', 'app_format', 'app_fountain', 'app_games', 'app_groups', 'app_headphones', 'app_helpers', 'app_import', 'app_ini', 'app_keys', 'app_layout', 'app_library',
    'app_lifecycle', 'app_lightweight', 'app_lint', 'app_lyrics', 'app_memory', 'app_menus', 'app_mini', 'app_mystery', 'app_organize',
    'app_packfiles', 'app_packs', 'app_palette', 'app_panels', 'app_playback', 'app_playlists', 'app_points', 'app_pong',
    'app_preferences', 'app_radio', 'app_recent', 'app_region', 'app_releaseradar', 'app_review', 'app_rip',
    'app_search_online', 'app_send', 'app_settings', 'app_shelf', 'app_sizes', 'app_spotify', 'app_spots', 'app_sync', 'app_tabs', 'app_tabstrip', 'app_tageditor', 'app_tagparse',
    'app_taskbar', 'app_toast', 'app_tray', 'app_tweaks', 'app_ui', 'app_ui_controls', 'app_ui_menu',
    'app_ui_trackbar', 'app_waveform', 'app_web', 'app_webfetch', 'app_window', 'app_workers', 'art',
    'asio_output', 'atmosphere', 'audio_output', 'battery', 'battery_win', 'cdrip', 'chapters_online', 'chapters_user', 'column_layout', 'convert', 'cord_export', 'cover_fade',
    'coverupload', 'crashdump', 'delayload', 'devicecopy', 'discart',
    'discord', 'duplicates', 'ebml', 'eq_profile', 'headsets', 'inflate', 'keymap', 'library_lint', 'libview', 'libview_draw', 'libview_input', 'lyrics', 'md5',
    'memory_report', 'mp4_remux', 'musicbrainz', 'mystery_door', 'online_search', 'packed_image', 'packs', 'playlist_files', 'playlist_import', 'pong', 'qr',
    'recycle', 'rediscover', 'release_radar', 'replaygain', 'send_phone', 'sfx', 'sfx_output', 'shelf', 'shelf_render', 'smtc',
    'soft_canvas', 'soundcloud', 'speakers', 'spotifylink', 'status_line', 'syncfolder', 'tag_parse', 'tag_suggest', 'tagundo', 'tagwriter', 'tagwriter_cord',
    'tagwriter_flacogg', 'tagwriter_matroska', 'tagwriter_mp3mp4', 'tempo', 'theme_palette', 'theme_win', 'thumbs',
    'upmix', 'web_library', 'web_remote', 'webfetch', 'ytaudio', 'audio_live', 'coverfetch', 'discovery',
    'dsp', 'search_query', 'titleformat', 'trimwatch')
$noUnwind = @(if (!$env:CORDINAL_UNWIND_ALL) {
    $plainApp | Where-Object {
        if (!$Lite -and $noUnwindNames -notcontains $_.BaseName) { return $false }
        $code = ((Get-Content -LiteralPath $_.FullName -Raw) -replace '//[^\r\n]*', '')
        $code -notmatch '\btry\s*\{|\bcatch\s*\(|\bthrow\b'
    }
})
$plainApp = @($plainApp | Where-Object { $noUnwind -notcontains $_ })

$noEhCommon = @($common | Where-Object { $_ -ne '/EHsc' }) + @('/wd4530', '/wd4577')
# Game-music emulators: size-optimised and whole-program optimised like the app.
Add-Group 'chiptune' 'chiptune' ($(if ($Lite) { $noEhCommon } else { $common }) + $size + @('/Ob0', '/GL', '/MP')) `
    (Get-ChildItem -LiteralPath 'src\chiptune' -Filter *.cpp -File)
# Most app modules favour size; the app set also gets Unicode and whole-program optimisation.
Add-Group 'app' '' ($common + $size + $unicode + @('/Ob0', '/GL', '/MP')) $plainApp
# C4530/C4577: the standard headers note that unwinding is off; that is the point of this group.
Add-Group 'ui' '' ($noEhCommon + $size + $unicode + @('/Ob0', '/GL', '/MP')) $noUnwind
# Original built-in encoders (MP3, AAC-LC, FLAC, Opus): offline Convert/Export only, so /Ob0 favours size.
Add-Group 'encode' 'encode' ($common + $size + @('/Ob0', '/GL', '/MP', '/D_USE_MATH_DEFINES')) `
    @(Get-ChildItem -LiteralPath 'src\encode' -Filter *.cpp -File | Where-Object { Test-LiteIncluded $_ })
# Classic iPod sync: cordinal's adapter plus the size-trimmed pure C++ libgpod subset. The
# vendored headers are internal; the adapter in src\ipod.h is the only interface the UI uses.
$ipodSources = @(Get-ChildItem -LiteralPath 'src\ipod' -Filter *.cpp -File) +
    @(Get-ChildItem -LiteralPath 'src\ipod\gpod\src' -Filter *.cpp -File)
Add-Group 'ipod' 'ipod' ($common + $size + $unicode + @('/Ob0', '/GL', '/MP', '/I', 'src', '/I', 'src\ipod\gpod\include')) `
    @($ipodSources | Where-Object { Test-LiteIncluded $_ })
# Fold shared codec helpers at link time to stay under the native image budget. Keep /Ob2 for
# automatic inlining in the decode loops. Lite continues to use /Ob0.
$slowNoEhNames = @('engine', 'cord_encode')
$slowEhSources = @($appSources | Where-Object { $slowCodecs -contains $_.BaseName -and ($env:CORDINAL_UNWIND_ALL -or $slowNoEhNames -notcontains $_.BaseName) })
$slowNoEhSources = @($appSources | Where-Object { !$env:CORDINAL_UNWIND_ALL -and $slowNoEhNames -contains $_.BaseName })
Add-Group 'slow' '' ($(if ($Lite) { $noEhCommon } else { $common }) + $size + $unicode + @($(if ($Lite) { '/Ob0' } else { '/Ob2' }), '/GL', '/MP')) $slowEhSources
Add-Group 'slow_noeh' '' ($noEhCommon + $size + $unicode + @($(if ($Lite) { '/Ob0' } else { '/Ob2' }), '/GL', '/MP')) $slowNoEhSources
Add-Group 'hot' '' ($(if ($Lite) { $noEhCommon } else { $common }) + $(if ($Lite) { $size + @('/Ob0', '/GL') } else { $hot }) + $unicode + @('/MP')) `
    @($appSources | Where-Object { $hotCodecs -contains $_.BaseName })
# Shared MDCT/FFT code follows the hot codecs.
Add-Group 'mdct' '' ($(if ($env:CORDINAL_UNWIND_ALL) { $common } else { $noEhCommon }) + $(if ($Lite) { $size + @('/Ob0', '/GL') } else { $hot })) `
    @($appSources | Where-Object { $_.BaseName -eq 'audio_mdct' })
# Only this translation unit contains AVX2 instructions; SSE2 remains the baseline (omitted in lite).
Add-Group 'avx' '' (@('/nologo', '/std:c++20', '/O2', '/Ob2', '/arch:AVX2', '/Gy', '/Gw', '/W4') +
        $(if ($env:CORDINAL_UNWIND_ALL) { @('/EHsc') } else { @('/wd4530', '/wd4577') }) +
        @('/GR-', '/MT', '/utf-8', '/DNOMINMAX', '/D_USE_STD_VECTOR_ALGORITHMS=0')) `
    @(if (!$Lite) { $appSources | Where-Object { $_.BaseName -eq 'audio_avx' } })
# Test code and the shipping forwarder get their own object folders; /I src resolves "app.h".
Add-Group 'tests' 'tests' ($common + $size + $unicode + @('/Ob0', '/GL', '/MP', '/I', 'src', '/I', 'src\ipod\gpod\include')) `
    @(Get-ChildItem -LiteralPath 'src\tests' -Filter *.cpp -File | Where-Object {
        # Linux self-tests are empty on Windows. Linking them repacks both executables on each edit.
        $_.Name -notlike 'selftest_linux_*.cpp' -and (Test-LiteIncluded $_)
    })
$allStubs = @(Get-ChildItem -LiteralPath 'src\stub' -Filter *.cpp -File)
Add-Group 'stub' 'stub' ($common + $size + $unicode + @('/Ob0', '/GL', '/MP', '/I', 'src')) `
    @($allStubs | Where-Object { $_.BaseName -ne 'lite_off' })
Add-Group 'lite_stub' 'stub' ($noEhCommon + $size + $unicode + @('/Ob0', '/GL', '/MP', '/I', 'src')) `
    @(if ($Lite) { $allStubs | Where-Object { $_.BaseName -eq 'lite_off' } })

# Emit build/compile_commands.json from $groups so editors and tools see each TU's exact flags.
# Skip rewriting when the source set, build script, and mode match the last emitted file.
$ccPath = Join-Path $root 'build\compile_commands.json'
$ccStampPath = Join-Path $root 'build\.compile-commands-stamp'
function Write-CompileCommands([string]$Stamp) {
    if ((Test-Path -LiteralPath $ccPath) -and (Test-Path -LiteralPath $ccStampPath) -and
        ((Get-Content -LiteralPath $ccStampPath -Raw).Trim() -eq $Stamp)) {
        return
    }
    $entries = [Collections.Generic.List[object]]::new()
    foreach ($name in $groups.Keys) {
        $group = $groups[$name]
        foreach ($source in $group.Sources) {
            $obj = Join-Path $group.ObjDir ($source.BaseName + '.obj')
            $cmdArgs = [Collections.Generic.List[string]]::new()
            $cmdArgs.Add('cl.exe')
            foreach ($flag in $group.Flags) { $cmdArgs.Add([string]$flag) }
            $cmdArgs.Add('/c')
            $cmdArgs.Add("/Fo$obj")
            $cmdArgs.Add((Get-NativeRelative $source.FullName))
            $entries.Add([ordered]@{
                directory = $root
                file = $source.FullName
                arguments = $cmdArgs.ToArray()
            })
        }
    }
    $json = ConvertTo-Json -InputObject $entries.ToArray() -Depth 3
    $utf8NoBom = New-Object Text.UTF8Encoding($false)
    [IO.File]::WriteAllText($ccPath, $json + "`n", $utf8NoBom)
    [IO.File]::WriteAllText($ccStampPath, $Stamp + "`n", $utf8NoBom)
}

# A deleted or renamed source leaves the old object out of the link, but nothing else would ask for a
# relink. Fingerprint the set of compiled sources so removals relink too.
$sourceSetHash = Get-SetHash @($groups.Keys | ForEach-Object {
    $groups[$_].Sources | ForEach-Object { Get-Relative $_.FullName }
})
Write-CompileCommands "$scriptHash|$mode|$Themes|$Lite|$sourceSetHash"
$sourceSetChanged = $sourceSetHash -ne $(if ($old) { $old.sources } else { '' })
# A compile checkpoint can be newer than either executable, especially after test-only or a
# stopped build. Carry each pending link across checkpoints until that target is published.
$playerNeedsLink = $sourceSetChanged -or !$old -or $null -eq $old.playerNeedsLink -or [bool]$old.playerNeedsLink
$testNeedsLink = $sourceSetChanged -or !$old -or $null -eq $old.testNeedsLink -or [bool]$old.testNeedsLink
$testNeedsPublish = [bool]$old.testNeedsPublish

# Per-source flags hash so editing one group or $noUnwindNames only recompiles the affected files.
$fileFlags = @{}
foreach ($name in $groups.Keys) {
    $gFlags = Get-SetHash (@($groups[$name].Flags) + @("objDir=$($groups[$name].ObjDir)"))
    foreach ($source in $groups[$name].Sources) {
        $fileFlags[(Get-Relative $source.FullName)] = $gFlags
    }
}

function Get-DepsHash([string[]]$DepList) {
    $lines = foreach ($header in $DepList) {
        if (!$hashes.ContainsKey($header)) { return '' }
        "$header=$($hashes[$header])"
    }
    return Get-SetHash @($lines)
}

function Test-Stale([string]$SourceRel, [string]$Object) {
    if ($rebuildAll) { return $true }
    if (!(Test-Path -LiteralPath $Object)) { return $true }
    if (!$oldCompiled.ContainsKey($SourceRel)) { return $true }
    $rec = $oldCompiled[$SourceRel]
    if ($rec.hash -ne $hashes[$SourceRel]) { return $true }
    if ($rec.flags -ne $fileFlags[$SourceRel]) { return $true }
    $depList = @($rec.deps | Where-Object { $_ })
    if ((Get-DepsHash $depList) -ne $rec.depsHash) { return $true }
    return $false
}

# cl /sourceDependencies writes <source>.cpp.json beside the objects, listing every file the source
# included, lower-cased and absolute. Only files under src\ are kept; system headers change with the
# toolset, which rebuilds everything anyway.
$srcPrefix = (Join-Path $root 'src').ToLowerInvariant() + '\'
$relativeByLower = @{}
foreach ($key in $hashes.Keys) { $relativeByLower[$key.ToLowerInvariant()] = $key }
$compiled = @{}
if (!$rebuildAll) {
    foreach ($key in $oldCompiled.Keys) {
        if ($hashes.ContainsKey($key)) { $compiled[$key] = $oldCompiled[$key] }
    }
}
function Read-Dependencies([string]$DepDir, $Source) {
    $json = Join-Path $DepDir ($Source.Name + '.json')
    if (!(Test-Path -LiteralPath $json)) { Fail "cl.exe wrote no dependency record for $($Source.Name)." }
    $includes = (Get-Content -LiteralPath $json -Raw | ConvertFrom-Json).Data.Includes
    return @($includes | Where-Object { $_.StartsWith($srcPrefix) } | ForEach-Object {
        $relativeByLower[('src/' + $_.Substring($srcPrefix.Length)).Replace('\', '/')]
    } | Where-Object { $_ } | Sort-Object -Unique)
}
function Save-Manifest([bool]$Complete) {
    [ordered]@{
        version = 4
        script = $scriptHash
        toolset = $toolset
        mode = if ($Complete) { $mode } else { $oldMode }
        themes = [bool]$Themes
        packing = if ($Complete) { $packingHash } else { $(if ($old) { $old.packing } else { '' }) }
        resources = if ($Complete -or !$resourceStale) { $resourceHash } else { $(if ($old) { $old.resources } else { '' }) }
        sources = if ($Complete -or $TestOnly) { $sourceSetHash } else { $(if ($old) { $old.sources } else { '' }) }
        playerNeedsLink = $playerNeedsLink
        testNeedsLink = $testNeedsLink
        testNeedsPublish = $testNeedsPublish
        compiled = $compiled
    } | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath $manifestPath -Encoding UTF8
}
function Get-Objects([string]$ObjDir, $Sources) {
    return @($Sources | ForEach-Object { Join-Path $ObjDir ($_.BaseName + '.obj') })
}

$tScanEnd = $timer.Elapsed.TotalSeconds
$tCompileStart = $tScanEnd
$appLinked = $false
$testLinked = $false
foreach ($name in $groups.Keys) {
    if ($TestOnly -and $name -eq 'stub') { continue }
    $group = $groups[$name]
    New-Item -ItemType Directory -Force -Path $group.ObjDir | Out-Null
    $stale = @($group.Sources | Where-Object {
        Test-Stale (Get-Relative $_.FullName) (Join-Path $group.ObjDir ($_.BaseName + '.obj'))
    })
    if (!$stale) { continue }

    if ($name -ne 'tests') { $playerNeedsLink = $true }
    if ($name -ne 'stub') { $testNeedsLink = $true }
    Initialize-Msvc
    Write-Host ("Compiling {0} file(s) [{1}]" -f $stale.Count, $name)
    $depDir = Join-Path $group.ObjDir 'deps'
    New-Item -ItemType Directory -Force -Path $depDir | Out-Null
    $batchStart = [DateTime]::UtcNow.AddSeconds(-1)
    $clCode = Invoke-Tool 'cl.exe' (@($group.Flags) + @('/c', "/Fo$($group.ObjDir)\", '/sourceDependencies', $depDir) +
        @($stale | ForEach-Object { Get-NativeRelative $_.FullName })) -AllowFailure
    $recordedDeps = [Collections.Generic.List[string]]::new()
    foreach ($source in $stale) {
        $obj = Join-Path $group.ObjDir ($source.BaseName + '.obj')
        $depJson = Join-Path $depDir ($source.Name + '.json')
        if (!(Test-Path -LiteralPath $obj) -or !(Test-Path -LiteralPath $depJson)) { continue }
        if ($clCode -ne 0) {
            if ((Get-Item -LiteralPath $obj).LastWriteTimeUtc -lt $batchStart -or
                (Get-Item -LiteralPath $depJson).LastWriteTimeUtc -lt $batchStart) { continue }
        }
        $rel = Get-Relative $source.FullName
        $depList = @(Read-Dependencies $depDir $source)
        $compiled[$rel] = [ordered]@{
            hash = $hashes[$rel]
            flags = $fileFlags[$rel]
            deps = $depList
            depsHash = Get-DepsHash $depList
        }
        $recordedDeps.Add($depJson)
    }
    if ($recordedDeps.Count) {
        Save-Manifest $false
        # The checkpoint now owns the dependency list. Raw compiler sidecars are temporary.
        foreach ($json in $recordedDeps) {
            try { [IO.File]::Delete((Join-Path $root $json)) }
            catch { Write-Warning "Could not remove temporary dependency data: $json" }
        }
    }
    if ($clCode -ne 0) { Fail "cl.exe failed with exit code $clCode." }
}

if ($resourceStale) {
    Initialize-Msvc
    Write-Host 'Compiling resources [cordinal.rc]'
    Invoke-Tool 'rc.exe' (@('/nologo', "/fo$resPath") + $themeDefine + $liteDefines + @('src\cordinal.rc')) | Out-Null
    $resourceStale = $false
    $playerNeedsLink = $true
    $testNeedsLink = $true
    Save-Manifest $false
}

$tCompileEnd = $timer.Elapsed.TotalSeconds
$tLinkStart = $tCompileEnd
# --- link --------------------------------------------------------------------------------------

$appObjects = @()
foreach ($name in @('app', 'ipod', 'encode', 'slow', 'hot', 'mdct', 'avx', 'slow_noeh', 'ui', 'lite_stub')) {
    $appObjects += Get-Objects $groups[$name].ObjDir $groups[$name].Sources
}
$chipObjects = Get-Objects $groups['chiptune'].ObjDir $groups['chiptune'].Sources
$testObjects = Get-Objects $groups['tests'].ObjDir $groups['tests'].Sources
$stubObjects = Get-Objects $groups['stub'].ObjDir $groups['stub'].Sources

if ($Lite) {
    # Lite is strictly offline and omits USB HID headset polling: no winhttp, crypt32, ws2_32,
    # bcrypt, iphlpapi, xmllite, hid, or setupapi.
    $libraries = @('ucrt.lib', 'user32.lib', 'gdi32.lib', 'comctl32.lib', 'comdlg32.lib', 'shell32.lib',
        'shlwapi.lib', 'ole32.lib', 'oleaut32.lib', 'advapi32.lib', 'uxtheme.lib', 'dwmapi.lib',
        'd2d1.lib', 'dwrite.lib', 'runtimeobject.lib', 'shcore.lib', 'delayimp.lib')
    $libraries += @('comdlg32.dll', 'd2d1.dll', 'dwrite.dll') |
        ForEach-Object { "/DELAYLOAD:$_" }
} else {
    $libraries = @('ucrt.lib', 'user32.lib', 'gdi32.lib', 'comctl32.lib', 'comdlg32.lib', 'shell32.lib',
        'shlwapi.lib', 'ole32.lib', 'oleaut32.lib', 'advapi32.lib', 'uxtheme.lib', 'dwmapi.lib',
        'windowscodecs.lib', 'd2d1.lib', 'dwrite.lib', 'runtimeobject.lib', 'shcore.lib', 'winhttp.lib',
        'crypt32.lib', 'hid.lib', 'setupapi.lib', 'ws2_32.lib', 'bcrypt.lib', 'iphlpapi.lib', 'delayimp.lib')
    # DLLs that only some features use map on their first call instead of at startup: each one mapped
    # costs private pages and heap in every session, used or not. src/delayload.cpp loads them from
    # System32 only.
    $libraries += @('winhttp.dll', 'crypt32.dll', 'hid.dll', 'setupapi.dll', 'ws2_32.dll', 'bcrypt.dll',
        'iphlpapi.dll', 'xmllite.dll', 'comdlg32.dll', 'd2d1.dll', 'dwrite.dll', 'windowscodecs.dll') |
        ForEach-Object { "/DELAYLOAD:$_" }
}
$appExe = Join-Path $outDir $appName
$testExe = Join-Path $outDir $testName

# The two links run one after the other: side by side, their whole-program code generation competes
# and both take longer (measured November 3, 2026: 28 s together against 16 s in turn).
#
# cdpack decodes a code page at start-up when it holds any function tools/code-profile.txt lists, and
# leaves the rest compressed until first run. Unordered, the 0.7 MiB the scenarios run was spread over
# 2.5 MiB of pages; linked first, over 1.25 MiB (docs/memory.md, "Hot code linked first"). The order
# names come from the profile and the last link's map, so a cdpack build may link twice: once to get
# this build's names, once in that order. Other modes have no use for it and link once.
$codeOrder = Join-Path $objDir 'code-order.txt'
$codeOrderLinked = Join-Path $objDir 'code-order-linked.txt'
$codeProfile = Join-Path $PSScriptRoot $(if ($Lite) { 'code-profile-lite.txt' } else { 'code-profile.txt' })
$orderCode = $Cdpack -and (Test-Path -LiteralPath $codeProfile)
$linkOptFlags = if ($Fast) { @('/OPT:REF', '/OPT:NOICF', '/INCREMENTAL:NO') }
                else { @('/LTCG', '/OPT:REF', $(if ($env:CORDINAL_NO_ICF) { '/OPT:NOICF' } else { '/OPT:ICF' })) }
function Invoke-PlayerLink([string[]]$Extra = @()) {
    $ordered = $orderCode -and (Test-Path -LiteralPath $codeOrder)
    $order = if ($ordered) { @("/ORDER:@$codeOrder", '/IGNORE:4037', '/IGNORE:4065') } else { @() }
    $mapFlag = if ($Fast) { @() } else { @("/MAP:$mapPath") }
    Invoke-Tool 'link.exe' (@('/nologo', '/SUBSYSTEM:WINDOWS', '/MANIFEST:NO', '/DEBUG:NONE',
            '/NODEFAULTLIB:libucrt.lib', "/OUT:$appExe") + $linkOptFlags + $mapFlag + $order + $Extra +
            $appObjects + @($resPath) + $stubObjects + $chipObjects + $libraries) | Out-Null
    if (!$Fast) {
        $linkedWith = if ($ordered) { Get-Content -Raw -LiteralPath $codeOrder } else { '' }
        Set-Content -LiteralPath $codeOrderLinked -Value $linkedWith -NoNewline -Encoding ascii
    }
}
if (!$TestOnly -and ($playerNeedsLink -or !(Test-Path -LiteralPath $appExe))) {
    Initialize-Msvc
    Write-Host "Linking $appExe"
    Invoke-PlayerLink
    $appLinked = $true
}
if ($orderCode) {
    $python = @(if ($env:CDPACK_PYTHON) { $env:CDPACK_PYTHON } else { 'py.exe'; '-3.14' })
    & $python[0] @($python | Select-Object -Skip 1) (Join-Path $PSScriptRoot 'make-code-profile.py') --write-order `
        --map $mapPath --out $codeProfile --order $codeOrder
    if ($LASTEXITCODE) { Fail 'Writing the code order failed.' }
    $linkedWith = if (Test-Path -LiteralPath $codeOrderLinked) { Get-Content -Raw -LiteralPath $codeOrderLinked } else { '' }
    if ($linkedWith -ne (Get-Content -Raw -LiteralPath $codeOrder)) {
        Initialize-Msvc
        Write-Host "Linking $appName with the profiled code first"
        Invoke-PlayerLink
        $appLinked = $true
    }
}
# The release player is packed by stock UPX, so keep its call filter usable (Test-CallFilter). Checked
# on every release build, whichever mode last linked the player: moving one function to the front
# changes no behaviour and no size, only the distances the filter's markers depend on.
if ($StockNrv -and !(Test-CallFilter $appExe)) {
    Initialize-Msvc
    $orderFile = Join-Path $objDir 'call-filter-order.txt'
    $usable = $false
    foreach ($name in @(Get-OrderCandidates $mapPath 12)) {
        Write-Host "Relinking $appName so stock UPX can filter its calls (first: $name)"
        Set-Content -LiteralPath $orderFile -Value $name -Encoding ascii
        Invoke-PlayerLink @("/ORDER:@$orderFile")
        $appLinked = $true
        if (Test-CallFilter $appExe) { $usable = $true; break }
    }
    if (!$usable) {
        Write-Warning ('No tried function order leaves stock UPX a call-filter marker; the packed player will be ' +
            'about 200 KB larger (docs/size.md).')
    }
}
if ($testNeedsLink -or !(Test-Path -LiteralPath $testExe)) {
    Initialize-Msvc
    Write-Host "Linking $testExe"
    Invoke-Tool 'link.exe' (@('/nologo', '/SUBSYSTEM:CONSOLE', '/MANIFEST:NO', '/DEBUG:NONE',
            '/NODEFAULTLIB:libucrt.lib', "/OUT:$testExe") + $linkOptFlags +
        $appObjects + @($resPath) + $testObjects + $chipObjects + $libraries) | Out-Null
    $testLinked = $true
}

$tLinkEnd = $timer.Elapsed.TotalSeconds
$tPackStart = $tLinkEnd
# --- publish -----------------------------------------------------------------------------------

$pubApp = Join-Path $publishDir $appName
$pubTest = Join-Path $publishDir $testName
$modeChanged = !$TestOnly -and $oldMode -ne $mode
$packingChanged = !$TestOnly -and (!$old -or $old.packing -ne $packingHash)
$testNeedsPublish = !$Fast -and ($testLinked -or $testNeedsPublish)
$packedThisRun = $false
if ($Fast -or $TestOnly) {
    # Fast and test-only builds stay in their development directories.
} elseif ($Unpacked) {
    if ($appLinked -or $modeChanged -or !(Test-Path -LiteralPath $pubApp)) {
        Copy-Item -LiteralPath $appExe -Destination $pubApp -Force
    }
    if ($testNeedsPublish -or $modeChanged -or !(Test-Path -LiteralPath $pubTest)) {
        Copy-Item -LiteralPath $testExe -Destination $pubTest -Force
    }
} elseif ($appLinked -or $testNeedsPublish -or $modeChanged -or $packingChanged -or
    !(Test-Path -LiteralPath $pubApp) -or
    !(Test-Path -LiteralPath $pubTest)) {
    Write-Host 'Packing the published pair'
    & (Join-Path $PSScriptRoot 'pack-release.ps1') -Experimental:$Experimental `
        -ExperimentalAddresses:$ExperimentalAddresses -Cdpack:$Cdpack -StockNrv:$StockNrv -Lite:$Lite
    $packedThisRun = $true
}

# Sandbox workspaces can label new files Low integrity. Windows then launches even a double-clicked
# player at Low integrity, which cannot save its normal AppData profile. Publish at Medium instead,
# but only for binaries actually written during this build (saves 2-4 process spawns on no-op builds).
$writtenTargets = [Collections.Generic.List[string]]::new()
if ($Fast) {
    if ($appLinked) { $writtenTargets.Add($appExe) }
    if ($testLinked) { $writtenTargets.Add($testExe) }
} elseif ($TestOnly) {
    if ($testLinked) { $writtenTargets.Add($testExe) }
} else {
    if ($appLinked -or $modeChanged -or $packedThisRun) { $writtenTargets.Add($appExe); $writtenTargets.Add($pubApp) }
    if ($testNeedsPublish -or $modeChanged -or $packedThisRun) { $writtenTargets.Add($testExe); $writtenTargets.Add($pubTest) }
}
foreach ($exe in ($writtenTargets | Select-Object -Unique)) {
    if (!(Test-Path -LiteralPath $exe)) { continue }
    & icacls.exe $exe /setintegritylevel M | Out-Null
    if ($LASTEXITCODE -ne 0) { Fail "icacls failed for $exe." }
}

if ($appLinked -or $testLinked -or (!$TestOnly -and $testNeedsPublish) -or
    $modeChanged -or $packingChanged -or $rebuildAll -or !(Test-Path -LiteralPath $manifestPath)) {
    if ($appLinked) { $playerNeedsLink = $false }
    if ($testLinked) { $testNeedsLink = $false }
    if (!$TestOnly) { $testNeedsPublish = $false }
    Save-Manifest (!$TestOnly)
}

$sizeTarget = if ($TestOnly) { $testExe }
              elseif ($Fast) { $appExe }
              else { $pubApp }
if (Test-Path -LiteralPath $sizeTarget) {
    $size = (Get-Item -LiteralPath $sizeTarget).Length
    if (!$TestOnly) {
        $sizeRecord = "$objDir\last-size-$mode$(if ($Themes) { '-themes' }).txt"
        $delta = ''
        if (Test-Path -LiteralPath $sizeRecord) {
            $previous = 0L
            if ([long]::TryParse((Get-Content -Raw -LiteralPath $sizeRecord).Trim(), [ref]$previous) -and $previous -ne $size) {
                $delta = ' ({0:+#,0;-#,0} since the last {1} build)' -f ($size - $previous), $mode
            }
        }
        Set-Content -LiteralPath $sizeRecord -Value $size -Encoding ASCII
        Write-Host ("Built executable ({0}): {1:N0} bytes{2}" -f $mode, $size, $delta)
    } else {
        Write-Host ("Built test companion ({0}): {1:N0} bytes" -f $mode, $size)
    }
    # Checked on every build, rebuilt or not, so an over-budget player keeps failing until it shrinks
    # or the budget is raised. A development build is not packed, so it has no budget.
    if (!$Unpacked -and $size -gt $SizeBudget) {
        Fail (('{0} is {1:N0} bytes, {2:N0} over its {3:N0}-byte budget. Make it smaller, or ' +
               'raise $SizeBudget in tools\build.ps1 and say why in docs\size.md.') -f $pubApp, $size, ($size - $SizeBudget), $SizeBudget)
    }
}
# The improvement loop's build observation (tools\optimization-checkpoint.ps1) is paused with the loop
# for the finishing release (AGENTS.md); run that script by hand to record one.
$tPackEnd = $timer.Elapsed.TotalSeconds
$parts = [Collections.Generic.List[string]]::new()
$parts.Add(("scan {0:N1}s" -f $tScanEnd))
if ($tCompileEnd - $tCompileStart -ge 0.05) { $parts.Add(("compile {0:N1}s" -f ($tCompileEnd - $tCompileStart))) }
if ($tLinkEnd - $tLinkStart -ge 0.05) { $parts.Add(("link {0:N1}s" -f ($tLinkEnd - $tLinkStart))) }
if ($tPackEnd - $tPackStart -ge 0.05) { $parts.Add(("pack {0:N1}s" -f ($tPackEnd - $tPackStart))) }
Write-Host ("Build finished in {0:N1}s ({1})." -f $timer.Elapsed.TotalSeconds, ($parts -join ', '))
