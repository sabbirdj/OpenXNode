# Builds dist\OpenXNode.exe and dist\bin\xnode.exe. Run: pwsh -File build.ps1
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
. "$root\setup\tools.ps1"
$divert = "$root\.tools\windivert\WinDivert-2.2.2-A"
New-Item -ItemType Directory -Force "$root\dist\bin" | Out-Null
Build-Program openxnode.main "$root\dist\OpenXNode.exe"
Build-Program openxnode.xnode.main "$root\dist\bin\xnode.exe"
Build-Program openxnode.pack.main "$root\.tools\pack.exe"
Complete-Program "$root\dist\OpenXNode.exe"
Complete-Program "$root\dist\bin\xnode.exe" /about 'Opens an app through its VPN'
foreach ($f in 'WinDivert.dll', 'WinDivert64.sys') {
    if (-not (Test-Path "$root\dist\$f")) { Copy-Item "$divert\x64\$f" "$root\dist" }
}
Copy-Item "$divert\LICENSE" "$root\dist\WinDivert-LICENSE.txt"
