# update_map.ps1 — regenerate or verify the living project map.
#
#   .\tools\update_map.ps1           regenerate docs/SYMBOLS.md and the
#                                    generated blocks in docs/ARCHITECTURE.md
#   .\tools\update_map.ps1 -Check    verify they are current; exit 1 if stale
#
# The generator also verifies that backticked repository paths exist and that
# local Markdown links resolve. CI runs -Check, so a stale map fails the build.

[CmdletBinding()]
param(
    [switch]$Check
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$generator = Join-Path $root 'tools\gen_index.py'

if (-not (Test-Path -LiteralPath $generator -PathType Leaf)) {
    throw "generator not found: $generator"
}

$python = Get-Command python -ErrorAction SilentlyContinue
if (-not $python) {
    $python = Get-Command py -ErrorAction SilentlyContinue
}
if (-not $python) {
    throw "Python 3 is required to generate the map. Install Python 3.12+ and ensure 'python' is on PATH."
}

& $python.Source $generator --check 2>&1 | ForEach-Object { Write-Host $_ }
if ($Check) {
    exit $LASTEXITCODE
}

if ($LASTEXITCODE -ne 0) {
    # --check reports stale files; fall through to the write so a contributor
    # who ran the script without -Check gets a fixed tree.
    & $python.Source $generator --write 2>&1 | ForEach-Object { Write-Host $_ }
    exit $LASTEXITCODE
}
