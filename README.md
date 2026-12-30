# King（SPT-TKV）

[![License: CC BY-NC 4.0](https://img.shields.io/badge/License-CC_BY--NC_4.0-lightgrey.svg)](https://creativecommons.org/licenses/by-nc/4.0/)

King 是面向《逃离塔科夫》离线版（SPT / PVE 模式，适配版本 `1.4.0.49629`）的内存加载辅助工具集，包含游戏内功能插件 `TarkovAddons`、反射注入模块 `TarkovLauncherBypass` 以及 WinForms 单文件启动器。

## 功能特性

- **单文件内存运行**：启动器将运行所需的 DLL、sRDI 反射壳和配置文件压缩内嵌在 EXE 中，运行时通过共享内存与反射映射加载，不向游戏目录释放 DLL 或依赖文件。
- **视觉与地图**：玩家、物资、撤离点、任务点与容器透视；大地图与小地图（支持多楼层切换与过滤标记）。
- **武器与战斗**：自瞄、无后坐力、弹药 HUD、武器改装构建器与物品/装备编辑。
- **任务与养成**：任务状态查询与推进辅助、经验/等级调整、藏身处升级与健身房自动化、季节加成管理。
- **物资与行动**：物资传送、隔空开门、快速传送、防 AFK、AI 行为与数量限制、天气与场景切换。
- **角色外观与配置**：外观自定义、预设配置导入导出，以及针对 EFT 的 NVIDIA Smooth Motion 兼容设置（降低特定配置下的闪退概率）。

## 环境要求

- Windows 10 / 11（64 位），运行启动器需管理员权限。
- 《逃离塔科夫》离线版客户端，构建版本 `1.4.0.49629`（其他版本需自行生成对应的兼容性清单）。
- 编译环境：
  - Visual Studio 2022（MSVC v143/v145 工具链、C++23、Windows 10/11 SDK）
  - CMake 3.23+ 与 Ninja（也可用 Visual Studio 解决方案构建）
  - .NET Framework 4.x 自带的 `csc.exe`（用于编译 C# 启动器）
  - Python 3.10+（用于兼容性配置工具与测试脚本）

## 构建

### 1. 编译游戏内 DLL 与反射模块

在已加载 MSVC 环境的开发者终端中，执行：

```powershell
cmake -S ./ta_source -B build -G Ninja -DCMAKE_BUILD_TYPE=Prod
cmake --build build --target TarkovAddons TarkovLauncherBypass
```

也可以使用 Visual Studio 直接打开 `ta_source/TarkovAddons/TarkovAddons.sln` 进行构建。

### 2. 准备运行时 Payload

将构建产物与对应运行时文件放入 `launcher/payload/`：

- `TarkovAddons.dll` 与 `TarkovAddons.srdi.bin`
- `TarkovLauncherBypass.dll` 与 `TarkovLauncherBypass.srdi.bin`
- `ta/` 目录：包含 `launcher.cfg`、`compatibility/profiles/<游戏版本>/manifest.json` 以及地图/配置数据

> `.srdi.bin` 必须保持最新；若对应 DLL 的修改时间晚于 `.srdi.bin`，启动器构建脚本会报错并提示重新生成反射壳。

### 3. 编译启动器 EXE

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File ./launcher/build.ps1
```

编译产物输出到 `launcher/bin/TarkovOfflineLabLauncher.exe`。构建脚本会跳过 PDB、MAP 与日志等非必要文件，将所需运行时打包为 Deflate 压缩资源嵌入 EXE。

可选嵌入项：

- **登录音乐**：设置环境变量 `TA_LOGIN_MUSIC` 指向一个 MP3 文件后重新构建。未指定时，若用户图片目录下存在 `12月29日 (2).mp3` 则自动使用，否则构建时仅提示告警，不影响主程序运行。
- **旧版兼容 Payload**：将 `legacy_payload.zip` 放在 `launcher/` 目录下会自动嵌入；未提供时旧版磁盘挂载模式不可用，默认内存模式不受影响。

## 使用方法

1. 退出正在运行的游戏进程（`EscapeFromTarkov.exe`、`EscapeFromTarkov_BE.exe`）和官方启动器（`BsgLauncher.exe`）。
2. 以管理员身份运行编译好的 `TarkovOfflineLabLauncher.exe`。
3. 在登录界面点击“进入启动器”。程序会自动探测官方启动器位置；若自动探测失败，可通过环境变量 `TA_GAME_ROOT` 指定游戏根目录或官方启动器程序路径。
4. 等待主界面显示挂载完成（`King已挂载`），再正常启动官方启动器 `BsgLauncher.exe` 进入游戏。
5. 进入战局后通过菜单热键呼出功能面板；修改的配置仅在当前会话内存中生效。
6. 退出游戏后，启动器会自动释放共享内存并结束监视，游戏目录无需手动清理。

### 自检命令

构建后可运行自检确认 payload 挂载与恢复逻辑正常：

```powershell
./launcher/bin/TarkovOfflineLabLauncher.exe --self-test
```

## 项目结构

```text
.
├── README.md                         # 项目说明（本文件）
├── docs/                             # 文档索引
├── launcher/                         # WinForms 单文件启动器（C#）
│   ├── OfflineLauncher.cs            # 启动器主逻辑
│   ├── MemoryPayload.cs              # 内存 payload 解包与共享内存管理
│   ├── LegacyPayload.cs              # 旧版文件挂载兼容逻辑
│   ├── build.ps1                     # 启动器编译与资源内嵌脚本
│   ├── assets/                       # 图标与界面素材
│   └── payload/                      # 运行时二进制与 ta 配置（二进制不入库）
├── ta/                               # 独立挂载模式的兼容性配置清单
├── ta_source/                        # C++ 核心源码
│   ├── CMakeLists.txt                # 正式 CMake 构建入口
│   ├── external/                     # safetyhook、Zydis、nlohmann/json 等第三方库
│   ├── TarkovAddons/                 # 游戏内主插件源码、SLN/VCXPROJ 及私有依赖
│   ├── TarkovLauncherBypass/         # 前置反射注入与兼容模块源码
│   └── TarkovLauncherEntrypoint/     # 入口辅助模块源码
└── archive/                          # 历史归档代码（不参与构建）
```

## 已知限制与注意事项

- **仅限离线/PVE 环境**：本项目仅面向离线版学习与逆向研究，请勿用于官方在线服务器。
- **仅内存模式限制**：
  - 依赖 Unity 资产包落盘加载的 `chams`（材质透视）默认关闭，人物与物资方框透视等常规 ESP 功能正常。
  - 地图瓦片缓存、价格缓存网络落盘和运行日志默认关闭；配置修改重启后恢复默认。
- **模块 TLS 限制**：由于 DLL 通过反射映射而非系统加载器加载，原生 DLL 使用静态链接 CRT，线程局部状态通过 FLS 管理。

## 开源协议

本项目采用 [CC BY-NC 4.0](LICENSE)（署名-非商业性使用 4.0 国际）协议发布。

- 你可以自由分享、修改与再分发本项目内容。
- **仅限非商业用途**：不得将本项目或其衍生作品用于商业售卖、付费定制或牟利。
- 转载或修改时请保留原作者署名（Aki328）与本许可证说明。
- 第三方组件（如 	a_source/external/ 下的 SafetyHook、Zydis、imgui、nlohmann/json、Tracy 等）仍遵循其各自原有的开源许可证。
