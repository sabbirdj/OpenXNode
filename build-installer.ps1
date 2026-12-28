# Builds dist\OpenXNode-Setup.exe. Run: pwsh -File build-installer.ps1
#   -SkipApp   use the programs that are already in dist
#   -Test      a Setup that installs into %AT_ROOT% for this user only, without administrator
param([switch]$SkipApp, [switch]$Test)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
. "$root\setup\tools.ps1"
if (-not $SkipApp) { & "$root\build.ps1" }
$out = if ($Test) { "$root\.tools\setup-test" } else { "$root\dist" }
$exe = "$out\OpenXNode-Setup.exe"
New-Item -ItemType Directory -Force $out | Out-Null
Build-Program openxnode.setup.main $exe
$files = "101=$root\dist\OpenXNode.exe", "102=$root\dist\bin\xnode.exe", "103=$root\dist\WinDivert.dll", "104=$root\dist\WinDivert64.sys", "105=$root\dist\WinDivert-LICENSE.txt"
if ($Test) {
    Set-Content "$out\test.txt" 'This Setup is for tests.'
    Complete-Program $exe /about 'OpenXNode Setup' @files "900=$out\test.txt"
} else { Complete-Program $exe /admin /about 'OpenXNode Setup' @files }
$version = (Get-Item $exe).VersionInfo.FileVersion
if (-not $Test) { # what installed copies read to learn of a new version; upload both to a release named v<version>
    [IO.File]::WriteAllText("$root\dist\latest.txt", "version=$version`nsha256=$((Get-FileHash $exe).Hash.ToLower())`n")
}
"built $exe ($([math]::Round((Get-Item $exe).Length / 1KB)) KB, version $version)"
