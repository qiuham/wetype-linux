#!/bin/bash
# 与官方 Mac 版同步更新（官方程序不随本项目分发，需自行从官网获取）
#   update.sh check             查官方最新版本，与已装版本比较
#   update.sh build <zip>       用官方安装包转换、编译到缓存目录，不安装
#   update.sh install <zip>     同上，然后安装（旧版留在 wetype-linux.prev，启动失败会回滚）
# 环境变量：WETYPE_WORK 缓存/构建目录（默认 ~/.cache/wetype-linux/update）
#           WETYPE_TOOLCHAIN 含 root/ 的工具链目录（依次找：环境变量、仓库同级的 wetype-work/toolchain、仓库内 toolchain）
set -e
D=$(dirname "$(readlink -f "$0")")
APPINFO=https://z.weixin.qq.com/web/api/app_info
L=$HOME/.local/lib/wetype-linux
WORK=${WETYPE_WORK:-$HOME/.cache/wetype-linux/update}
TC=${WETYPE_TOOLCHAIN:-}
[ -z "$TC" ] && [ -d "$D/../wetype-work/toolchain/root" ] && TC=$D/../wetype-work/toolchain
[ -z "$TC" ] && [ -d "$D/toolchain/root" ] && TC=$D/toolchain

check() {
  local j
  j=$(curl -fsSL -m 20 "$APPINFO") || { echo "连不上官方版本接口"; exit 1; }
  printf '%s' "$j" | WETYPE_LIB=$L python3 -I -c '
import json,sys,re,os
m=json.load(sys.stdin)["data"]["mac"]
x=re.search(r"install_info_([0-9.]+)_([0-9]+)\.json", m.get("InstallInfo",""))
cur="未安装"
try:
    s=open(os.path.join(os.environ["WETYPE_LIB"],"app_version")).read().strip()
    mm=re.match(r"(\d+)\.(\d+)\.(\d+)\((\d+)\)",s)
    cur=".".join(mm.groups()) if mm else s
except OSError: pass
if not x: print("官方版本未知（当前已装 %s）" % cur); sys.exit(0)
new=x.group(1)+"."+x.group(2)
key=lambda v: tuple(int(i) for i in v.split("."))
if cur.count(".")==3 and key(new)<=key(cur): print("已是最新：%s" % cur)
else: print("发现新版本：%s（已装 %s）" % (new,cur))
'
}

build() {
  local zip=$1 B
  [ -f "$zip" ] || { echo "找不到 $zip"; exit 1; }
  [ -d "$TC/root" ] || { echo "找不到工具链（设置 WETYPE_TOOLCHAIN 指向含 root/ 的目录）"; exit 1; }
  mkdir -p "$WORK"
  B=$(mktemp -d "$WORK/b.XXXX")
  python3 -I - "$zip" "$B" <<'PY'
import os, struct, sys, zipfile
z, out = zipfile.ZipFile(sys.argv[1]), sys.argv[2]
for i in z.infolist():
    n = i.filename
    if i.is_dir() or n.startswith("/") or ".." in n.split("/") or not (n == "WeType.app/Contents/Info.plist"
                          or n.startswith("WeType.app/Contents/Resources/imeData.bundle/")):
        continue
    dst = os.path.join(out, "app", n)
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    with z.open(i) as f, open(dst, "wb") as g:
        while (b := f.read(1 << 22)): g.write(b)
with z.open("WeType.app/Contents/MacOS/WeType") as f: d = f.read()
magic, n = struct.unpack(">II", d[:8])
assert magic == 0xcafebabe, "不是 Mac 通用程序（fat Mach-O）"
for k in range(n):
    ct, _, off, size, _ = struct.unpack(">iiIII", d[8 + 20 * k : 28 + 20 * k])
    if ct == 0x01000007: open(out + "/engine.x64", "wb").write(d[off : off + size]); break
else: sys.exit("官方程序里没有 x86-64 部分")
PY
  mkdir -p "$B/out"; ln -sfn "$(readlink -f "$TC")" "$B/tc"
  bash "$D/convert/convert.sh" "$B" > "$B/convert.log" 2>&1 || { tail -20 "$B/convert.log"; exit 1; }
  bash "$D/build.sh" "$B" > "$B/build.log" 2>&1 || { tail -20 "$B/build.log"; exit 1; }
  local miss
  miss=$(grep 'MISSING used' "$B/convert.log" | grep -v '\[\]' || true)
  [ -n "$miss" ] && echo "$miss"
  if [ "${STRICT:-0}" = 1 ] && [ -n "$miss" ]; then echo "转换时有未适配的符号，停止安装"; exit 1; fi
  BUILT_PKG=$B/pkgdir
  echo "已编译：$(cat "$BUILT_PKG/app_version") -> $BUILT_PKG"
}

install_new() {
  STRICT=1 build "$1"
  bash "$D/install.sh" "$BUILT_PKG"
}

case "${1:-}" in
check) check ;;
build) [ $# -ge 2 ] || { echo "用法: update.sh build <zip>"; exit 2; }; build "$2" ;;
install) [ $# -ge 2 ] || { echo "用法: update.sh install <zip>"; exit 2; }; install_new "$2" ;;
*) sed -n '2,8p' "$0"; exit 2 ;;
esac
