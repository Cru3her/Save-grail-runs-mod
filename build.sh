#!/bin/bash
# Builds version.dll (the Grail Runs mod) with MinGW-w64 (GCC 13 or newer, C++23).
#   Linux:   sudo apt install g++-mingw-w64-x86-64-posix   then   ./build.sh
#   Windows: MSYS2 "UCRT64" shell with  pacman -S mingw-w64-ucrt-x86_64-gcc  then  CXX=g++ CC=gcc ./build.sh
set -e
cd "$(dirname "$0")"
CXX=${CXX:-x86_64-w64-mingw32-g++-posix}
CC=${CC:-x86_64-w64-mingw32-gcc-posix}
T=third_party
INC="-I src -I $T/imgui -I $T/imgui/backends -I $T/stb -I $T/json -I $T/safetyhook -I $T/zydis -I $T/zydis/Zydis -I $T/bzip2"
FL="-std=c++23 -O2 -DNDEBUG -DGRM_PUBLIC -DZYDIS_STATIC_BUILD -DWIN32_LEAN_AND_MEAN -DNOMINMAX -D_WIN32_WINNT=0x0A00 -w $INC"
OBJ=obj; mkdir -p $OBJ
for f in imgui imgui_draw imgui_tables imgui_widgets; do $CXX $FL -c $T/imgui/$f.cpp -o $OBJ/$f.o; done
for f in imgui_impl_win32 imgui_impl_dx11; do $CXX $FL -c $T/imgui/backends/$f.cpp -o $OBJ/$f.o; done
$CC -O2 -w -DZYDIS_STATIC_BUILD -I $T/zydis -c $T/zydis/Zydis/Zydis.c -o $OBJ/zydis.o
for f in blocksort huffman crctable randtable compress decompress bzlib; do $CC -O2 -w -I $T/bzip2 -c $T/bzip2/$f.c -o $OBJ/bz_$f.o; done
for f in safetyhook_patched gm hooks data overlay ui main proxy battle assets; do echo "  $f"; $CXX $FL -c src/$f.cpp -o $OBJ/$f.o; done
$CXX -shared -static -s -o version.dll $OBJ/*.o src/version.def \
  -ld3d11 -ldxgi -ld3dcompiler_47 -ldwmapi -lgdi32 -luser32 -lole32 -lshell32 -luuid -limm32 -lntdll -lpsapi
echo "built version.dll"
