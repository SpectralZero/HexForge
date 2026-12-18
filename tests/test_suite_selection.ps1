# Run after building umf_test. Override -Runner for other build directories.
param([string]$Runner = "$PSScriptRoot\..\build\Debug\umf_test.exe")

$ErrorActionPreference = 'Stop'
$start = New-Object System.Diagnostics.ProcessStartInfo
$start.FileName = (Resolve-Path -LiteralPath $Runner).Path
$start.UseShellExecute = $false
$start.RedirectStandardOutput = $true
$start.RedirectStandardError = $true

foreach ($suite in 'manfiest', 'manifest', 'MANIFEST') {
    # Only change the child process's environment.
    $start.EnvironmentVariables['UMF_TEST_ONLY'] = $suite
    $process = [System.Diagnostics.Process]::Start($start)
    try {
        $errors = $process.StandardError.ReadToEndAsync()
        $output = $process.StandardOutput.ReadToEnd()
        $process.WaitForExit()
        $stderr = $errors.GetAwaiter().GetResult()
        $code = $process.ExitCode
    } finally {
        $process.Dispose()
    }

    if ($suite -eq 'manfiest') {
        $passed = $code -eq 1 -and $stderr.Contains($suite)
    } else {
        $headers = [regex]::Matches($output, '(?m)^\[\w+\]\r?$')
        $passed = $code -eq 0 -and $headers.Count -eq 1 -and $headers[0].Value.Trim() -eq '[manifest]'
    }
    if (-not $passed) {
        throw "Unexpected result for UMF_TEST_ONLY=$suite (exit $code): $stderr $output"
    }
    Write-Host "PASS UMF_TEST_ONLY=$suite (exit $code)"
}
