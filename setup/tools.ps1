# Used by the build and test scripts: finds Blood and LLVM, and builds programs with them.
$root = Split-Path $PSScriptRoot
$env:PATH = "$root\.tools\llvm\bin;$env:LOCALAPPDATA\Programs\Blood\bin;$env:PATH"
$env:BLOOD_CC = "$root\.tools\llvm\bin\clang.exe"
$env:BLOOD_CPU = 'x86-64-v2' # every 64-bit processor since about 2009; Blood's own choice needs one from 2013
$env:NO_COLOR = '1'

function Build-Program([string]$Main, [string]$Out) {
    Push-Location $root
    try { blood build $Main -o $Out; if ($LASTEXITCODE) { throw "$Main could not be built" } } finally { Pop-Location }
}
# Runs src\pack.blood on a program. The pipe makes PowerShell wait for it.
function Complete-Program {
    & "$root\.tools\pack.exe" @args 2>&1 | Out-Host
    if ($LASTEXITCODE) { throw "$($args[0]) could not be finished" }
}
