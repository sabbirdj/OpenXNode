#!/usr/bin/env bash
# Builds the app, xnode.exe and the installer on Linux, into dist. It uses nothing of Microsoft's.
#   linux/build.sh          needs linux/get-tools.sh first
#   linux/build.sh --test   also makes .tools/setup-test/OpenXNode-Setup.exe, which installs into %AT_ROOT% only
set -euo pipefail
cd "$(dirname "$0")/.."
[ -f .tools/linux/tools.env ] && . .tools/linux/tools.env
export BLOOD=${BLOOD:-blood} BLOOD_CC=${BLOOD_CC:-${CLANG:-clang}} NO_COLOR=1 MSYS_NO_PATHCONV=1
pack=.tools/linux/pack
mkdir -p dist/bin

BLOOD_CPU=x86-64-v2 "$BLOOD" build openxnode.pack.main -o "$pack" # this one runs here
[ -f "$pack" ] || pack=$pack.exe
bash linux/link.sh openxnode.main dist/OpenXNode.exe
bash linux/link.sh openxnode.xnode.main dist/bin/xnode.exe
bash linux/link.sh openxnode.setup.main .tools/linux/setup.exe
version=$(sed -n 's/^    version: "\(.*\)"$/\1/p' package.blood)
ours=(/version "$version" /icon icon/app.ico)
"$pack" dist/OpenXNode.exe "${ours[@]}"
"$pack" dist/bin/xnode.exe /about 'Opens an app through its VPN' "${ours[@]}"
divert=.tools/windivert/WinDivert-2.2.2-A
cp "$divert/x64/WinDivert.dll" "$divert/x64/WinDivert64.sys" dist/
cp "$divert/LICENSE" dist/WinDivert-LICENSE.txt
files=(101=dist/OpenXNode.exe 102=dist/bin/xnode.exe 103=dist/WinDivert.dll 104=dist/WinDivert64.sys 105=dist/WinDivert-LICENSE.txt)

cp .tools/linux/setup.exe dist/OpenXNode-Setup.exe
"$pack" dist/OpenXNode-Setup.exe /admin /about 'OpenXNode Setup' "${ours[@]}" "${files[@]}"
if [ "${1:-}" = --test ]; then
    mkdir -p .tools/setup-test
    echo 'This Setup is for tests.' > .tools/setup-test/test.txt
    cp .tools/linux/setup.exe .tools/setup-test/OpenXNode-Setup.exe
    "$pack" .tools/setup-test/OpenXNode-Setup.exe /about 'OpenXNode Setup' "${ours[@]}" "${files[@]}" 900=.tools/setup-test/test.txt
fi
# What installed copies read to learn of a new version.
printf 'version=%s\nsha256=%s\n' "$version" "$(sha256sum dist/OpenXNode-Setup.exe | cut -d' ' -f1)" > dist/latest.txt
echo "built dist/OpenXNode-Setup.exe ($(($(wc -c < dist/OpenXNode-Setup.exe) / 1024)) KB, version $version)"
