# Rotation for finished, automatically named test runs. An explicit log or keep-files run never
# gets the marker, and a live or interrupted runner cannot be swept by a concurrent invocation.
function Remove-CordinalTestDirectory([string]$Path) {
    try { [IO.Directory]::Delete($Path, $true) }
    catch [IO.DirectoryNotFoundException] {} # Another runner already removed it.
    catch { Write-Warning "Could not prune $Path - $($_.Exception.Message)" }
}

function Complete-CordinalTestRun([string]$ResultDir) {
    $marker = '.cordinal-test-run'
    try {
        $current = Get-Item -LiteralPath $ResultDir -ErrorAction Stop
        $root = $current.Parent
        $reparse = [IO.FileAttributes]::ReparsePoint
        for ($dir = $current; $dir; $dir = $dir.Parent) {
            if ($dir.Attributes -band $reparse) { return }
        }
        [IO.File]::WriteAllText((Join-Path $current.FullName $marker), '1')
        $runs = @(Get-ChildItem -LiteralPath $root.FullName -Directory | Where-Object {
            $_.Name -match '^\d{8}-\d{6}-\d{3}-(\d+|test|build|doctor|setup)$' -and !($_.Attributes -band $reparse) -and
                [IO.File]::Exists((Join-Path $_.FullName $marker))
        } | Sort-Object Name -Descending)

        $diagnosticRuns = 0
        for ($index = 0; $index -lt $runs.Count; $index++) {
            $run = $runs[$index]
            if ($index -ge 40 -and $run.FullName -ne $current.FullName) {
                Remove-CordinalTestDirectory $run.FullName
                continue
            }
            $children = @(Get-ChildItem -LiteralPath $run.FullName -Directory)
            $scratch = @($children | Where-Object { $_.Name -eq 'artifacts' -or $_.Name -like '*.log.files' })
            foreach ($repeat in ($children | Where-Object { $_.Name -match '^run-\d{3,4}$' -and !($_.Attributes -band $reparse) })) {
                $scratch += @(Get-ChildItem -LiteralPath $repeat.FullName -Directory -Filter '*.log.files')
            }
            if (!$scratch.Count) { continue }
            $diagnosticRuns++
            if ($diagnosticRuns -gt 5 -and $run.FullName -ne $current.FullName) {
                foreach ($dir in $scratch) { Remove-CordinalTestDirectory $dir.FullName }
            }
        }
    } catch {
        # A second completed runner may have pruned the same path, or a reader may still have it open.
        Write-Warning "Could not rotate test results: $($_.Exception.Message)"
    }
}
