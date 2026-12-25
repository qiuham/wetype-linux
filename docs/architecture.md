# wetype-linux 架构

```
Fcitx5（系统自带，不修改、不打包）
  └─ libwetype-linux.so   src/fcitx   界面：按键、候选、设置页、托盘菜单、通知
       │ fd 3，按键/候选（common/proto.h）        │ fd 3，按行文本
       ▼                                          ▼
     wxengine             src/engine            wxnet            src/net
     打字引擎，驱动 wxime_*  ── wetype-net.sock ──▶ 联网和同步，驱动 net_*
                           ◀─ wetype-engine.sock ─ “去同步词库”
       └───────────────┬───────────────────────────┘
                 libwxime.so   convert/ 从官方 Mac 程序转换而来，不改算法
```

## 为什么分三个进程
- 官方代码崩溃时不带走 Fcitx（整个桌面的输入）。
- 官方代码用 libc++，Fcitx 用 libstdc++，不放在同一进程。
- wxengine 能看到所有输入内容，自己不联网；请求都经 wxnet 按白名单放行。

## 各部分的来源
| 功能 | 谁实现 |
|---|---|
| 拼音、候选、学习 | 官方 `wxime_*` |
| 个人词库、常用语同步 | 官方引擎（`wxime_group_sync_info_changed`），我们转发请求、代传文件（官方的 `wxime_register_client_cos_api` 回调） |
| 官方词库（新词、热词）更新 | 官方服务器下发（命令 4814/5、4814/6），wxnet 每天检查、下载、核对 MD5，写进数据目录 `packs/`；wxengine 启动时用官方 `wxime_add_cell_dict` 加载，发现清单变了就在空闲时退出、由插件按需重启。连续三次没加载完就停用这批（记在 `packs/bad`，同一版引擎一周后再试）。升级引擎时核对 `wxnet.cpp` 里的 `kPackVer`（官方 `cellDictVersion`） |
| 登录、加密、请求、推送 | 官方 `net_*` |
| WebSocket / HTTPS 传输 | 我们用 libcurl；官方由 Mac 系统库提供，这几处在 `convert/compat.cpp` 里换成我们的出口（`wxnative_set_net`、`wxnative_set_ws` 是我们加的，不是官方接口） |
| 关联设备、剪贴板的流程 | 我们编排；官方在 Mac 界面层，没有可调用的导出函数。命令号、报文字段取自官方程序（`docs/messages.proto`，由 `convert/protos.py` 读出） |
| 读写剪贴板 | 我们用 xcb/xfixes（X11） |
| 智能标点、括号补全、自动空格 | 我们在 `common/text.h` 和插件里做，规则与官方 Mac 版一致（官方写在界面层） |
| 模糊音、智能拼写 | 官方引擎的开关，启动引擎时传入 |
| 多端同步关、词库更新开 | wxnet 平时不连网，到时间才登录问一次就退出；不收推送、不查设备、不碰剪贴板 |
| 单机模式 | 插件不启动 wxnet、不给引擎传 net 参数（引擎不登录） |
| 界面 | Fcitx 公开插件接口，没有自绘窗口 |

配置只由 Fcitx 插件读取：插件把同步设置作为第一行经 fd 3 发给 wxnet，把模糊音/智能拼写/联网等开关作为启动参数发给 wxengine。两个子进程都不读 Fcitx 的配置文件，前端换成别的输入法框架时需要重写 `src/fcitx/`、`build.sh` 里编译插件的部分和 `install.sh`。

官方没有公开文档和头文件：函数名是官方二进制的导出符号，结构体布局来自分析。

## 目录
- `convert/` 官方引擎 → `libwxime.so`；升级时重跑
- `src/fcitx` `src/engine` `src/net` `src/common` 三个程序和共用协议
- `build.sh` 编译打包；`install.sh` 安装、更新、移除；`update.sh` 检查官方版本并用官方安装包转换编译
