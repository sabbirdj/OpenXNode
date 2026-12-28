# Used by the release workflow: writes the version to build into package.blood.
#   -Wanted 1.2.3   that version, which must be newer than every release
#   -Next           with nothing wanted: package.blood's own version, or the one after it if that is released
param([string]$Wanted, [switch]$Next)
$ErrorActionPreference = 'Stop'
$file = "$PSScriptRoot/../package.blood"
$text = [IO.File]::ReadAllText($file)
$place = [regex]'(?m)^(    version: ")([^"]+)(")'
$now = $place.Match($text).Groups[2].Value
if (-not $now) { throw 'package.blood has no version' }
$released = @(git -C "$PSScriptRoot/.." tag --list 'v*' | Where-Object { $_ -match '^v\d+\.\d+\.\d+$' } | ForEach-Object { [version]$_.Substring(1) } | Sort-Object)
$last = if ($released) { $released[-1] }

$new = $Wanted.Trim() -replace '^v', ''
if (-not $new) {
    $new = $now
    if ($Next -and $last -and [version]$now -le $last) { $new = "$($last.Major).$($last.Minor).$($last.Build + 1)" }
}
if ($new -notmatch '^(0|[1-9]\d{0,3})\.(0|[1-9]\d{0,3})\.(0|[1-9]\d{0,3})$') { throw "'$new' is not a version such as 0.2.0" }
if (($Wanted.Trim() -or $Next) -and $last -and [version]$new -le $last) { throw "$new is not newer than $last, which is already released" }
[IO.File]::WriteAllText($file, $place.Replace($text, "`${1}$new`${3}", 1))
if ($env:GITHUB_OUTPUT) { "version=$new" >> $env:GITHUB_OUTPUT }
"version $new"
