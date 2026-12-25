# wetype-linux

在 Linux 的 Fcitx5 上直接运行**微信输入法**（WeType）的 Mac 版引擎，加上自研的 Fcitx5 插件、同步进程和转换工具。

> **非官方项目**，与腾讯、微信输入法没有任何关系。微信输入法、WeType 是腾讯的商标。
> 本仓库**不包含**腾讯的任何程序、词库或用户数据；使用时请自行从官方渠道获取 Mac 版安装包，并自行遵守其许可协议。

## 已测试的官方版本

转换和功能回归在官方 Mac 版 **3.0.4(702)** 上通过（含多端同步测试）；**3.0.5(706)** 上测过转换、编译和打字功能回归（未测多端同步）。官方后续版本若改动内部符号或结构，`convert/` 可能需要相应调整；`update.sh build` 会打印 `MISSING used:` 提醒，`update.sh install` 遇到时会停止。

## 功能

已实现（均可在 Fcitx 设置 → 微信拼音里开关）：

- 拼音输入、候选、组词、本地学习（官方引擎 `wxime_*`）
- 多端同步：个人词库、常用语（官方引擎自己同步）、剪贴板文字和图片；托盘菜单里配对、解除关联（只退出本机）
- 官方词库自动更新（默认开）：每天检查一次新词、热词，下载校验后在输入空闲时生效；与多端同步各自独立。基础词库随引擎版本更新
- 模糊音（14 组可选）、智能拼写（容错纠错）
- 智能标点（`12：00` → `12:00`）、括号自动补全、中文与英文/数字间自动加空格
- 单机模式（不联网，不启动同步进程，引擎不登录，也不更新词库）
- 引擎/程序更新：`update.sh` 检查官方版本，转换并安装新引擎（旧版保留，可回滚）

暂不支持：云候选、语音输入、AI 问答、翻译、五笔/双拼/繁体、英文拼写纠错、输入联想、表情包/颜文字、剪贴板历史。

## 架构

```
Fcitx5（系统自带，不修改、不打包）
  └─ libwetype-linux.so   src/fcitx    按键、候选、设置页、托盘菜单、通知
       │ fd 3，按键/候选                  │ fd 3，按行文本（配置 + 命令）
       ▼                                   ▼
     wxengine              src/engine    wxnet              src/net
     打字引擎，驱动 wxime_* ── wetype-net.sock ──▶ 联网同步，驱动 net_*
                           ◀─ wetype-engine.sock ── “去同步词库”
       └──────────────┬────────────────────┘
                 libwxime.so    convert/ 从官方 Mac 程序转换而来，不改算法
```

细节见 [docs/architecture.md](docs/architecture.md)。

- 官方引擎和联网代码都来自官方 Mac 程序；接口名取自其导出符号，结构体布局来自分析（没有公开文档）。
- 配置只由 Fcitx 插件读取：传给 `wxnet` 的是 fd 3 第一行的配置，传给 `wxengine` 的是启动参数；两个子进程不读 Fcitx 的任何配置。
- 插件只使用 Fcitx5 公开接口，不修改、不打包 Fcitx。剪贴板用 X11（XCB/XFixes），目前只支持 X11/XWayland 会话。

## 构建

依赖一台 Linux x86-64 机器（在 Debian 13 上开发）以及一个 sysroot 形式的工具链目录（其中有 `root/usr/...`），里面需要：

- LLVM 19（`clang`、`clang++`、`ld.lld`）和 GNU binutils 的 `x86_64-linux-gnu-nm`
- libc++ / libc++abi / libunwind 的开发文件，GCC 14 的 crt 文件与 libgcc，glibc 的 crt 文件（`Scrt1.o`、`crti.o`、`crtn.o`、`libc_nonshared.a`）和 zlib
- libcurl、OpenSSL、libxcb、libxcb-xfixes、stb 头文件
- Fcitx5 5.1 的开发头文件（Core/Utils/Config/notifications）
- 运行时工具：`python3`、`curl`

工具链目录可用 `WETYPE_TOOLCHAIN=/path/to/toolchain` 指定；不指定时依次找仓库同级的 `wetype-work/toolchain` 和仓库内 `toolchain/`。链接时还会直接用到宿主机的 `/lib/x86_64-linux-gnu`（glibc、libcurl、libcrypto、libxcb 等，同 Debian 13 的 SONAME；libcurl 需支持 WebSocket）；安装时要求当前用户已有运行中的 Fcitx5。

```sh
# 用官方 Mac 安装包（WeTypeInstaller_*.zip，内含 WeType.app）转换引擎并编译打包
./update.sh build /path/to/官方安装包.zip
# 输出类似：已编译：3.0.4(702) -> ~/.cache/wetype-linux/update/b.XXXX/pkgdir

# 安装（会备份配置和词库，重启 Fcitx5；旧版留在 ~/.local/lib/wetype-linux.prev）
./install.sh ~/.cache/wetype-linux/update/b.XXXX/pkgdir

# 查官方是否有新版本（读取 z.weixin.qq.com 的版本接口）
./update.sh check
# 或者直接转换、编译并安装
./update.sh install /path/to/新安装包.zip
```

也可以分步：把官方 `WeType.app` 放到工作目录 `app/`，抽出 x86-64 切片为 `engine.x64`（`update.sh build` 里的 Python 做了这件事），然后：

```sh
bash convert/convert.sh <工作目录>   # 生成 out/libwxime.so（工作目录需有 tc/root 和 engine.x64）
bash build.sh <工作目录>             # 编译三个程序，生成 pkgdir/（需要 out/libwxime.so、app/）
```

## 使用

1. 安装时 `install.sh` 会尝试把“微信拼音”加入 Fcitx 的输入法列表，不改你已有的默认输入法；请在 Fcitx 配置里确认它已加入分组，需要时设为默认。
2. 设置：Fcitx 设置 → 微信拼音 → 配置。可以调每页候选数、标点、模糊音、智能拼写、单机模式、多端同步等。
3. 配对：切到微信拼音并点进输入框，托盘图标菜单 → 多端同步 → 关联其他设备，把 6 位匹配码输到手机的微信输入法里。

配置在 `~/.config/fcitx5/conf/wetype-linux.conf`（权限 600，可能包含代理地址）。数据在 `~/.local/share/wetype-linux/`。

## 隐私

- 引擎进程能看到输入内容，但不自己联网：它的网络请求经本机套接字只转发词库同步所需的白名单命令。
- 官方词库自动更新默认开启：没开多端同步时，每天约连一次腾讯服务器（失败时每小时重试），使用随机生成的匿名设备身份，只发引擎和词包的版本号，不含输入内容，问完就断开。可在设置里关掉，单机模式下也不会连接。
- 多端同步（剪贴板、个人词库、常用语）使用官方联网代码和官方服务器；剪贴板文字/图片会同步给同一同步组的其他设备。标了 `x-kde-passwordManagerHint` 为密码/隐藏的内容不同步（不保证识别所有密码管理器）。
- 单机模式下同步进程不启动、引擎不登录。
- 本项目不会上报任何额外数据。

## 许可

除 `src/engine/wxime.h` 和 `src/engine/sesscfg_official.h` 两个文件按 MPL-2.0 授权外，本项目代码以 MIT 许可发布，见 [LICENSE](LICENSE)。这两个文件的接口整理参考了 MinIME 项目，见 [THIRD_PARTY.md](THIRD_PARTY.md)。
