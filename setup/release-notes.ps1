# Writes "What's new" for a release, from the messages of the commits since the release before it.
#   -Version 1.2.3   the release that the notes are for
#   -At <commit>     where it ends; if left out, the newest commit
#   -Fill            instead: gives earlier releases on GitHub that have no notes theirs. Needs gh
#
# GitHub's own notes only list pull requests, and there are none here. So write a commit's message for the people who use the
# app: lines that begin with "- " become a list, and a line that ends with ":" above them its heading. Commits that change
# nothing for them, such as those about tests or the README, are left out. A file docs/notes/1.2.3.md is used instead, if there
# is one.
param([string]$Version, [string]$At = 'HEAD', [switch]$Fill)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
[Console]::OutputEncoding = [Text.UTF8Encoding]::new() # git's messages
$repo = Split-Path $PSScriptRoot

function Invoke-Git { $out = git -C $repo @args; if ($LASTEXITCODE) { throw "git $($args -join ' ') failed" }; $out }
# The release before a version, or nothing.
function Get-Before([string]$version) {
    Invoke-Git tag --list 'v*' | Where-Object { $_ -match '^v\d+\.\d+\.\d+$' -and [version]$_.Substring(1) -lt [version]$version } |
        Sort-Object { [version]$_.Substring(1) } | Select-Object -Last 1
}
# Whether a commit changes the app itself. Tests, the README, the build and the stand-ins for the VPN test don't.
function Test-ForUsers([string]$commit) {
    foreach ($file in Invoke-Git diff-tree --root --no-commit-id --name-only -r $commit) {
        if ($file -match '^(src|native|setup)/[^/]+\.(blood|c|h|rc)$|^icon/app' -and $file -notmatch '_tests?\.|^src/(guest|lower|pack)\.blood$') { return $true }
    }
    $false
}
# A message's lines are cut at some length. GitHub would keep that, so the parts are joined again.
function Join-Lines([string[]]$lines) {
    $out = [Collections.Generic.List[string]]::new()
    $open = $false # the next line may belong to the last one
    foreach ($line in $lines) {
        $text = $line.Trim()
        if (-not $text) { $open = $false; continue }
        $starts = $line -match '^\s*- ' -or $text.EndsWith(':')
        if ($open -and -not $starts) { $out[$out.Count - 1] += " $text" } else { $out.Add($text) }
        $open = -not $text.EndsWith(':')
    }
    , $out
}
function Get-Changes([string]$from, [string]$at) {
    $range = if ($from) { "$from..$at" } else { $at }
    $long = [Collections.Generic.List[string]]::new()
    $short = [Collections.Generic.List[string]]::new()
    foreach ($commit in Invoke-Git log --reverse --no-merges --format=%H $range) {
        $subject = Invoke-Git log -1 --format=%s $commit
        if ($subject -match '^Version \d+\.\d+\.\d+$' -or -not (Test-ForUsers $commit)) { continue }
        $body = Join-Lines @(Invoke-Git log -1 --format=%b $commit | Where-Object { $_ -notmatch '^[A-Za-z-]+-by: ' })
        if (-not $body.Count) { $short.Add("- $subject"); continue }
        $long.Add("### $subject")
        $last = ''
        foreach ($line in $body) {
            if (-not ($line.StartsWith('- ') -and $last.StartsWith('- '))) { $long.Add('') }
            $long.Add($(if ($line.EndsWith(':')) { "**$($line.TrimEnd(':'))**" } else { $line }))
            $last = $line
        }
        $long.Add('')
    }
    if ($short.Count -and $long.Count) { $long.Add('### Also changed'); $long.Add('') }
    $long.AddRange($short)
    if ($long.Count) { ($long -join "`n").Trim() } else { 'Small corrections. Nothing works differently.' }
}
function Get-Notes([string]$version, [string]$at) {
    $before = Get-Before $version
    $own = "$repo/docs/notes/$version.md"
    $what = if (Test-Path $own) { [IO.File]::ReadAllText($own).Trim() } else {
        # Where the two parted, in case the history was written anew since that release.
        $from = if ($before) { git -C $repo merge-base $before $at }
        Get-Changes $from $at
    }
    $out = "## What's new", '', $what, '', '---', '', '**Install:** download `OpenXNode-Setup.exe` below and run it. Installed copies get this version by themselves.'
    if ($before -and $env:GITHUB_SERVER_URL -eq 'https://github.com') { $out += '', "[All changes since $($before.Substring(1))]($env:GITHUB_SERVER_URL/$env:GITHUB_REPOSITORY/compare/$before...v$version)" }
    ($out -join "`n") + "`n"
}

if (-not $Fill) { if ($Version -notmatch '^\d+\.\d+\.\d+$') { throw "'$Version' is not a version such as 1.2.3" }; Get-Notes $Version $At; return }

foreach ($tag in gh release list --limit 100 --json tagName --jq '.[].tagName') {
    if ($tag -notmatch '^v\d+\.\d+\.\d+$') { continue }
    $has = (gh release view $tag --json body --jq .body) -join "`n"
    if ($LASTEXITCODE -or $has -notmatch '^\s*(\*\*Full Changelog\*\*: \S+)?\s*$') { continue } # somebody wrote something there
    $file = [IO.Path]::GetTempFileName()
    [IO.File]::WriteAllText($file, (Get-Notes $tag.Substring(1) $tag))
    gh release edit $tag --notes-file $file
    if ($LASTEXITCODE) { throw "the notes of $tag could not be written" }
    "wrote the notes of $tag"
}
