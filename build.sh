#!/bin/bash
# build.sh <工作目录>   编译三个程序并打包到 <工作目录>/pkgdir
# 工作目录需有：tc/root（工具链）、app/（官方包解压）、out/libwxime.so（convert/convert.sh 的产物）
set -e
SRC=$(dirname "$(readlink -f "$0")")/src
WORK=$(readlink -f "$1") OUT=$WORK/out PKG=$WORK/pkgdir
SR=$WORK/tc/root BIN=$SR/usr/lib/llvm-19/bin
USR=$SR/usr/lib/x86_64-linux-gnu SYS=/lib/x86_64-linux-gnu GCC=$SR/usr/lib/gcc/x86_64-linux-gnu/14
APP=$WORK/app/WeType.app/Contents
FCITX=$SR/usr/include/Fcitx5
export LD_LIBRARY_PATH=$USR
rm -rf "${PKG:?}"; mkdir -p "$PKG/dict"

# ---- 编译 ----
CXX=("$BIN/clang++" "--sysroot=$SR" "-ffile-prefix-map=$SR=" "-ffile-prefix-map=$SRC/=" -O2 -std=c++20 -w "-I$SRC/common")   # 去掉本机路径，结果可复现
jobs=()
for f in engine/wxengine net/wxnet net/wslink net/clip; do
  "${CXX[@]}" -stdlib=libc++ -fPIE -c "$SRC/$f.cpp" -o "$OUT/$(basename $f).o" & jobs+=($!)
done
"${CXX[@]}" "--gcc-install-dir=$GCC" -stdlib=libstdc++ -fPIC -fvisibility=hidden \
  -I"$FCITX"/{Core,Utils,Config} -I"$FCITX/Module/fcitx-module/notifications" \
  -c "$SRC/fcitx/plugin.cpp" -o "$OUT/plugin.o" & jobs+=($!)
for j in "${jobs[@]}"; do wait "$j"; done

# ---- 链接：引擎和联网进程用 libc++（跟官方代码一致），插件用 libstdc++（跟 Fcitx 一致）----
LIBCXX=("$USR"/{libc++.so.1,libc++abi.so.1,libunwind.so.1})
LIBC=("$SYS/libm.so.6" "$SYS/libc.so.6" "$USR/libc_nonshared.a" "$GCC/libgcc.a" "$GCC/crtendS.o")
cp "$OUT/libwxime.so" "$PKG/"; cp -L "${LIBCXX[@]}" "$PKG/"
exe() {
  local name=$1; shift
  "$BIN/ld.lld" -pie --eh-frame-hdr -dynamic-linker /lib64/ld-linux-x86-64.so.2 -rpath '$ORIGIN' --disable-new-dtags \
    -o "$PKG/$name" "$USR"/{Scrt1,crti}.o "$GCC/crtbeginS.o" "$@" "$PKG/libwxime.so" "${LIBCXX[@]}" "${LIBC[@]}" "$USR/crtn.o"
}
exe wxengine "$OUT/wxengine.o"
exe wxnet "$OUT"/{wxnet,wslink,clip}.o "$SYS"/{libcurl.so.4,libcrypto.so.3,libxcb.so.1,libxcb-xfixes.so.0}
"$BIN/ld.lld" -shared --eh-frame-hdr -z defs -o "$PKG/libwetype-linux.so" "$USR/crti.o" "$GCC/crtbeginS.o" "$OUT/plugin.o" \
  "$SYS"/{libFcitx5Core.so.7,libFcitx5Utils.so.2,libFcitx5Config.so.6,libstdc++.so.6,libgcc_s.so.1} \
  "${LIBC[@]}" "$USR/crtn.o" /lib64/ld-linux-x86-64.so.2

# ---- 词库和说明文件 ----
python3 -I -c "import plistlib,sys;p=plistlib.load(open(sys.argv[1],'rb'));print(p['CFBundleShortVersionString']+'('+p['CFBundleVersion']+')')" "$APP/Info.plist" > "$PKG/app_version"
cp "$APP"/Resources/imeData.bundle/{*.bin,index.json} "$PKG/dict/"
rm -f "$PKG"/dict/{decgnr,mpd_e2e,nlrgpt2_nnlm,swbd*}.bin   # 桌面引擎不用的词库
cp "$SRC/fcitx/addon.conf.in" "$PKG/addon.conf"; cp "$SRC/fcitx/inputmethod.conf" "$PKG/"
du -sh "$PKG"
