# Builds dist\OpenXNode.exe and dist\bin\xnode.exe. Run: pwsh -File build.ps1
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$llvm = "$root\.tools\llvm\bin"
$divert = "$root\.tools\windivert\WinDivert-2.2.2-A"
$env:PATH = "$llvm;$env:LOCALAPPDATA\Programs\Blood\bin;$env:PATH"
$env:BLOOD_CC = "$llvm\clang.exe"
New-Item -ItemType Directory -Force "$root\dist" | Out-Null
Push-Location $root
try {
    blood build openxnode.main -o dist\OpenXNode.exe
    if ($LASTEXITCODE) { exit $LASTEXITCODE }
} finally { Pop-Location }
$out = "$root\.tools\xnode"
$null = & "$root\setup\resources.ps1" -Name xnode -Out $out -Level asInvoker
New-Item -ItemType Directory -Force "$root\dist\bin" | Out-Null
$sources = 'setup\xnode.c', 'native\window.c', 'native\startup.c', 'native\shortcut.c' | ForEach-Object { "$root\$_" }
$libs = 'gdi32', 'gdiplus', 'msimg32', 'ole32', 'oleaut32', 'uuid', 'shell32', 'shlwapi', 'user32', 'advapi32', 'comdlg32', 'taskschd' | ForEach-Object { "-l$_" }
& "$llvm\clang.exe" -std=c23 -O2 -Wall -Wextra -municode -DUNICODE -D_UNICODE -D_CRT_SECURE_NO_WARNINGS '-DWN_CLASS=L"OpenXNodeOpen"' '-DWN_STYLE=(WS_CAPTION|WS_SYSMENU)' @sources "$out\xnode.res" @libs `
    -fuse-ld=lld '-Wl,/SUBSYSTEM:WINDOWS' '-Wl,/DEPENDENTLOADFLAG:0x800' -o "$root\dist\bin\xnode.exe"
if ($LASTEXITCODE) { exit $LASTEXITCODE }
foreach ($f in 'WinDivert.dll', 'WinDivert64.sys') {
    if (-not (Test-Path "$root\dist\$f")) { Copy-Item "$divert\x64\$f" "$root\dist" }
}
Copy-Item "$divert\LICENSE" "$root\dist\WinDivert-LICENSE.txt"
