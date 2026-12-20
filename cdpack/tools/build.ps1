# Build only our own sources with the installed compiler; no vendor or UPX stub toolchain.
param([string]$Out, [switch]$SkipFixtures, [switch]$Force)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (!$Out) { $Out = Join-Path $repo 'build\cdpack' }
$Out = (New-Item -ItemType Directory -Force -Path $Out).FullName
$compiler = (Get-Command clang++.exe -ErrorAction Stop).Source
# CDPACK_PYTHON names the interpreter (release CI sets it); otherwise the py launcher's 3.14.
$python = if ($env:CDPACK_PYTHON) { $env:CDPACK_PYTHON } else { (Get-Command py.exe -ErrorAction Stop).Source }
# @() outside the if: PowerShell unrolls a one-element array an if returns, and splatting the bare
# string '-3.14' passes it one character at a time, so Python read a script from stdin and waited.
$pythonArgs = @(if (!$env:CDPACK_PYTHON) { '-3.14' })

# Incremental stamp cache keyed by compiler identity + exact source/header SHA-256 hashes.
$sha = [Security.Cryptography.SHA256]::Create()
function Get-FileKey([string]$Path) {
    $stream = [IO.File]::OpenRead($Path)
    try { return [BitConverter]::ToString($sha.ComputeHash($stream)).Replace('-', '') }
    finally { $stream.Dispose() }
}
function Get-TargetKey([string]$CompilerKey, [string[]]$RelPaths) {
    $parts = New-Object Collections.Generic.List[string]
    $parts.Add($CompilerKey)
    foreach ($rel in $RelPaths) { $parts.Add("$rel=$(Get-FileKey (Join-Path $repo $rel))") }
    $bytes = [Text.Encoding]::UTF8.GetBytes($parts -join "`n")
    return [BitConverter]::ToString($sha.ComputeHash($bytes)).Replace('-', '')
}
$compilerVer = (& $compiler --version | Select-Object -First 1)
$compilerKey = "$compiler|$compilerVer"
$stampPath = Join-Path $Out '.build-stamp.json'
$stamp = @{}
if (!$Force -and (Test-Path -LiteralPath $stampPath)) {
    try {
        $oldStamp = Get-Content -LiteralPath $stampPath -Raw | ConvertFrom-Json
        foreach ($prop in $oldStamp.PSObject.Properties) { $stamp[$prop.Name] = [string]$prop.Value }
    } catch { $stamp = @{} }
}
$dirty = $false
function Test-TargetStale([string]$OutName, [string]$Key) {
    if ($Force) { return $true }
    if (!(Test-Path -LiteralPath (Join-Path $Out $OutName))) { return $true }
    return $stamp[$OutName] -ne $Key
}

$flags = @('-std=c++20', '-O2', '-Wall', '-Wextra')
$commonHdrs = @('cdpack/src/decoder/stream.h', 'cdpack/src/filter.h', 'cdpack/src/format.h', 'cdpack/tools/build.ps1')

$decodeKey = Get-TargetKey $compilerKey (@('cdpack/tests/decode.cpp') + $commonHdrs)
$encodeKey = Get-TargetKey $compilerKey (@('cdpack/src/encoder/encode.cpp') + $commonHdrs)
$loaderKey = Get-TargetKey $compilerKey (@('cdpack/src/stub/loader.cpp', 'cdpack/tools/pack.py') + $commonHdrs)

$jobs = New-Object Collections.Generic.List[hashtable]
if (Test-TargetStale 'decode.exe' $decodeKey) {
    $jobs.Add(@{ Name = 'decode.exe'; Key = $decodeKey; Label = 'Host decoder'
        Args = $flags + @((Join-Path $repo 'cdpack/tests/decode.cpp'), '-o', (Join-Path $Out 'decode.exe')) })
}
if (Test-TargetStale 'encode.exe' $encodeKey) {
    $jobs.Add(@{ Name = 'encode.exe'; Key = $encodeKey; Label = 'Host encoder'
        Args = @('-std=c++20', '-O3', '-Wall', '-Wextra', (Join-Path $repo 'cdpack/src/encoder/encode.cpp'), '-o', (Join-Path $Out 'encode.exe')) })
}
$stubRebuilt = $false
if (Test-TargetStale 'loader.exe' $loaderKey) {
    $stubFlags = @('-std=c++20', '-Os', '-Wall', '-Wextra', '-ffreestanding', '-fno-builtin', '-fno-exceptions', '-fno-rtti',
        '-fno-stack-protector', '-fno-asynchronous-unwind-tables', '-fno-unwind-tables', '-fno-jump-tables',
        '-mno-red-zone', '-mgeneral-regs-only', '-fstack-usage', '-nostdlib',
        '-Wl,--entry,cdp_entry,--image-base,0,--section-alignment,16,--file-alignment,16,--no-seh,--disable-auto-import,--no-insert-timestamp,--build-id=none')
    $jobs.Add(@{ Name = 'loader.exe'; Key = $loaderKey; Label = 'Freestanding loader'
        Args = $stubFlags + @((Join-Path $repo 'cdpack/src/stub/loader.cpp'), '-o', (Join-Path $Out 'loader.exe')) })
    $stubRebuilt = $true
}
if (!$SkipFixtures) {
    $peFixKey = Get-TargetKey $compilerKey @('cdpack/tests/pe_fixture.cpp', 'cdpack/tools/build.ps1')
    foreach ($kind in @('exe', 'dll')) {
        $name = "fixture.$kind"
        if (Test-TargetStale $name $peFixKey) {
            $fixtureFlags = @('-std=c++20', '-O2', '-fno-stack-protector', '-nostdlib',
                '-Wl,--entry,fixture_entry,--no-insert-timestamp,--delayload=version.dll')
            if ($kind -eq 'dll') { $fixtureFlags += @('-DCDP_TEST_DLL', '-shared') }
            $jobs.Add(@{ Name = $name; Key = $peFixKey; Label = "PE $kind fixture"
                Args = $fixtureFlags + @((Join-Path $repo 'cdpack/tests/pe_fixture.cpp'), '-o', (Join-Path $Out $name), '-lkernel32', '-lversion') })
        }
    }
    $dllHostKey = Get-TargetKey $compilerKey @('cdpack/tests/dll_host.cpp', 'cdpack/tools/build.ps1')
    if (Test-TargetStale 'dll-host.exe' $dllHostKey) {
        $jobs.Add(@{ Name = 'dll-host.exe'; Key = $dllHostKey; Label = 'DLL host'
            Args = $flags + @((Join-Path $repo 'cdpack/tests/dll_host.cpp'), '-o', (Join-Path $Out 'dll-host.exe')) })
    }
}

if ($jobs.Count -eq 1) {
    $j = $jobs[0]
    & $compiler @($j.Args)
    if ($LASTEXITCODE) { throw "$($j.Label) build failed." }
    $stamp[$j.Name] = $j.Key
    $dirty = $true
} elseif ($jobs.Count -gt 1) {
    # Compile stale independent tools in parallel.
    $procs = New-Object Collections.Generic.List[hashtable]
    foreach ($j in $jobs) {
        $psi = New-Object Diagnostics.ProcessStartInfo
        $psi.FileName = $compiler
        $psi.Arguments = ($j.Args | ForEach-Object { if ($_ -match '\s') { '"' + $_ + '"' } else { $_ } }) -join ' '
        $psi.UseShellExecute = $false
        $psi.RedirectStandardOutput = $true
        $psi.RedirectStandardError = $true
        $psi.CreateNoWindow = $true
        $p = [Diagnostics.Process]::Start($psi)
        $outTask = $p.StandardOutput.ReadToEndAsync()
        $errTask = $p.StandardError.ReadToEndAsync()
        $procs.Add(@{ Job = $j; Proc = $p; OutTask = $outTask; ErrTask = $errTask })
    }
    $failed = $null
    foreach ($entry in $procs) {
        $entry.Proc.WaitForExit()
        $stdout = $entry.OutTask.GetAwaiter().GetResult()
        $stderr = $entry.ErrTask.GetAwaiter().GetResult()
        if ($stdout) { Write-Host $stdout.TrimEnd() }
        if ($stderr) { Write-Host $stderr.TrimEnd() }
        if ($entry.Proc.ExitCode -ne 0) {
            $failed = "$($entry.Job.Label) build failed (exit $($entry.Proc.ExitCode))."
        } else {
            $stamp[$entry.Job.Name] = $entry.Job.Key
            $dirty = $true
        }
        $entry.Proc.Dispose()
    }
    if ($failed) {
        if ($dirty) { $stamp | ConvertTo-Json -Compress | Set-Content -LiteralPath $stampPath -Encoding UTF8 }
        throw $failed
    }
}

if ($stubRebuilt) {
    & $python @pythonArgs (Join-Path $repo 'cdpack/tools/pack.py') check-loader (Join-Path $Out 'loader.exe')
    if ($LASTEXITCODE) {
        $stamp.Remove('loader.exe')
        $dirty = $true
        throw 'Loader is not self-contained.'
    }
}
if ($dirty) {
    $stamp | ConvertTo-Json -Compress | Set-Content -LiteralPath $stampPath -Encoding UTF8
}
