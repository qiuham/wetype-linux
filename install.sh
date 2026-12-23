#!/bin/bash
# install.sh            安装（文件须已在 ~/.local/lib/wetype-linux）并重启 Fcitx5
# install.sh <新版目录>  更新程序（旧版留在 wetype-linux.prev，词库另存一份）
# install.sh uninstall  从 Fcitx5 移除（保留程序和词库，最后会打印它们的位置）
set -u
XDG_DATA=${XDG_DATA_HOME:-$HOME/.local/share}; XDG_CONF=${XDG_CONFIG_HOME:-$HOME/.config}
L=$HOME/.local/lib/wetype-linux; A=$XDG_DATA/fcitx5/addon/wetype-linux.conf; I=$XDG_DATA/fcitx5/inputmethod/wetype-linux.conf; P=$XDG_CONF/fcitx5/profile
UID_=$(id -u)
PID=$(pgrep -o -u "$UID_" -x fcitx5) || { echo "Fcitx5 没在运行"; exit 1; }
FCITX=$(command -v fcitx5) || FCITX=/usr/bin/fcitx5
mapfile -d '' ENVV < /proc/$PID/environ
start() { (cd "$HOME" && setsid env -i "${ENVV[@]}" "$FCITX" -d >/dev/null 2>&1 </dev/null); for i in $(seq 40); do fcitx5-remote -n >/dev/null 2>&1 && return 0; sleep .25; done; return 1; }
stop() { fcitx5-remote -e; for i in $(seq 40); do pgrep -u "$UID_" -x fcitx5 >/dev/null || return 0; sleep .25; done; return 1; }
write_confs() { mkdir -p "$(dirname "$A")" "$(dirname "$I")" || return 1; sed "s#@DIR@#$L#" "$L/addon.conf" > "$A" || return 1; cp "$L/inputmethod.conf" "$I" || return 1; }
check_pkg() { local f; for f in wxengine wxnet libwetype-linux.so libwxime.so addon.conf inputmethod.conf app_version dict/index.json; do [ -e "$1/$f" ] || { echo "$1 缺少 $f"; return 1; }; done; [ -x "$1/wxengine" ] && [ -x "$1/wxnet" ]; }
if [ "${1:-}" = uninstall ]; then
  stop || exit 1
  if ! python3 -I - "$P" <<'PY'
import sys,re
p=sys.argv[1]; s=open(p).read(); parts=re.split(r'(?m)^(?=\[)',s); parts=[x for x in parts if not re.search(r'(?m)^Name=wetype-linux$',x)]; out=[]
for x in parts:
    m=re.match(r'\[Groups/0/Items/\d+\]',x)
    if m: x=f'[Groups/0/Items/{len([y for y in out if y.startswith("[Groups/0/Items/")])}]'+x[m.end():]
    out.append(x)
open(p,'w').write(re.sub(r'(?m)^DefaultIM=wetype-linux$','DefaultIM=keyboard-us',''.join(out)))
PY
  then echo "修改 $P 失败，恢复启动 Fcitx5"; start; exit 1; fi
  rm -f "$A" "$I"; start && echo "已移除。程序：$L  词库：$XDG_DATA/wetype-linux（不需要可自行删除）"; exit
fi
NEW=${1:-}; W=$XDG_DATA/wetype-linux
if [ -n "$NEW" ]; then check_pkg "$NEW" || exit 1; mkdir -p "$(dirname "$L")" || exit 1; rm -rf "$L.new"; cp -r "$NEW" "$L.new" || { echo "复制到 $L.new 失败"; exit 1; }; fi
[ -n "$NEW" ] || [ -x "$L/wxengine" ] || { echo "缺少 $L"; exit 1; }
B=$XDG_CONF/fcitx5-backup-$(date +%Y%m%d-%H%M%S); cp -a "$XDG_CONF/fcitx5" "$B" || { echo "备份配置失败"; exit 1; }; echo "备份：$B"
stop || { echo "Fcitx5 没有退出，未做改动"; exit 1; }
# 停掉 Fcitx5 之后的失败处理：尽量恢复原程序、注册文件、profile，并重新启动
rollback() {
  if [ -n "$NEW" ]; then
    if [ -d "$L.prev" ]; then rm -rf "$L"; mv "$L.prev" "$L" 2>/dev/null; write_confs 2>/dev/null; else rm -rf "$L"; rm -f "$A" "$I"; fi
  else rm -f "$A" "$I"; fi
  [ -f "$B/profile" ] && cp "$B/profile" "$P" 2>/dev/null
  start >/dev/null 2>&1 || true
}
if [ -n "$NEW" ]; then
  if [ -d "$W" ]; then cp -a "$W" "$W.bak-$(date +%Y%m%d-%H%M%S)" || { echo "词库备份失败"; start; exit 1; }; echo "词库已备份到 $W.bak-*"; fi
  rm -rf "$L.prev"; [ -d "$L" ] && { mv "$L" "$L.prev" || { echo "无法保留旧版"; start; exit 1; }; }
  mv "$L.new" "$L" || { echo "无法换上新版"; [ -d "$L.prev" ] && mv "$L.prev" "$L"; start; exit 1; }
fi
if ! write_confs; then echo "写入输入法注册文件失败"; rollback; exit 1; fi
if ! grep -q '^Name=wetype-linux$' "$P"; then
  if ! python3 -I - "$P" <<'PY'
import sys,re
p=sys.argv[1]; s=open(p).read()
m=re.findall(r'\[Groups/0/Items/(\d+)\]',s); n=max(map(int,m),default=-1)+1
item=f'[Groups/0/Items/{n}]\n# Name\nName=wetype-linux\n# Layout\nLayout=\n\n'
i=s.find('[GroupOrder]')
if i<0: s=s.rstrip('\n')+'\n\n[GroupOrder]\n'; i=s.index('[GroupOrder]')
open(p,'w').write(s[:i]+item+s[i:])
PY
  then echo "无法修改 $P"; rollback; exit 1; fi
fi
if start; then echo "Fcitx5 已重启，当前：$(fcitx5-remote -n)"; else echo "启动失败，恢复"; rollback; exit 1; fi
