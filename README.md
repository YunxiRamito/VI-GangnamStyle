# VI-GangnamStyle

[![License: MITNC-1.1](https://img.shields.io/badge/License-MITNC--1.1-blue.svg)](LICENSE)

**随时随地江南 Style** —— 无需 VISE、无需 Kerosene、无需 ViceHook 的 **GTA VI (1.0.2.1)** 原生舞蹈模组包（Launcher VI `mod-pack` / `mods-dir` Addon 架构）。

Standalone, **no-VISE / no-Kerosene / no-ViceHook** native dance mod-pack for **GTA VI (build 1.0.2.1)** — built as an extensible Launcher VI `mod-pack` (`mods-dir`) so new dances can be added as pure-data addon components without touching the core DLL.

---

## 1.2.0 安装 / Installation

- **Launcher VI** · 在目标仓库安装「随时随地江南Style」，勾选至少一个动作。已有用户更新核心即可，原有七个动作包和热键不变。新增支持 GimzzyLarp V5-1、Nerr 6.0.1、LarpSandwich 0.1.7-beta、EngineHook 3.3 和独立版 CNF v2 2027.1.1。原生仓库需启用 Mod 加载。
- **仅 CNF v2** · 使用 Launcher VI 2.0.1 或更新版本，在同一仓库再安装「江南 Style · CNF v2 加载器」。它使用 [Ultimate ASI Loader 10.1.4](https://github.com/ThirteenAG/Ultimate-ASI-Loader/releases/tag/v10.1.4) 的 x64 版本，无需 VISE，也不改动 cnf.exe。该加载器还会加载常规目录中的 ASI 插件，请先检查已有插件。
- **已有加载器** · 遇到已有的 winmm.dll 或 winmm.ini 时请勿覆盖。使用支持 LoadExtraPlugins 的 Ultimate ASI Loader 时，在其生效的 [GlobalSets] 中追加 `mods\vi_dance_core.dll`，多项用 `|` 分隔，保留原值。此时跳过工坊加载器。其他代理请先解决冲突。
- **确认与卸载** · 打开 `mods/vi_dance/vi_dance.log` 查看 `dance_controller: ready`。先关闭游戏，再停用或卸载配套加载器和模组包。手动合并配置时仅移除本模组对应的值。

Install the pack and select at least one dance. On CNF v2, add **Gangnam Style CNF v2 Loader** to the same build. All other ports use the native mods directory. The two release ZIPs contain the core and the optional loader only. For a manual install, extract the core beside the port executable, keep your existing config.ini and add dance data separately. On CNF v2 only, extract the loader alongside cnf.exe if winmm.dll and winmm.ini are both absent. With an existing compatible Ultimate ASI Loader, append `mods\vi_dance_core.dll` to `LoadExtraPlugins` under `[GlobalSets]` using `|` as the separator. Do not replace an existing proxy. Review other ASI plugins before starting.

CNF v2 2027.1.1 was tested through game image detection, slot discovery and controller initialization with game build 1.0.2.1. In-game choreography and the other new ports have not been play-tested.

## 特性 / Features

- **零外部框架依赖（No VISE / No Kerosene / No ViceHook）**
  - 单文件原生 DLL (`mods/vi_dance_core.dll`)，直接落盘到端口 `mods/` 目录，适配所有原生加载 `mods/*.dll` 的主流 PC 端口（VODKA、Vodka Continued/Legacy、Tequila、LarpCity、Larp-More-Better、Darner、Clancy、Larp-D、Suspect 等）。
  - 静态链接 MinGW 运行库，零外部 DLL 依赖；启动时通过 PE CodeView PDB (`game_*_master.pdb`) 与 1.0.2.1 字节签名自动定位游戏镜像，如检测到同进程已加载 `vi-emotes-pose.asi` / `VIEmotes.asi` 会安全避让避免双重 Hook。
- **8 个热键动作插槽（默认 `Ctrl+1` ~ `Ctrl+8`，均可改为单键或任意组合键）**
  - 默认 `Ctrl+1` 绑定 **江南 Style**，支持原地跳与移动时切换 `move.dat`。安装 **严苛的训练几乎要了我的命** 后，默认用 `Ctrl+2` 播放马克操和全曲循环音乐。
  - 所有 8 个插槽热键（`slot1_key`~`slot8_key`）与 NPC 联动键（`npc_toggle`，默认 `Ctrl+9`）均可配置为**单按键**（如 `F6`、`G`、`NumPad1`）或 **Ctrl/Alt/Shift 组合键**，格式 100% 兼容 Launcher VI 的 Mod 菜单快捷键录制器（内置 `community.vi-gangnamstyle.vi-menu.json`）。
  - 再次按同一插槽键停止；按另一插槽键无缝切舞；空插槽自动忽略。
- **支持边跑 / 走 / 跳边播放动画（可配置）**
  - `[gameplay] allow_move_while_dancing=true`（默认开启）：步行、奔跑、冲刺与跳跃都不会打断跳舞，腾空时自动关闭 Foot IK 防止脚部拉扯；`allow_walk_switch` 控制移动时是否切换 `move.dat`；`limit_move_speed` 控制是否限制为动作节拍步速（默认 `false`，保持原生移动与跳跃速度）。
- **一键 NPC 联动 (`Ctrl+9`，可在 `config.ini` / 启动器菜单自定义)**
  - 按 `Ctrl+9` 开关「附近 NPC 跟随跳舞」模式，附带轻量提示音。
  - 自由漫游时自动招募半径内（默认 `45 m`，上限 `64` 人）的附近行人同步共舞，并在行人倒地/被撞击/死亡时自动释放，避免穿模或空气墙。
- **剧情过场全程可用（主角 / 全体双模式）**
  - 覆写管线直接工作在 RAGE 骨骼求值层（`crmtMotionTree::Evaluate` → `cloth_job` → `eval_pose` / `fast_pose_job`），**不打断剧情任务脚本与镜头，不会导致剧情软锁**。
  - 剧情中 `Ctrl+9` 关闭 = 仅主角跳（自动追踪镜头切换、骨骼重绑与过场克隆主角模型）；`Ctrl+9` 开启 = 过场内所有人形角色全体齐跳！
- **暂停同步音频与两代轮转日志**
  - XAudio2 异步无缝循环播放 `loop.wav`，监听游戏内存暂停标志，打开暂停菜单时音乐与骨骼动画同步冻结，返回游戏瞬间精准恢复。
  - 每次启动自动将上一次日志轮转为 `vi_dance.prev.log`，严格只保留**本次启动 (`vi_dance.log`)** 与**上次启动 (`vi_dance.prev.log`)** 两份日志，不会无限膨胀磁盘。
- **Launcher VI MOD 包（Addon 扩展架构）**
  - 核心组件 (`00_core.zip`) 与动作资源组件 (`01_gangnamstyle.zip` 等) 分离，后续扩展新舞蹈只需新增纯数据组件包（`.dat` + `.wav` + `emote.json` + `icon.png`）。

---

## 按键说明 / Controls

| 按键 | 功能 |
| --- | --- |
| `Ctrl + 1` | 江南 Style |
| `Ctrl + 2` | [严苛的训练几乎要了我的命](addons/hardtraining/README.md) |
| `Ctrl + 3` | 加州女孩 |
| `Ctrl + 4` | Specialist（女神异闻录 4 无尽版） |
| `Ctrl + 5` | 酒醉的蝴蝶 |
| `Ctrl + 6` | 热爱105°C的你 |
| `Ctrl + 7` | 肃圣!! 萝莉神镇魂曲☆ |
| `Ctrl + 8` | 预留给其他动作 |
| `Ctrl + 9` | 切换附近 NPC / 剧情全体是否跟随跳舞（可在 `config.ini` 或启动器菜单修改） |

已安装的动作优先使用 `config.ini` 中 `[slots]` 的手动绑定，空白项按各 Addon 的 `default_slot` 自动分配。升级时请一并更新原有舞蹈组件，以免旧版与新版争用同一槽位。

---

## 目录结构（游戏端口 `mods/` 内）

```text
<port_dir>/mods/
├── vi_dance_core.dll                               # 核心组件 (00_core.zip, 必装)
└── vi_dance/
    ├── community.vi-gangnamstyle.vi-menu.json      # Launcher VI 四语设置菜单声明
    ├── config.ini                                  # 插槽绑定、热键、NPC 半径、音量、移动/剧情开关
    ├── vi_dance.log                                # 本次启动运行日志
    ├── vi_dance.prev.log                           # 上次启动运行日志（严格只留最近两次）
    └── addons/
        ├── gangnamstyle/                           # Addon 组件 (01_gangnamstyle.zip, 纯数据)
        │   ├── emote.json
        │   ├── stand.dat
        │   ├── move.dat
        │   ├── loop.wav
        │   └── icon.png
        ├── hardtraining/                           # Addon 组件 (02_hardtraining.zip, 纯数据)
        │   ├── emote.json
        │   ├── stand.dat
        │   ├── loop.wav
        │   └── icon.png
        ├── californiagurls/                        # Addon 组件 (03_californiagurls.zip, 纯数据)
        │   ├── emote.json
        │   ├── stand.dat
        │   ├── loop.wav
        │   └── icon.png
        ├── specialist/                             # Addon 组件 (04_specialist.zip, 纯数据)
        │   ├── emote.json
        │   ├── stand.dat
        │   ├── loop.wav
        │   └── icon.png
        ├── drunkenbutterfly/                       # Addon 组件 (05_drunkenbutterfly.zip, 纯数据)
        │   ├── emote.json
        │   ├── stand.dat
        │   ├── loop.wav
        │   └── icon.png
        ├── superidol105/                           # Addon 组件 (06_superidol105.zip, 纯数据)
        │   ├── emote.json
        │   ├── stand.dat
        │   ├── loop.wav
        │   └── icon.png
        └── loligodrequiem/                         # Addon 组件 (07_loligodrequiem.zip, 纯数据)
            ├── emote.json
            ├── stand.dat
            ├── loop.wav
            └── icon.png
```

### 如何制作新舞蹈 Addon 扩展包
无需重新编译 `vi_dance_core.dll`！在 `mods/vi_dance/addons/<your_dance_id>/` 下放入 `emote.json`、`stand.dat`（可选 `move.dat`、`loop.wav`、`icon.png`）即可被核心自动扫描并分配到 `Ctrl+1~8` 插槽。

仓库还内置了通用 MMD `.vmd` → VIAN v4 `.dat` 转换工具（支持贝塞尔曲线插值、烘焙 FK 与自动 2-bone 腿部 IK）：
```powershell
python tools/vmd_to_vian.py path/to/dance.vmd addons/<id>/assets/stand.dat
```
详见 [`addons/gangnamstyle/emote.json`](addons/gangnamstyle/emote.json) 与 [`addons/californiagurls/emote.json`](addons/californiagurls/emote.json)。

---

## 从源码构建 / Building from Source

需要 **MinGW-W64 GCC (x86_64 UCRT, C++20)** + **CMake 3.20+** + **Python 3.11+**：

```powershell
# 1. 构建与离线测试，无需游戏或动作资源
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
python tests/test_modpack_schema.py

# 2. 单独打包核心。若同时打包 CNF 加载器，传入上方官方 v10.1.4 发布页的原始 ZIP
python tools/pack_cnf.py --core-dll build/vi_dance_core.dll --out dist --ual-zip Ultimate-ASI-Loader-NoPDB_x64.zip

# 3. 仅在本地已有授权资源时生成完整工坊草稿
python tools/pack_modpack.py --core-dll build/vi_dance_core.dll --out dist
python tools/verify_modpack.py --dist dist
```

---

## 协议与致谢 / License & Credits

- 本项目源码采用 **[MITNC-1.1 (MIT + No Capture License)](LICENSE)** 协议发布。
- 骨骼解码 (`pose_core.hpp`)、1.0.2.1 骨骼 Hook 研究与江南 Style 原始动作/音频素材拆分自开源项目 **[skicarver522/VI-Emotes](https://github.com/skicarver522/VI-Emotes)**（MIT License），详见 [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md)。
- 另致谢 **MinHook**（BSD-2-Clause）、**VISE**（MIT）与 **ViceHook**（MIT）社区公开的 1.0.2.1 逆向文档。
