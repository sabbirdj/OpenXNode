# Installs and removes the real thing on this PC, and fails if anything is left out or left behind.
# For GitHub's machines, which are thrown away afterwards. Needs administrator.
$ErrorActionPreference = 'Stop'
if (-not $env:CI) { throw 'This is meant for a throwaway machine: it installs OpenVPN and removes OpenXNode with its settings.' }
# What went wrong also shows on the run's page, for people who can't open the log.
trap { "::error title=Real install::$("$_" -replace '\s+', ' ') ($($_.InvocationInfo.ScriptLineNumber) in $(Split-Path $_.InvocationInfo.ScriptName -Leaf))"; exit 1 }
$dist = "$PSScriptRoot\..\dist"
$app = "$env:ProgramFiles\OpenXNode"
$menu = "$env:ProgramData\Microsoft\Windows\Start Menu\Programs\OpenXNode.lnk"
$key = 'HKLM:\Software\Microsoft\Windows\CurrentVersion\Uninstall\OpenXNode'
function Get-MachinePath { (Get-Item 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager\Environment').GetValue('Path', '', 'DoNotExpandEnvironmentNames') }
# PATH without our entry. OpenVPN's installer may change it as well, so only ours is looked at.
function Get-OtherPath { (Get-MachinePath).Split(';').Where({ $_ -and $_.TrimEnd('\') -ne "$app\bin" }) -join ';' }
$path = Get-OtherPath
function Assert($what, $ok) { if (-not $ok) { throw "FAILED: $what" }; "ok: $what" }
function Invoke-Quiet($exe, $arguments) {
    $p = Start-Process $exe $arguments -PassThru
    $null = $p.Handle # keeps the exit code
    if (-not $p.WaitForExit(240000)) { $p.Kill(); throw "$exe did not finish" }
    $p.ExitCode
}

$version = [regex]::Match((Get-Content "$dist\latest.txt" -Raw), 'version=(\S+)').Groups[1].Value
Assert 'latest.txt has the checksum of Setup' ((Get-Content "$dist\latest.txt" -Raw) -match "sha256=$((Get-FileHash "$dist\OpenXNode-Setup.exe").Hash.ToLower())\n")
Assert 'Setup installs' ((Invoke-Quiet "$dist\OpenXNode-Setup.exe" '/S') -eq 0)
foreach ($f in 'OpenXNode.exe', 'bin\xnode.exe', 'WinDivert.dll', 'WinDivert64.sys', 'WinDivert-LICENSE.txt') {
    Assert "$f is in place" ((Get-FileHash "$app\$f").Hash -eq (Get-FileHash "$dist\$f").Hash)
}
foreach ($f in 'OpenXNode.exe', 'bin\xnode.exe', 'Uninstall.exe') { Assert "$f is version $version" ((Get-Item "$app\$f").VersionInfo.ProductVersion -eq $version) }
Assert 'it is in the Start menu' (Test-Path $menu)
Assert 'it is in Installed apps' ((Get-ItemProperty $key).DisplayVersion -eq $version)
Assert 'xnode is on PATH' ((Get-MachinePath).Split(';') -contains "$app\bin")
Assert 'everything else on PATH is still there' (-not ($path.Split(';') | Where-Object { $_ -notin (Get-MachinePath).Split(';') }))
$path = Get-OtherPath
Assert 'OpenVPN is installed' (Test-Path "$env:ProgramFiles\OpenVPN\bin\openvpn.exe")
Assert 'the adapter tool is installed' (Test-Path "$env:ProgramFiles\OpenVPN\bin\tapctl.exe")
& "$PSScriptRoot\try-shortcut.ps1"
Assert 'Setup runs again over itself' ((Invoke-Quiet "$dist\OpenXNode-Setup.exe" '/S') -eq 0)

# OpenXNode is killed while it keeps a program offline. Windows goes on with that, until OpenXNode is removed.
function Get-Rules { netsh wfp show filters verbose=on file="$env:TEMP\rules.xml" | Out-Null; ([regex]::Matches((Get-Content "$env:TEMP\rules.xml" -Raw), 'OpenXNode kill switch')).Count }
$test = "$env:SystemDrive\xnode-test" # from try-shortcut.ps1
Set-Content "$env:APPDATA\OpenXNode\settings.txt" 'graph=1', 'node=1 profile 0 0', "path=$test\fails.ovpn", 'node=2 apps 306 0', 'name=Tests', "app=$test\other.exe", 'node=3 connect 612 0', 'wire=1 2', 'wire=2 3'
Set-Content "$env:APPDATA\OpenXNode\options.txt" 'update=0', 'resume=1', 'on=3'
Start-Process "$app\OpenXNode.exe" --tray
for ($i = 0; $i -lt 20 -and (Get-Rules) -eq 0; $i++) { Start-Sleep 1 }
Stop-Process -Name OpenXNode -Force
Start-Sleep 1
$rules = Get-Rules
Assert "the kill switch outlives OpenXNode ($rules rules)" ($rules -gt 0)
Assert 'Uninstall removes it' ((Invoke-Quiet "$app\Uninstall.exe" '/S /forget') -eq 0)
for ($i = 0; $i -lt 20 -and (Test-Path $app); $i++) { Start-Sleep 1 } # the uninstaller deletes itself last
$rules = Get-Rules
Assert "with the kill switch ($rules rules)" ($rules -eq 0)
Assert 'xnode is off PATH, and the rest is as it was' ((Get-MachinePath).Split(';') -notcontains "$app\bin" -and (Get-OtherPath) -eq $path)
Assert 'nothing is left behind' (-not (Test-Path $app) -and -not (Test-Path $menu) -and -not (Test-Path $key))
"::notice title=Real install::Everything passed."
