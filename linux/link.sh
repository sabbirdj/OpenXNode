#!/usr/bin/env bash
# Builds one Windows program without Windows, and without Microsoft's libraries.
#   linux/link.sh <main> <out.exe>      for example: linux/link.sh openxnode.xnode.main dist/bin/xnode.exe
# Needs BLOOD, CLANG and LLD (lld-link) set, or on PATH.
set -euo pipefail
here=$(dirname "$0"); main=$1; out=$2
blood=${BLOOD:-blood}; clang=${CLANG:-clang}; lld=${LLD:-lld-link}
tmp=.tools/linux/$main; rm -rf "$tmp"; mkdir -p "$tmp" .tools/linux/libs "$(dirname "$out")"
export NO_COLOR=1 BLOOD_CPU=x86-64-v2 MSYS_NO_PATHCONV=1

# Blood writes the program in LLVM's language, in pieces, with its icon and version.
"$blood" build "$main" --emit ir --target windows-x64 -o "$tmp/ir"
flags="-c -O3 -march=x86-64-v2 -ffp-contract=off -Wno-override-module -ffunction-sections -fdata-sections -faddrsig --target=x86_64-pc-windows-msvc"
cp "$here/start.ll" "$tmp/ir/start.ll"
find "$tmp/ir" -name '*.ll' | xargs -P "$(nproc)" -I{} "$clang" $flags {} -o {}.o

# A library for each part of Windows, made from the list.
awk -v to=.tools/linux/libs '/^#/ || !NF { next } /^[^ ]/ { file = to "/" $1 ".def"; print "LIBRARY " $1 "\nEXPORTS" > file; next } { for (i = 1; i <= NF; i++) print "    " $i > file }' "$here/functions.txt"
libs=()
for def in .tools/linux/libs/*.def; do "$lld" /lib /machine:x64 "/def:$def" "/out:${def%.def}.lib"; libs+=("${def%.def}.lib"); done

"$lld" "/out:$out" "$tmp"/ir/*.o "$tmp/ir/blood0.res" "${libs[@]}" /subsystem:windows /entry:mainCRTStartup /include:_tls_used /include:_load_config_used \
    /nodefaultlib /stack:8388608 /opt:ref /opt:safeicf /manifest:no /Brepro /debug:none
echo "built $out ($(($(wc -c < "$out") / 1024)) KB)"
