# Builds dist\OpenXNode.exe. Run: pwsh -File build.ps1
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
foreach ($f in 'WinDivert.dll', 'WinDivert64.sys') {
    if (-not (Test-Path "$root\dist\$f")) { Copy-Item "$divert\x64\$f" "$root\dist" }
}
Copy-Item "$divert\LICENSE" "$root\dist\WinDivert-LICENSE.txt"
