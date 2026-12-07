# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
# Makes the Github folder: the public copy of GVG Player, for GitHub.
#
#   powershell -ExecutionPolicy Bypass -File tools\export_github.ps1
#
# It holds the project's files as they are now in the working tree: every file git tracks here, and new ones it
# doesn't ignore (the Python scripts included: the docs and the tools' READMEs name them). Build output, test media,
# downloads and anything else git ignores stay behind. Commit here first to publish only committed work.
#
# The Github folder is a git repository of its own, with a fresh history. The first run creates it (author
# Kyle Tucker, no email, as here); later runs replace its files and keep its .git. Nothing is committed: look with
# "git -C Github status", then commit there and push.

$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$out = Join-Path $root 'Github'

$files = @(& git -C $root -c core.quotepath=off ls-files --cached --others --exclude-standard)
if ($LASTEXITCODE -ne 0 -or $files.Count -eq 0) { throw "git ls-files failed" }

if (Test-Path $out) {
    # everything but its own .git goes, so files deleted here go there too: the files first, then the folders left
    # empty, deepest first (one that another program holds open, such as an Explorer window, stays)
    $git = Join-Path $out '.git'
    Get-ChildItem -LiteralPath $out -Force -Recurse -File |
        Where-Object { -not $_.FullName.StartsWith("$git\") } | Remove-Item -Force
    Get-ChildItem -LiteralPath $out -Force -Recurse -Directory |
        Where-Object { $_.FullName -ne $git -and -not $_.FullName.StartsWith("$git\") } |
        Sort-Object { $_.FullName.Length } -Descending |
        ForEach-Object {
            if (-not (Get-ChildItem -LiteralPath $_.FullName -Force)) {
                try { Remove-Item -LiteralPath $_.FullName -Force -ErrorAction Stop } catch { }
            }
        }
} else {
    New-Item -ItemType Directory -Path $out | Out-Null
}

$copied = 0
foreach ($f in $files) {
    $src = Join-Path $root $f
    if (-not (Test-Path -LiteralPath $src -PathType Leaf)) { continue } # deleted in the working tree
    $dst = Join-Path $out $f
    $dir = Split-Path $dst -Parent
    if (-not (Test-Path -LiteralPath $dir)) { New-Item -ItemType Directory -Path $dir -Force | Out-Null }
    Copy-Item -LiteralPath $src -Destination $dst -Force
    $copied++
}

if (-not (Test-Path (Join-Path $out '.git'))) {
    & git -C $out init -q -b main
    if ($LASTEXITCODE -ne 0) { throw "git init failed" }
    & git -C $out config user.name 'Kyle Tucker'
    & git -C $out config user.email ''
}

Write-Host "Github: $copied files copied"
& git -C $out status --short | Select-Object -First 20
