#!/bin/sh
# Builds build/winmm.dll (the force feedback proxy) and build/ffb_test.exe.
# Needs zig (for its i386 Windows clang + mingw headers) and python3.
# ZIG may point at the zig binary; default is `zig` on PATH.
set -e
cd "$(dirname "$0")"
ZIG=${ZIG:-zig}
mkdir -p build
python3 tools/gen_proxy.py tools/winmm_exports.txt build
CFLAGS="-target x86-windows-gnu -O2 -Wall -Wno-unused-function -Isrc"
$ZIG cc $CFLAGS -shared -o build/winmm.dll \
    src/dllmain.c src/hooks.c src/visual.c src/choicetext.c src/ffb.c src/config.c build/proxy_winmm.c build/winmm.def \
    -luser32 -lkernel32
$ZIG cc $CFLAGS -o build/ffb_test.exe src/ffb_test.c
rm -f build/*.pdb build/*.lib
echo "built build/winmm.dll build/ffb_test.exe"
