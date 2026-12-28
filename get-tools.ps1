# Gets the exact tools OpenXNode is built with: Blood, LLVM and WinDivert. Run: pwsh -File get-tools.ps1
# Needs Node.js 22.15 or newer, to unpack LLVM.
# Every download is checked against its SHA-256 before it is used. Tools that are already here are kept.
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$tools = "$PSScriptRoot\.tools"
New-Item -ItemType Directory -Force "$tools\dl", "$tools\llvm", "$tools\windivert" | Out-Null

function Get-Checked([string]$Url, [string]$Name, [string]$Sha256) {
    $file = "$tools\dl\$Name"
    if (-not (Test-Path $file) -or (Get-FileHash $file).Hash -ne $Sha256) {
        Write-Host "downloading $Name"
        Invoke-WebRequest $Url -OutFile $file -MaximumRetryCount 4 -RetryIntervalSec 5
        if ((Get-FileHash $file).Hash -ne $Sha256) { Remove-Item $file; throw "$Name is not the expected file" }
    }
    $file
}

if (-not (Test-Path "$tools\llvm\bin\clang.exe")) {
    $file = Get-Checked 'https://github.com/llvm/llvm-project/releases/download/llvmorg-23.1.7/clang+llvm-23.1.7-x86_64-pc-windows-msvc.tar.zst' `
        'llvm-23.1.7.tar.zst' '525654af41500b4ead89a02f1657d23fc1351ffb3950a936155fd19bf77c5322'
    # Only the compiler, the linker and what they need: 300 MB instead of several GB.
    # Windows' tar alone can't: the archive needs more memory to unpack than it allows.
    Write-Host 'unpacking LLVM'
    $env:TAR = "$env:SystemRoot\System32\tar.exe"
    @'
const { createReadStream } = require('fs'), { spawn } = require('child_process'), zlib = require('zlib');
const [, , file, to] = process.argv;
const tar = spawn(process.env.TAR, ['-xf', '-', '-C', to, '--strip-components', '1', '*/bin/clang.exe', '*/bin/lld-link.exe', '*/bin/LLVM-C.dll', '*/lib/clang/*'], { stdio: ['pipe', 'inherit', 'inherit'] });
const fail = e => { console.error(e.message); process.exit(1); };
tar.on('error', fail).on('close', code => process.exit(code));
tar.stdin.on('error', () => {}); // tar stops reading once it has everything
createReadStream(file).on('error', fail).pipe(zlib.createZstdDecompress({ params: { [zlib.constants.ZSTD_d_windowLogMax]: 31 } })).on('error', fail).pipe(tar.stdin);
'@ | Set-Content "$tools\dl\unpack.js"
    node "$tools\dl\unpack.js" $file "$tools\llvm"
    if ($LASTEXITCODE) { throw 'LLVM could not be unpacked' }
}
if (-not (Test-Path "$tools\windivert\WinDivert-2.2.2-A")) {
    $file = Get-Checked 'https://github.com/basil00/WinDivert/releases/download/v2.2.2/WinDivert-2.2.2-A.zip' `
        'WinDivert-2.2.2-A.zip' '63cb41763bb4b20f600b6de04e991a9c2be73279e317d4d82f237b150c5f3f15'
    Expand-Archive $file "$tools\windivert"
}
$blood = "$env:LOCALAPPDATA\Programs\Blood\bin\blood.exe"
if (-not (Test-Path $blood) -or "$(& $blood --version)" -notlike 'blood 0.0.25 *') {
    $sum = '5a1b0c39c73243f5371d05e60f9f9880255f1d8e3b5069a86c4c77f4bf81b914'
    $file = Get-Checked 'https://github.com/anomalyco/blood/releases/download/v0.0.25/blood-0.0.25-windows-x86_64.zip' 'blood-0.0.25-windows-x86_64.zip' $sum
    $install = Get-Checked 'https://raw.githubusercontent.com/anomalyco/blood/427981f4d5a53da52eaa1f70b75170bd23c2de46/tools/install/install.ps1' 'install-blood.ps1' 'd9d321a1b85fa34f6dd2ba8ebcf2ab4229d657381c043e84cebd7d6b281574df'
    Set-Content "$tools\dl\SHA256SUMS.txt" "$sum  blood-0.0.25-windows-x86_64.zip"
    & $install -ArchivePath $file -ChecksumsPath "$tools\dl\SHA256SUMS.txt" -ExpectedSha256 $sum -NoPathUpdate -SkipDoctor | Out-Host
}
"$(& $blood --version)"
"$(& "$tools\llvm\bin\clang.exe" --version | Select-Object -First 1)"
