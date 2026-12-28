# Used by the build scripts: compiles an .rc file with the version from package.blood and a manifest.
param([string]$Name, [string]$Out, [string]$Level)
$ErrorActionPreference = 'Stop'
$version = [regex]::Match((Get-Content "$PSScriptRoot\..\package.blood" -Raw), 'version:\s*"([^"]+)"').Groups[1].Value
$rc = Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\bin\*\x64\rc.exe" | Select-Object -Last 1
if (-not $rc) { throw 'The Windows SDK is missing' }
New-Item -ItemType Directory -Force $Out | Out-Null
(Get-Content "$PSScriptRoot\setup.manifest.in" -Raw).Replace('@LEVEL@', $Level) | Set-Content "$Out\setup.manifest" -NoNewline
Set-Content "$Out\version.h" "#define VERSION_NUMBERS $($version.Replace('.', ',')),0`n#define VERSION_TEXT `"$version`"`n#define VERSION L`"$version`""
$sdk = "$($rc.Directory.Parent.Parent.Parent.FullName)\Include\$($rc.Directory.Parent.Name)"
& $rc.FullName /nologo /i "$sdk\um" /i "$sdk\shared" /i $Out /fo "$Out\$Name.res" "$PSScriptRoot\$Name.rc"
if ($LASTEXITCODE) { throw "$Name.rc could not be compiled" }
$version
