# Fetches the vendored trees at their pinned commits.
#
# Run from the repository root:  .\third_party\fetch.ps1
# Already-present trees are left alone; use -Force to replace them.
# The vendored trees are committed to the repository for the small libraries;
# the large/deferred ones (luau, ReClass.NET) are fetched only on demand and are
# git-ignored.
param([switch]$Force)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSCommandPath

$vendors = @(
    @{ name = 'safetyhook'; url = 'https://github.com/cursey/safetyhook.git';           sha = 'f44cc070a8340f2f26649553c49533475417304d' },
    @{ name = 'minhook';     url = 'https://github.com/TsudaKageyu/minhook.git';         sha = '1e2fe86' },
    @{ name = 'slimdetours'; url = 'https://github.com/KNSoft/KNSoft.SlimDetours.git';   sha = '0255fac' },
    @{ name = 'asmjit';      url = 'https://github.com/asmjit/asmjit.git';               sha = 'c5e044a' },
    @{ name = 'imgui_club';  url = 'https://github.com/ocornut/imgui_club.git';          sha = 'b083116' },
    # Deferred: fetched on demand only.
    @{ name = 'luau';        url = 'https://github.com/luau-lang/luau.git';              sha = '48dedaf' },
    @{ name = 'reclass';     url = 'https://github.com/ReClassNET/ReClass.NET.git';      sha = 'a02fcb9' }
)

foreach ($v in $vendors) {
    $dest = Join-Path $root $v.name
    if ((Test-Path $dest) -and -not $Force) { Write-Host "skip  $($v.name) (present)"; continue }
    if (Test-Path $dest) {
        if (Test-Path (Join-Path $dest '.git')) { Write-Host "keep  $($v.name) (managed by git)"; continue }
        Remove-Item -Recurse -Force $dest
    }
    Write-Host "fetch $($v.name) @ $($v.sha)"
    git clone --filter=blob:none --no-checkout $v.url $dest | Out-Null
    git -C $dest checkout --quiet $v.sha
}

Write-Host ''
Write-Host 'Verify licences against third_party/VENDORED.md before using any code.'
