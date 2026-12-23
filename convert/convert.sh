#!/bin/bash
# convert.sh <工作目录>  把官方 Mac 程序里的引擎转成 out/libwxime.so。工作目录需有 tc/root（工具链）和 engine.x64（x86-64 切片）
set -e; D=$(dirname "$(readlink -f "$0")"); mkdir -p "$1/out"; cd "$1"
SR=$PWD/tc/root; B=$SR/usr/lib/llvm-19/bin; U=$SR/usr/lib/x86_64-linux-gnu; HL=/lib/x86_64-linux-gnu; G=$SR/usr/lib/gcc/x86_64-linux-gnu/14; export LD_LIBRARY_PATH=$U
"$B/clang++" --sysroot="$SR" -stdlib=libc++ -fPIC -O2 -std=c++20 -w -c "$D/compat.cpp" -o out/compat.o
python3 -I "$D/conv.py"
"$B/clang" --sysroot="$SR" -c out/eng.s -o out/eng.o
"$B/ld.lld" -shared -T out/eng.ld --eh-frame-hdr -z now -z notext -soname libwxime.so -o out/libwxime.so "$G/crtbeginS.o" out/eng.o out/compat.o "$U/libc++.so.1" "$U/libc++abi.so.1" "$U/libunwind.so.1" "$HL/libz.so.1" "$HL/libm.so.6" "$HL/libc.so.6" "$U/libc_nonshared.a" "$G/libgcc.a" "$G/crtendS.o"
