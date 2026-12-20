# Release packing with cordinal's own packer (cdpack/). Python runs the build-time encoder and
# verifier: CDPACK_PYTHON names one (release CI sets it), else the py launcher's 3.14.
param([string]$BuildDir, [switch]$Lite)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (!$BuildDir) { $BuildDir = Join-Path $root 'build' }
$BuildDir = (Resolve-Path -LiteralPath $BuildDir).Path
$source = Join-Path $root 'cdpack'
$tools = Join-Path $BuildDir 'tools\cdpack'
if (!(Test-Path -LiteralPath (Join-Path $source 'tools\build.ps1'))) { throw 'Bundled cdpack sources are missing.' }
& (Join-Path $source 'tools\build.ps1') -Out $tools -SkipFixtures
$publishDir = if ($Lite) { Join-Path $BuildDir 'lite' } else { $BuildDir }
$unpackedDir = if ($Lite) { Join-Path $BuildDir 'lite\unpacked' } else { Join-Path $BuildDir 'unpacked' }
$appName = if ($Lite) { 'cordinal-lite.exe' } else { 'cordinal.exe' }
$testName = if ($Lite) { 'cordinal-lite-test.exe' } else { 'cordinal-test.exe' }
$stage = (New-Item -ItemType Directory -Path (Join-Path $BuildDir ('cdpack-' + [Guid]::NewGuid().ToString('N')))).FullName
$reports = @()
try {
$python = @(if ($env:CDPACK_PYTHON) { $env:CDPACK_PYTHON } else { 'py.exe'; '-3.14' })
# The profile lists the functions the player runs as hashes of their bytes, so a relink does not
# age it; the map turns those hashes into the addresses of this build. Only the player has a map,
# so only it is packed with code decoded on demand. Without both files the packager makes an
# ordinary, all-eager image.
$profile = Join-Path $root $(if ($Lite) { 'tools\code-profile-lite.txt' } else { 'tools\code-profile.txt' })
$map = Join-Path $BuildDir $(if ($Lite) { 'lite\cordinal-lite.map' } else { 'cordinal.map' })
$hot = @()
if ((Test-Path -LiteralPath $profile) -and (Test-Path -LiteralPath $map)) {
    $hot = @('--profile', $profile, '--map', $map)
}
function Format-Arg([string]$Arg) {
    if ($Arg -match '[\s"]') { return '"' + ($Arg -replace '"', '\"') + '"' }
    return $Arg
}
$packScript = Join-Path $source 'tools\pack.py'
$procs = New-Object Collections.Generic.List[hashtable]
foreach ($name in @($appName, $testName)) {
    $native = Join-Path $unpackedDir $name
    $packed = Join-Path $stage $name
    $report = Join-Path $stage ($name + '.json')
    # The companion has no map, so no cold code; it is still restored into private memory as the
    # player is, so its whole self-test runs against the detached layout (cdpack/spec.md).
    # @() outside the if: PowerShell unrolls a one-element array an if returns (tools/build.ps1).
    $extra = @(if ($name -eq $appName) { if ($hot.Count) { $hot } else { '--detach' } } else { '--detach' })
    $allArgs = @($python | Select-Object -Skip 1) + @($packScript, 'pack', $native, $packed,
        '--tools', $tools, '--report', $report) + $extra
    $psi = New-Object Diagnostics.ProcessStartInfo
    $psi.FileName = $python[0]
    $psi.Arguments = ($allArgs | ForEach-Object { Format-Arg ([string]$_) }) -join ' '
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.CreateNoWindow = $true
    $p = [Diagnostics.Process]::Start($psi)
    $procs.Add(@{
        Name = $name
        Report = $report
        Proc = $p
        OutTask = $p.StandardOutput.ReadToEndAsync()
        ErrTask = $p.StandardError.ReadToEndAsync()
    })
}
$packFailure = $null
foreach ($entry in $procs) {
    $entry.Proc.WaitForExit()
    $stdout = $entry.OutTask.GetAwaiter().GetResult()
    $stderr = $entry.ErrTask.GetAwaiter().GetResult()
    $code = $entry.Proc.ExitCode
    $entry.Proc.Dispose()
    if ($stdout) { Write-Host $stdout.TrimEnd() }
    if ($stderr) { Write-Host $stderr.TrimEnd() }
    if ($code -ne 0) {
        if (!$packFailure) { $packFailure = "Independent packing/verification failed: $($entry.Name)" }
        continue
    }
    $result = Get-Content -Raw -LiteralPath $entry.Report | ConvertFrom-Json
    # Each profiled function the build no longer has may run at start-up from a cold chunk and pull
    # its whole block in: two days after a refresh, 98.3% still matched and 7 of 12 cold chunks
    # decoded at first start (docs/memory.md, "Code profile matched by name").
    if ($result.ProfileLines -and $result.ProfileMatched / $result.ProfileLines -lt 0.99) {
        Write-Warning (("The code profile matches {0} of its {1} functions; refresh it with " -f
            $result.ProfileMatched, $result.ProfileLines) + 'py -3 tools/make-code-profile.py after build.bat unpacked.')
    }
    $reports += $result
}
if ($packFailure) { throw $packFailure }
# The standalone verifier has already compared every original file byte and visible resource.
# Publish neither executable until both checks pass, matching the stock pipeline's pair contract.
foreach ($name in @($appName, $testName)) {
    Copy-Item -LiteralPath (Join-Path $stage $name) -Destination (Join-Path $publishDir $name) -Force
    & icacls.exe (Join-Path $publishDir $name) /setintegritylevel M | Out-Null
    if ($LASTEXITCODE) { throw "Cannot set integrity label: $name" }
}
$reportFile = if ($Lite) { Join-Path $publishDir 'packing-lite.json' } else { Join-Path $BuildDir 'packing.json' }
$reports | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $reportFile -Encoding UTF8
} finally {
    if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force -ErrorAction SilentlyContinue }
}
& (Join-Path $PSScriptRoot 'check-size.ps1') -Exe (Join-Path $publishDir $appName) `
    -UnpackedExe (Join-Path $unpackedDir $appName)
