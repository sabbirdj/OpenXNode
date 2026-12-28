# Builds dist\OpenXNode-Setup.exe. Run: pwsh -File build-installer.ps1
#   -SkipApp   use the OpenXNode.exe that is already in dist
#   -Test      a Setup that installs into %AT_ROOT% for this user only, without administrator
param([switch]$SkipApp, [switch]$Test)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
if (-not $SkipApp) { & "$root\build.ps1"; if ($LASTEXITCODE) { exit $LASTEXITCODE } }
$version = [regex]::Match((Get-Content "$root\package.blood" -Raw), 'version:\s*"([^"]+)"').Groups[1].Value
$rc = Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\bin\*\x64\rc.exe" | Select-Object -Last 1
$out = if ($Test) { "$root\.tools\setup-test" } else { "$root\.tools\setup" }
New-Item -ItemType Directory -Force $out | Out-Null
$level = if ($Test) { 'asInvoker' } else { 'requireAdministrator' }
(Get-Content "$root\setup\setup.manifest.in" -Raw).Replace('@LEVEL@', $level) | Set-Content "$out\setup.manifest" -NoNewline
$sdk = "$($rc.Directory.Parent.Parent.Parent.FullName)\Include\$($rc.Directory.Parent.Name)"
Set-Content "$out\version.h" "#define VERSION_NUMBERS $($version.Replace('.', ',')),0`n#define VERSION_TEXT `"$version`"`n#define VERSION L`"$version`""
& $rc.FullName /nologo /i "$sdk\um" /i "$sdk\shared" /i $out /fo "$out\setup.res" "$root\setup\setup.rc"
if ($LASTEXITCODE) { exit $LASTEXITCODE }
$exe = if ($Test) { "$out\OpenXNode-Setup.exe" } else { "$root\dist\OpenXNode-Setup.exe" }
$flags = @('-std=c23', '-O2', '-Wall', '-Wextra', '-municode', '-D_CRT_SECURE_NO_WARNINGS', '-DUNICODE', '-D_UNICODE', "-I$out") + $(if ($Test) { '-DAT_TEST' })
$flags += '-DWN_CLASS=L"OpenXNodeSetup"', '-DWN_STYLE=(WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX)'
$libs = 'gdi32', 'gdiplus', 'msimg32', 'ole32', 'uuid', 'shell32', 'user32', 'advapi32', 'bcrypt', 'urlmon', 'version' | ForEach-Object { "-l$_" }
& "$root\.tools\llvm\bin\clang.exe" @flags "$root\setup\setup.c" "$root\native\window.c" "$out\setup.res" @libs -fuse-ld=lld '-Wl,/SUBSYSTEM:WINDOWS' '-Wl,/DEPENDENTLOADFLAG:0x800' -o $exe
if ($LASTEXITCODE) { exit $LASTEXITCODE }
if (-not $Test) { # what installed copies read to learn of a new version; upload both to a release named v<version>
    [IO.File]::WriteAllText("$root\dist\latest.txt", "version=$version`nsha256=$((Get-FileHash $exe).Hash.ToLower())`n")
}
"built $exe ($([math]::Round((Get-Item $exe).Length / 1KB)) KB, version $version)"
