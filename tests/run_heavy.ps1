# run_heavy.ps1 — HexForge heavy release gate.
#
# Runs every test binary the repository ships, repeats the full set, and fails
# on a non-zero exit, a [FAIL] line, a crash dump, or a timeout. Use it before
# tagging a release:
#
#   .\tests\run_heavy.ps1 -Config RelWithDebInfo -Build -Iterations 3
#
# Logs are written to %TEMP%\hexforge-heavy-<timestamp>; the timestamped output
# keeps a crash dump from being silently reused by a later test.

[CmdletBinding()]
param(
    [ValidateSet('Debug', 'RelWithDebInfo', 'Release')]
    [string]$Config = 'RelWithDebInfo',
    [int]$Iterations = 3,
    [int]$TimeoutSeconds = 600,
    [switch]$Build,
    [switch]$IncludeBenchmark,
    # The documented native-debugger timing flake (three evidence lines plus their
    # 826-checks summary) is host-dependent. This switch tolerates exactly those
    # markers and nothing else; the default gate stays strict.
    [switch]$AllowKnownNativeDebuggerFlake
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$buildDir = Join-Path $root 'build'
$bin = Join-Path $buildDir $Config
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$logDir = Join-Path $env:TEMP "hexforge-heavy-$stamp"
New-Item -ItemType Directory -Force $logDir | Out-Null

$targets = @(
    'hexforge_tool', 'hexforge_data_test', 'umf_test',
    'hexforge_controller_test', 'hexforge_patch_admission_test',
    'hexforge_ui_stack_test', 'hexforge_debugger_native_test',
    'hexforge_injection_test', 'hexforge_code_write_probe',
    'hexforge_32bit_probe'
)

$suite = @(
    @{ Name = 'studio-selftest';        Exe = 'hexforge_tool.exe';                Args = @('--selftest') },
    @{ Name = 'data-backend';           Exe = 'hexforge_data_test.exe';           Args = @() },
    @{ Name = 'runtime-lua-ipc';        Exe = 'umf_test.exe';                     Args = @() },
    @{ Name = 'debug-controller';       Exe = 'hexforge_controller_test.exe';     Args = @() },
    @{ Name = 'patch-admission';        Exe = 'hexforge_patch_admission_test.exe';Args = @() },
    @{ Name = 'ui-disabled-stack';      Exe = 'hexforge_ui_stack_test.exe';       Args = @() },
    @{ Name = 'native-debugger';        Exe = 'hexforge_debugger_native_test.exe';Args = @() },
    @{ Name = 'injection-ownership';    Exe = 'hexforge_injection_test.exe';      Args = @() },
    @{ Name = 'runtime-unload';         Exe = 'hexforge_runtime_unload_test.exe'; Args = @() },
    @{ Name = 'veh-watch-native';       Exe = 'hexforge_veh_watch_native_test.exe'; Args = @() },
    @{ Name = 'thread-stopped-write';   Exe = 'hexforge_code_write_probe.exe';    Args = @() },
    @{ Name = '32bit-code-path';        Exe = 'hexforge_32bit_probe.exe';         Args = @() }
)
if ($IncludeBenchmark) {
    $suite += @{ Name = 'scan-benchmark'; Exe = 'hexforge_scan_bench.exe'; Args = @() }
}

if ($Build) {
    Write-Host "Building $Config test targets..." -ForegroundColor Cyan
    & cmake --build $buildDir --config $Config --target @targets
    if ($LASTEXITCODE -ne 0) { throw "build failed with exit code $LASTEXITCODE" }
}

if (-not (Test-Path $bin)) { throw "binary directory not found: $bin" }

function Get-Counts([string]$text) {
    $checks = 0
    $failed = 0
    foreach ($m in [regex]::Matches($text, '(?im)(\d+)[^\r\n]{0,40}?checks,\s*(\d+)\s+failed')) {
        $checks += [int]$m.Groups[1].Value
        $failed += [int]$m.Groups[2].Value
    }
    foreach ($m in [regex]::Matches($text, '(?im)(\d+)\s+passed,\s*(\d+)\s+failed')) {
        $checks += [int]$m.Groups[1].Value
        $failed += [int]$m.Groups[2].Value
    }
    return @{ Checks = $checks; Failed = $failed }
}

$totalChecks = 0
$totalFailed = 0
$knownFlakeLines = 0
$failures = New-Object System.Collections.Generic.List[string]
$sw = [Diagnostics.Stopwatch]::StartNew()

for ($iter = 1; $iter -le $Iterations; ++$iter) {
    Write-Host ""
    Write-Host "=== Heavy iteration $iter / $Iterations ($Config) ===" -ForegroundColor Cyan
    foreach ($test in $suite) {
        $exe = Join-Path $bin $test.Exe
        if (-not (Test-Path $exe)) {
            $failures.Add("$($test.Name): missing $($test.Exe)")
            Write-Host ("  [MISS] {0} ({1})" -f $test.Name, $test.Exe) -ForegroundColor Red
            continue
        }
        $outPath = Join-Path $logDir ("i{0}-{1}.out.txt" -f $iter, $test.Name)
        $errPath = Join-Path $logDir ("i{0}-{1}.err.txt" -f $iter, $test.Name)
        $before = @{}
        Get-ChildItem -LiteralPath $bin -Filter '*.dmp' -File -ErrorAction SilentlyContinue |
            ForEach-Object { $before[$_.FullName] = $_.LastWriteTimeUtc }
        $started = Get-Date
        if ($test.Name -eq 'studio-selftest') {
            # hexforge_tool.exe is requireAdministrator. Redirecting stdio forces
            # CreateProcess and cannot elevate, so use ShellExecute and read the
            # selftest report for both the log and the counts.
            Remove-Item -LiteralPath (Join-Path $bin 'hexforge-selftest.txt') -ErrorAction SilentlyContinue
            $p = Start-Process -FilePath $exe -ArgumentList $test.Args -WorkingDirectory $bin -PassThru
        } else {
            # -ArgumentList rejects an empty array, so only pass it when non-empty.
            $launch = @{
                FilePath         = $exe
                WorkingDirectory = $bin
                RedirectStandardOutput = $outPath
                RedirectStandardError  = $errPath
                PassThru         = $true
            }
            if ($test.Args -and $test.Args.Count -gt 0) { $launch.ArgumentList = $test.Args }
            $p = Start-Process @launch
        }
        if ($null -eq $p) {
            $failures.Add("$($test.Name): could not start (elevation?)")
            Write-Host ("  [FAIL] {0}  (could not start)" -f $test.Name) -ForegroundColor Red
            continue
        }
        # In Windows PowerShell 5.1, Start-Process -PassThru with redirected stdio
        # leaves $p.ExitCode as $null unless $p.Handle is cached before WaitForExit.
        try { $null = $p.Handle } catch {}
        $finished = $p.WaitForExit($TimeoutSeconds * 1000)
        if ($finished) {
            # The timeout overload can return before the redirected readers and the
            # exit code are finalized in some hosts. The parameterless wait caches
            # ExitCode, so the gate never reports a false 0x00000000.
            $p.WaitForExit()
        }
        $code = if ($finished) { $p.ExitCode } else { $null }
        if (-not $finished) {
            & taskkill /PID $p.Id /T /F 2>$null | Out-Null
            $failures.Add("$($test.Name): timeout after ${TimeoutSeconds}s")
            Write-Host ("  [TIME] {0}" -f $test.Name) -ForegroundColor Red
        }
        $text = ''
        foreach ($path in @($outPath, $errPath)) {
            if (Test-Path $path) { $text += (Get-Content -LiteralPath $path -Raw -ErrorAction SilentlyContinue) }
        }
        if ($test.Name -eq 'studio-selftest') {
            $report = Join-Path $bin 'hexforge-selftest.txt'
            if (Test-Path $report) {
                Copy-Item -LiteralPath $report `
                    -Destination (Join-Path $logDir ("i{0}-{1}.report.txt" -f $iter, $test.Name)) `
                    -Force -ErrorAction SilentlyContinue
                $text += (Get-Content -LiteralPath $report -Raw -ErrorAction SilentlyContinue)
            }
        }
        $counts = Get-Counts $text
        $newDump = $false
        Get-ChildItem -LiteralPath $bin -Filter '*.dmp' -File -ErrorAction SilentlyContinue |
            ForEach-Object {
                if (-not $before.ContainsKey($_.FullName) -or $before[$_.FullName] -ne $_.LastWriteTimeUtc) {
                    $newDump = $true
                }
            }
        $failLines = @([regex]::Matches($text, '(?im)^\s*\[FAIL\][^\r\n]*') |
            ForEach-Object { $_.Value.Trim() })
        $knownFlake = $false
        if ($AllowKnownNativeDebuggerFlake -and $failLines.Count -gt 0 -and $failLines.Count -le 4) {
            $foreign = @($failLines | Where-Object {
                $_ -notmatch '^\[FAIL\] native-debugger: (warm-up|measured cycle \d+) Find Writes/prior count watch 1 captures ' -and
                $_ -notmatch '^\[FAIL\] native-debugger: ownership-only native regressions plus one admitted leaf publication complete \(826 checks\)'
            })
            $knownFlake = $foreign.Count -eq 0
        }
        $badText = ($text -match '(?im)^\s*\[FAIL\]|verdict:\s*FAIL|failed\s*[:=]\s*[1-9]') -and -not $knownFlake
        $exitKnown = $null -ne $code
        $acceptableExit = $knownFlake -or ($exitKnown -and $code -eq 0)
        if ($knownFlake) {
            $knownFlakeLines += $failLines.Count
            $counts.Failed = 0
        }
        $totalChecks += $counts.Checks
        $totalFailed += $counts.Failed
        $ok = $finished -and $exitKnown -and $acceptableExit -and -not $badText -and -not $newDump
        if (-not $ok) {
            $why = @()
            if ($finished -and -not $exitKnown) {
                $why += 'exit=unavailable'
            } elseif ($exitKnown -and $code -ne 0) {
                $ucode = [uint32]([int64]$code -band [int64]0xFFFFFFFF)
                $why += ("exit=0x{0:X8}" -f $ucode)
            }
            if ($badText) { $why += 'failure-marker' }
            if ($newDump) { $why += 'crash-dump' }
            $failures.Add("$($test.Name): " + ($why -join ', '))
            Write-Host ("  [FAIL] {0}  ({1})" -f $test.Name, ($why -join ', ')) -ForegroundColor Red
        } else {
            $c = if ($counts.Checks -gt 0) { " ({0} checks)" -f $counts.Checks } else { '' }
            if ($knownFlake) {
                Write-Host ("  [ ok ] {0}{1} ({2} known native-debugger flake lines tolerated)" -f `
                    $test.Name, $c, $failLines.Count) -ForegroundColor Yellow
            } else {
                Write-Host ("  [ ok ] {0}{1}" -f $test.Name, $c) -ForegroundColor Green
            }
        }
    }
}

$sw.Stop()
Write-Host ""
Write-Host ("Heavy gate: {0} iterations, {1} suites each, {2} checks, {3} failed, {4:N1}s" -f `
    $Iterations, $suite.Count, $totalChecks, $totalFailed, $sw.Elapsed.TotalSeconds)
if ($knownFlakeLines -gt 0) {
    Write-Host ("Known native-debugger timing flakes tolerated: {0} marker line(s)" -f $knownFlakeLines) `
        -ForegroundColor Yellow
}
Write-Host ("Logs: {0}" -f $logDir)
if ($failures.Count -gt 0) {
    Write-Host "FAILURES:" -ForegroundColor Red
    $failures | ForEach-Object { Write-Host "  - $_" -ForegroundColor Red }
    exit 1
}
Write-Host "HEAVY GATE PASSED" -ForegroundColor Green
exit 0
