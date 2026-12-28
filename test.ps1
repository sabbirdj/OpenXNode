# Checks the code and runs the tests that need no VPN and no administrator. Run: pwsh -File test.ps1
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$env:PATH = "$root\.tools\llvm\bin;$env:LOCALAPPDATA\Programs\Blood\bin;$env:PATH"
$env:BLOOD_CC = "$root\.tools\llvm\bin\clang.exe"
$env:NO_COLOR = '1'
Push-Location $root
try {
    blood check
    if ($LASTEXITCODE) { exit $LASTEXITCODE }
    blood test --engine vm
    if ($LASTEXITCODE) { exit $LASTEXITCODE }
    $sources = 'engine_test', 'engine', 'match', 'dns', 'route', 'window', 'update', 'startup' | ForEach-Object { "native\$_.c" }
    $libs = [regex]::Match((Get-Content package.blood -Raw), 'libs: \[([^\]]+)\]').Groups[1].Value -split '[",\s]+' | Where-Object { $_ } | ForEach-Object { "-l$_" }
    clang -std=c23 -Wall -Wextra -Werror -O1 -D_CRT_SECURE_NO_WARNINGS @sources @libs -fuse-ld=lld -o .tools\engine_test.exe
    if ($LASTEXITCODE) { exit $LASTEXITCODE }
    .\.tools\engine_test.exe match
    if ($LASTEXITCODE) { exit $LASTEXITCODE }
} finally { Pop-Location }
