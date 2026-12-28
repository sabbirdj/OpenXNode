#!/usr/bin/env bash
# Gets the exact tools for linux/build.sh, on Ubuntu: Blood, LLVM and WinDivert. The same versions as get-tools.ps1.
# Every download is checked against its SHA-256 before it is used. Tools that are already here are kept.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p .tools/dl .tools/linux
root=$PWD

get() { # address, name, SHA-256
    if ! echo "$3  .tools/dl/$2" | sha256sum --check --status 2>/dev/null; then
        echo "downloading $2"
        curl -fsSL --retry 4 --retry-delay 5 -o ".tools/dl/$2" "$1"
        echo "$3  .tools/dl/$2" | sha256sum --check --quiet || { rm ".tools/dl/$2"; echo "$2 is not the expected file" >&2; exit 1; }
    fi
}
missing=()
command -v zstd > /dev/null || missing+=(zstd)
command -v unzip > /dev/null || missing+=(unzip)
command -v gcc > /dev/null || missing+=(build-essential) # C's own libraries for Linux, for the packing tool
if [ ${#missing[@]} -gt 0 ]; then
    sudo apt-get update -qq
    sudo apt-get install -y -qq "${missing[@]}" > /dev/null
fi

if [ ! -x .tools/llvm-linux/bin/lld-link ]; then
    get https://github.com/llvm/llvm-project/releases/download/llvmorg-23.1.7/LLVM-23.1.7-Linux-X64.tar.zst llvm-linux.tar.zst bfee2ae6c504a25959214f4af7bfaa7e29b4aaef54f98f59daa3385449c5baf0
    echo 'unpacking LLVM' # only the compiler and the linker, not the other 10 GB
    mkdir -p .tools/llvm-linux
    zstd -dc --long=31 .tools/dl/llvm-linux.tar.zst | tar -x -C .tools/llvm-linux --strip-components=1 --wildcards \
        '*/bin/clang' '*/bin/clang-[0-9]*' '*/bin/lld' '*/bin/lld-link' '*/bin/ld.lld' '*/lib/clang/*/include/*'
    rm .tools/dl/llvm-linux.tar.zst
fi
if [ ! -d .tools/blood-linux ]; then
    get https://github.com/anomalyco/blood/releases/download/v0.0.25/blood-0.0.25-linux-x86_64.tar.gz blood-linux.tar.gz 0c5e90877eda2a174500dbe02f37b35b0c5e771a7e60919b3eb42cb517fd7e84
    mkdir -p .tools/blood-new
    tar -xzf .tools/dl/blood-linux.tar.gz -C .tools/blood-new
    mv .tools/blood-new .tools/blood-linux
fi
if [ ! -d .tools/windivert/WinDivert-2.2.2-A ]; then
    get https://github.com/basil00/WinDivert/releases/download/v2.2.2/WinDivert-2.2.2-A.zip WinDivert-2.2.2-A.zip 63cb41763bb4b20f600b6de04e991a9c2be73279e317d4d82f237b150c5f3f15
    mkdir -p .tools/windivert
    unzip -q .tools/dl/WinDivert-2.2.2-A.zip -d .tools/windivert
fi
blood=$(find "$root/.tools/blood-linux" -type f -name blood -path '*bin*' | head -1)
[ -n "$blood" ] || { echo 'Blood is not where it was expected:' >&2; find .tools/blood-linux -maxdepth 3 >&2; exit 1; }
{
    echo "export PATH=\"$root/.tools/llvm-linux/bin:\$PATH\""
    echo "export BLOOD=\"$blood\" CLANG=\"$root/.tools/llvm-linux/bin/clang\" LLD=\"$root/.tools/llvm-linux/bin/lld-link\""
} > .tools/linux/tools.env
"$blood" --version
.tools/llvm-linux/bin/clang --version | head -1
