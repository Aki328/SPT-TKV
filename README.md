# king — Tarkov Offline Lab 技术说明

这是 EFT `1.4.0.49629` 离线实验版的外壳、启动器、兼容配置和逆向还原资料仓库。项目显示名称为 `king`，内部旧名称仍保留在部分历史源码和文件名中。

> **2026-12-30 单 EXE 仅内存模式（当前交付）：** 交付文件是
> `D:\桌面\塔科夫魔法开发\12_30界面与功能完善版\仅exe文件\TarkovOfflineLabLauncher.exe`。payload 压缩内嵌在 EXE 中，启动后解压到命名共享内存；stage1/stage2 通过 sRDI 反射映射，不再向游戏目录复制 DLL 或 `ta\` 文件。直接双击 EXE，进入主界面后等待 `King已挂载`，再启动 `BsgLauncher.exe`。运行时不写日志、价格缓存或地图缓存；`chams` 因依赖写 Unity 资产包而关闭；配置修改只保留在当前会话。下文涉及“挂载/备份/恢复文件”的内容是历史文件挂载实现，当前仅保留旧版遗留标记的恢复路径。详见 `launcher/README.md`。

> **当前状态（2026-12-29 20:26）：**
> - 局外启动器：可构建，挂载与 `--self-test` 已验证；已修复“BsgLauncher 先退出、游戏仍在运行导致恢复 TarkovAddons.dll 失败”的问题——现在会等待 `EscapeFromTarkov.exe` / `EscapeFromTarkov_BE.exe` 全部退出后恢复，并在占用时持续重试。
> - 游戏内：`1.4.0.49629` 启动崩溃已实机验证修复（新日志 `domain/assembly table built`、`IL2CPP compatibility profile loaded`、`IL2CPP API loaded`，用户确认游戏功能正常）。局内菜单改为冷色 Glacier Slate 圆角界面：顶栏头像 + `KING`，右侧独立图标竖栏分战局/视觉/成长/物品/设置五组；商人名固定英文；默认语言修正为简体中文（`ch`，索引 11）；主窗口背景、边框与整窗阴影已移除，顶栏与内容大框同宽对齐，右侧竖栏完全外置；搜索框接入 IME 中文输入；左上角品牌图标使用与菜单相同的淡入淡出 alpha，不再与菜单消失不同步。
> - 游戏闪退修复：`19:28`、`19:30` 两次崩溃的 minidump 都指向 `UnityGfxDeviceWorker → NvPresent64.dll`，异常 `0xC0000409`；NVAPI 查询确认 `Escape From Tarkov` 配置的 `SmoothMotion-Enable` 为 1。启动器现在启动时仅对 EFT 配置将 Smooth Motion 设为 0（不影响其他游戏），本机已验证值从 1 变为 0。
> - 局外界面：角色头旁的背景塔/细线已从素材清除；上方无框横向跑马灯改用“我现在什么也不缺了”“经过努力与汗水后能看见常人看不见的东西”“玩了这个高兴得十年不玩游戏了！”“高敏手感好”“斗宗强者”五句，并修正首尾衔接实现无缝循环；开场白和功能介绍已改为确认版 PVE 文案，开场白与正文统一右对齐，开场白使用 14.25pt 粗体；正文以 `|` 分段，段内不拆行，只在段与段之间换行；长句优先占用可用宽度更大的行，过窄行自动留空；问号正常显示，其余标点按原规则转为空格；启动器最外圈为 26px 圆角，并保留圆角处的人物像素；挂载文案统一为 `King已挂载`。

## 快速开始

前置条件：

- Windows 10/11 x64。
- 启动器 EXE 已嵌入 `requireAdministrator` 清单，启动时会请求管理员权限。
- BsgLauncher 位于：

```text
E:\steam\steamapps\common\Escape from Tarkov\launcher\BsgLauncher.exe
```

- 使用前退出已经运行的 BsgLauncher 和旧 king 启动器实例。

```powershell
# 1. 启动局外挂载器
.\launcher\bin\TarkovOfflineLabLauncher.exe

# 2. 等窗口显示“King已挂载”，再用正常方式启动 BsgLauncher
#    BsgLauncher 登录并进入游戏后，游戏启动流程会读取挂载文件。

# 3. 退出游戏并关闭 BsgLauncher 后，启动器会自动恢复原始文件。
```

注意：当前 payload 已包含 `1.4.0.49629` 启动崩溃修复，并已实机验证可进入游戏；后续实机测试仍需确认菜单显示与退出恢复。

## 目录结构

```text
.
├── README.md                         # 项目总说明（本文件）
├── docs/                             # 交接文档、崩溃修复记录与符号索引
├── launcher/                         # C# 局外启动器（离线单 EXE 内存加载）
│   ├── OfflineLauncher.cs            # 启动器主程序
│   ├── MemoryPayload.cs              # 内存 payload 加载
│   ├── LegacyPayload.cs              # 旧版 payload 兼容逻辑
│   ├── build.ps1                     # csc 编译脚本（内嵌 payload）
│   ├── assets/                       # 图标与界面素材
│   └── payload/                      # 运行时二进制、ta 配置与地图（二进制不入 Git）
├── ta/                               # 独立挂载链路的兼容配置清单
├── ta_source/                        # TarkovAddons 完整 C++ 源码与正式工程
│   ├── CMakeLists.txt                # 正式 CMake 构建入口
│   ├── external/                     # safetyhook / Zydis / nlohmann 第三方库
│   └── TarkovAddons/                 # 主 DLL 源码、vcxproj/sln 及本地第三方库
└── archive/                          # 历史归档（旧版重复启动器源码、早期逆向骨架）
```

`ta_source/` 是完整的游戏内 C++ 源码树，正式构建入口为 `ta_source/CMakeLists.txt`（或 `ta_source/TarkovAddons/TarkovAddons.sln`），经源码清单与第三方依赖核对完整，可通过 CMake 配置。根目录早期的骨架占位 `CMakeLists.txt` 与残缺的 `launcher_bypass/` 已移入 `archive/` 归档，不再参与构建。

## 构建说明（当前仓库布局）

### 游戏内 DLL（`ta_source`）

```powershell
# 在 Visual Studio 开发者 PowerShell / 已加载 vcvars64 的环境中：
cmake -S .\ta_source -B build -G Ninja -DCMAKE_BUILD_TYPE=Prod
cmake --build build --target TarkovAddons
```

编译产物位于 `build/` 下，复制所需 DLL 及 sRDI blob 到 `launcher/payload/` 后，可用于启动器内嵌打包。

### 局外启动器

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\launcher\build.ps1
```

- 构建前确保 `launcher/payload/` 下有 `TarkovLauncherBypass.dll`、`TarkovAddons.dll`、对应 `.srdi.bin` 以及 `ta/` 运行时文件。
- 登录音乐通过环境变量 `TA_LOGIN_MUSIC` 指定（缺省时若 `%USERPROFILE%\Pictures\12月29日 (2).mp3` 存在则自动使用，否则仅告警跳过）。
- `launcher/legacy_payload.zip` 为可选旧版资源包，不存在时启动器仍可编译，但旧版 payload 模式不可用。
- 编译输出写入 `launcher/bin/`，该目录已被 `.gitignore` 忽略。

## 运行架构

### 局外启动器

```text
TarkovOfflineLabLauncher.exe
  ├─ 固定定位 BsgLauncher.exe
  ├─ 启动时读取 payload，写入 %LOCALAPPDATA%\king-launcher\active-session.txt
  ├─ 备份原文件到 %TEMP%\TarkovOfflineLab\<timestamp>\
  ├─ 等待 BsgLauncher 主窗口
  ├─ 等待 BsgLauncher 与 EscapeFromTarkov/BE 进程全部退出
  ├─ 清理残留 BsgLauncher 进程并恢复原文件（占用时持续重试）
  └─ 退出/再次启动时先处理未完成的挂载
```

特点：

- 不启动 BsgLauncher，不启动 `EscapeFromTarkov.exe`。
- 界面中已没有路径输入框，也没有“启动并在游戏启动后注入”按钮。
- 不使用 PowerShell 作为 UI 宿主，不使用远程线程注入。
- 只挂载 `TarkovAddons.dll`、`TarkovLauncherBypass.dll`、`vk_swiftshader.dll` 与 `ta\` 下运行时文件。
- 跳过 `*.pdb`、`*.map`、`*.log`、`*.md`。
- `BsgLauncher` 的 Login 窗口阶段不视为正式会话；只有在已观察到的 `EscapeFromTarkov.exe` / `EscapeFromTarkov_BE.exe` 也退出后，才触发恢复。

### 游戏内加载链

```text
BsgLauncher.exe
  └─ vk_swiftshader.dll（代理）
        └─ TarkovLauncherBypass.dll（stage1）
              └─ TarkovAddons.dll（stage2，手动映射）
```

`launcher/payload/ta/launcher.cfg`：

```ini
stage1=TarkovLauncherBypass.dll
stage2=TarkovAddons.dll
spoofer=false
disabler=true
inject=true
```

stage2 从 `ta/compatibility/profiles/<build>/manifest.json` 读取 IL2CPP 导出、函数 RVAs 和补丁模式。当前发布 payload 只带：

```text
ta/compatibility/profiles/1.4.0.1.49629/manifest.json
```

旧 `1.4.0.0.49581` 配置保留在完整源码仓库中，用于对比和归档。

## 构建与自检

### 局外启动器

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\launcher\build.ps1
.\launcher\bin\TarkovOfflineLabLauncher.exe --self-test
```

自检通过输出：

```text
backup/restore self-test passed
```

自检覆盖：payload 挂载、DLL 复制、跳过 PDB、备份、恢复、删除本次新增文件、`ta` 空目录清理。

### 游戏内 DLL

完整源码树使用 CMake/Ninja，构建目标为 `TarkovAddons`：

```powershell
# 在完整源码树的开发者环境中：
cmake --build build --target TarkovAddons --clean-first
```

产物：

```text
...\eft_adapt\reloaded37\build\out\prod\with_aimbot\TarkovAddons.dll
```

然后复制到 `launcher/payload/TarkovAddons.dll`。本仓库内的逆向骨架缺少完整函数体、stage1 源文件和外部库，尚不具备直接用它重新构建该 DLL 的条件。

## 当前兼容配置

当前游戏文件：

```text
EscapeFromTarkov.exe        1.4.0.49629
ProductVersion              1.4.0.1-49629
GameAssembly SizeOfImage    135798784 (0x8182000)
GameAssembly timestamp      0x6B328454
GameAssembly text sha256    d8f1b94e1a30db322a61178e955dcd2f328e3066592f3579321d9dfafbc89b74
UnityPlayer                 与 1.4.0.0.49581 相同
```

新增配置 `ta/compatibility/profiles/1.4.0.1.49629/manifest.json` 的处理：

- 22 个 IL2CPP 导出名称继续存在，按名称解析。
- 13 个必需的 `unity6_body_*` native RVAs：在 1.4.0.0.49581 的基础上统一加 `0x1F0`，并核对了新地址的入口指令。
- `run_validation_movenext`：通过唯一模式重新定位到 `0xB55080`。
- `be_client_init`、`be_client_start` 仍通过旧地址模式匹配；UnityPlayer 的 `be_service_check` 地址和模式保持不变。
- 4 个可选游戏代码扫描符号在新版本中未重新定位，manifest 中留空，使对应守卫按 fail-closed 跳过：`UpdateStrengthCurveCache`、`DirectApplyMotion`、`SimpleCharacterController.SingleMove`、`ScopeOverlayRenderer.RecordLens`。
- 静态验证：

```powershell
D:\python3.13.12\python.exe ...\tools\manifest_tool.py validate `
  ...\compatibility\profiles\1.4.0.1.49629\manifest.json `
  --module-dir <包含本次 GameAssembly.dll 与 UnityPlayer.dll 的目录>

D:\python3.13.12\python.exe ...\tools\verify\verify_manifest.py `
  ...\compatibility\profiles\1.4.0.1.49629\manifest.json <module-dir>
```

结果：`manifest_tool.py validate` 为 `Manifest validation passed`（仅可选符号未解析警告）；`verify_manifest.py` 为 `PASS 44 symbol(s) verified`。

> 注意：当前崩溃发生在 stage2 自己的 boot 阶段，早于日志中的 `IL2CPP compatibility profile loaded`。因此上面的“静态校验通过”尚不足以证明游戏内已经可用。

## 界面修改

- 局外窗口名称：`king`。
- 游戏内产品名：`king`（`util/globals.h`）。
- 游戏内菜单位置：浮动面板，顶部为可拖动区域，窗口 id 仍为 `king##MenuWindow`（无标题栏，界面不显示旧 `king / v3.7` 标题与版本胶囊）。
- 局内配色：改为 Glacier Slate 冷色配色（深夜蓝灰底/表面、冰川青 `accent`、长春花蓝 `accent2`），保留稳定的 floating panel 绘制和淡入淡出。
- 局内布局：顶栏是独立圆角盒，内有头像图标 + 大写 `KING` 品牌框、搜索框和关闭按钮；其左右边缘与下方大圆角内容框严格对齐（均从窗口左侧 18px 开始，宽度同为 `窗口宽 - 18×2 - 84 - 16`）。右侧五个圆角图标竖条（战局、视觉、成长、物品、设置）整体位于顶栏和内容大框之外，与两者都保持 16px 透明间距；页头保留模块数量胶囊，卡片使用分组图标与圆角层次。Glacier Slate 浮动主窗口自身不再绘制背景、外边框或整窗阴影（`SetNextWindowBgAlpha(0)`、`WindowBorderSize=0`），因此间隙显示游戏画面，顶栏、内容大框与五个竖栏真正分离。窗口默认 1180×740，可缩至 980×620；允许部分移出屏幕边缘，拖出后松开时平滑回弹到至少保留 112px 可见区域。顶栏品牌图标的 `AddImage` 显式传入 `GetColorU32` 的白色 tint，使其随 `ImGuiStyleVar_Alpha` 与菜单一起淡入淡出。
- 局内商人名称：`PlayerModule` 的交易商选择改用英文显示列表（`Lightkeeper`、`Ragman`、`Arena Manager`、`Peacekeeper`、`Skier`、`Prapor`、`Jaeger`、`Mechanic`、`Therapist`、`BTR`），并关闭选项翻译，所有语言下保持英文。
- 局内默认语言：修正为简体中文——`default_locale_index()` 在语言发现前按内嵌资源计数排除无资源的 `mx`，默认索引为 11；payload 的 `legit_sel` 同步改为 11。
- 局内搜索中文输入：`gui/dxhook/dxhook.cpp` 在菜单显示期间恢复游戏窗口的默认 IME 上下文（`ImmAssociateContextEx` + `IACE_DEFAULT`），通过 `WM_IME_COMPOSITION`/`GCS_RESULTSTR` 读取 IME 提交字符串并使用 `AddInputCharacterUTF16` 送入 ImGui；同时处理 `WM_IME_CHAR`/IME 窗口消息，候选窗由 ImGui 默认 `Platform_SetImeDataFn` 跟随输入光标。
- 游戏内强制完成栏：已从 `QuestModule` 界面注册中删除。
- 鸣谢页：当前完整源码中没有界面入口。
- 旧人物左侧像素条纹：来源是 `OfflineLauncher.cs` 中 `art.Paint` 的 8 条 `DrawLine` 扫描线；该绘制循环已删除。本次换用 `launcher/bin/人物抠图_联合遮罩.png`（原图另存为 `assets/zlyq_isnet_union.original.png`），清除角色头旁的背景塔形像素条和弧形细线后作为 `assets/zlyq_isnet.png` 使用；早先原图保存在 `assets/zlyq_isnet.original.png`。
- 局外启动器默认管理员运行：`launcher/app.manifest` 使用 `requireAdministrator`，由 `launcher/build.ps1` 嵌入 EXE。
- 局外启动器窗口/任务栏图标：使用 `launcher/assets/app.ico`（由附件人物头像裁剪生成），同时通过 `/win32icon` 写入 EXE 资源并作为 `app.ico` 嵌入资源，`KingForm.Icon` 在创建窗口时加载；不再显示 Windows 默认程序图标。原图保存在 `launcher/assets/app_icon_source.png`。
- 局外启动器人物图：改用 `launcher/assets/zlyq_isnet.png`；原 580×680 背景框与 580×650 图片框尺寸不变，人物图层向左偏移 220 px、向下偏移 55 px（相对 Zoom 居中位置）。被踩角色手部最低点与原框底边（y=680）对齐，左侧按 580 px 显示边长计超出约 37.9%。
- 局外启动器透明溢出：窗口区域由原 1080×680 界面矩形（左 580×680 青蓝框、右 500×680 信息栏，等高）与人物在框外的可见轮廓合并，框外其余区域透明并鼠标穿透；窗口外框 1300×694，按可见界面居中。界面矩形的四个外角改为 26px 圆角，右侧面板与左侧背景共用同一圆角外轮廓。`AddOverflowOutline` 的“基础区域”判定改为 `InsideRoundedRect`，因此人物落在圆角弧内、原先位于矩形内但不在圆角形状内的像素也会重新并入 Region，左下角贴图不会被圆角裁掉。
- 局外启动器滚动文字：去掉了竖向滚动的圆角底框；上方跑马灯改为“我现在什么也不缺了 / 经过努力与汗水后能看见常人看不见的东西 / 玩了这个高兴得十年不玩游戏了！ / 高敏手感好 / 斗宗强者”五句，以“   ·   ”分隔并在末尾带同样分隔符。使用 `Microsoft YaHei UI` 16pt 粗体，46 px/s，33 ms 刷新；测量包含尾部空格，循环宽度不再额外加 96px 空隙，并在每一帧同时绘制左移前的上一份副本，因此从末字回到首字时无缝衔接。
- 局外启动器介绍文本：开场白为“被 Boss 折磨得气得差点去见尼基塔浮木了吗？”和“我看你骨骼惊奇，这里有个魔法赠与你”，使用 `Microsoft YaHei UI` 14.25pt 粗体并与正文统一右对齐；正文为确认版 PVE 文案，按 `|` 分隔为七段：“King 是给 PVE 版准备的作弊启动器 | 经过磨练的人，屏幕上能看见更多常人看不见的东西 | 物资、撤离点、玩家和 Boss 一眼看穿 | 任务、等级、装备和藏身处一键安排 | 无敌、无限弹药、无后坐力随时待命 | 别人进图是求生，你进图是体验当 Boss | 别人压枪靠手，你压枪靠设置”。每段作为一个整体测量，段内不截断，只在段与段之间换行并右对齐到右侧 22px 边距；放不下的过窄行自动留空，长句优先占用人物轮廓更靠左、可用宽度更大的行；问号正常显示，其余标点按原规则转为空格；正文 11.75pt 常规体，`StringFormat.GenericTypographic`。
- 局外挂载文案：状态标题与提示统一为 `King已挂载`（K 大写），例如“King已挂载；退出游戏并关闭 BsgLauncher 后自动恢复文件。”

## 当前已知问题和排查

1. **游戏 1.4.0.49629 启动崩溃（已修复，已实机验证进游戏）**
   - 根因：新版 `Class::FromTypeDefinition` 入口为 `0x618490`，旧 guard 仍按 `0x6182A0 + 0x37E = 0x61861E` 安装 MidHook；该地址落在新版函数内部一条 `and eax, imm32` 指令的立即数字节上，补丁后执行流落到 `0x618622` 并触发 `0xC0000096`。
   - 已同步更新所有启动期硬编码 RVA（materializer、HasParentUnsafe、SetupFields、Class::Init 相关 hook、typeHandle 转换）以及 `s_Assemblies`（`0x78AA650`）；`unity6_body` 的旧 RVA 回退表也更新为 49629 值，profile 中留空的可选符号改为 fail-closed。
   - 已重建 `TarkovAddons.dll` 并更新 payload；用户实机登录后确认功能正常，日志出现 `domain/assembly table built`、`IL2CPP compatibility profile loaded`、`IL2CPP API Loaded`，游戏运行至 18:05:37。

2. **退出游戏后恢复失败（已修复，待再次实机验证）**
   - 现象：退出游戏后局外启动器停在“恢复失败”，`restore-errors.log` 指向 `TarkovAddons.dll` 访问被拒绝，文件残留。
   - 根因：BsgLauncher 启动游戏后先退出，旧启动器只监视 BsgLauncher，游戏进程仍持有 `TarkovAddons.dll` 时就开始恢复；失败后不再等待和重试。
   - 修复：新增 `GameProcesses` 监视 `EscapeFromTarkov.exe` / `EscapeFromTarkov_BE.exe`；只有 BsgLauncher 与游戏进程全部退出后才恢复；`RestoreWithRetry` 在游戏运行期间持续等待，恢复阶段最长重试 240 次；关闭启动器时若游戏仍在运行会阻止关闭并等待。

3. **可选守卫被跳过**
   - `movement_speed_guard`、`motion_nan_guard`、`sc_position_guard`、`scope_lens_record_hook` 在新版本 manifest 中 RVA 留空，按 fail-closed 跳过，待后续重新定位。

4. **启动器当前为单次挂载**
   - 一轮游戏结束后，窗口显示“文件已恢复”；下一次使用需关闭并重新打开启动器。

5. **游戏日志保留**
   - 恢复流程删除本次复制的模组文件和空 `ta` 目录，不删除游戏自己产生的日志文件。

6. **NVIDIA Smooth Motion 导致 `NvPresent64.dll` 崩溃（已修复）**
   - 现象：进入游戏约 70–80 秒后闪退，Windows 应用错误为 `EscapeFromTarkov.exe`、出错模块 `NvPresent64.dll`、错误偏移 `0x199601`、异常 `0xC0000409`（子码 7 `FAST_FAIL_FATAL_APP_EXIT`）。
   - 转储根因：崩溃线程为 `UnityGfxDeviceWorker`，调用栈为 `NvPresent64!NVP_Init_Vulkan+0x193bb1`；`TarkovAddons` 与该崩溃栈无关。`NvPresent64.dll` 是 NVIDIA Smooth Motion 运行库，EFT 官方 2025-11-16 更新公告也建议关闭 Smooth Motion。
   - 本机确认：通过 NVAPI DRS 查询 `Escape From Tarkov` 配置，`SmoothMotion-Enable`（setting `0xB0D384C0`）原值为 `1`（开启）；全局 Base Profile 没有该覆盖项。
   - 修复：启动器 `NvidiaSmoothMotion.DisableForEft()` 在显示界面前用 NVAPI DRS 仅修改 `Escape From Tarkov` 配置，将该值写为 `0` 并保存；本机复查已为 `0`。该修复不触碰其他游戏或全局配置。若 NVIDIA App 中重新开启此项，启动器下次启动会再次关闭；也可在 NVIDIA App → 图形 → 程序设置 → Escape from Tarkov 手动关闭 Smooth Motion。

## 日志

默认位置：

```text
E:\steam\steamapps\common\Escape from Tarkov\launcher\tarkovaddons_log.txt
E:\steam\steamapps\common\Escape from Tarkov\launcher\tarkovaddons_launcher_log.txt
```

最后一次失败日志时间：`2026-12-29 16:58`；修复版成功日志时间：`2026-12-29 17:59–18:05`。重新启动游戏会覆盖/截断日志，复现前请先备份。

## 文件与哈希

| 文件 | SHA-256 |
|---|---|
| `launcher/bin/TarkovOfflineLabLauncher.exe` | `18DAA4BF27869DBFFEBFCF4FDB39E5E219C2F4E95D68539C0C04D3265C9ECAE8` |
| `launcher/payload/TarkovAddons.dll` | `852B27846E321715AE541B0EF31B034BFEEEAB3B87D2DDD2E0F83478EE1ADDCC` |
| `launcher/payload/TarkovLauncherBypass.dll` | `37DBDC48B7042912EB2E4D4D8CB67807A9E872BDCD9AE426E107B988F36F0A49` |
| `launcher/payload/vk_swiftshader.dll` | `A4CE519D6331884A8008A58B2F785A72BC9D8250654F701618BCAEAE8B3C16CD` |

## 备份

备份目录只保留运行时文件和启动器，不包含源码、PDB、MAP、日志或构建中间产物。索引见：

[备份索引](<D:\桌面\塔科夫魔法开发\备份\备份索引.md>)

当前状态：

- `20261229-1641_不可用_49629启动崩溃` — 当前启动器 + payload + `1.4.0.1.49629` 配置；实机启动阶段崩溃，已标为不可用。
- `20261229-1602_不可用_自动寻址失败` — 改动前基线。

## 最近修改技术方案与链路（2026-12-29）

### 启动器界面技术链路

- 入口：`launcher/OfflineLauncher.cs` 的 `KingForm.BuildUi()` 创建 `ArtworkPanel`；`ArtworkPanel.OnPaint()` 依次绘制渐变背景、人物图、`DrawMarquee()`、`DrawIntro()`。
- 跑马灯：`TickerMessages` 五句作者文案，`string.Join("   ·   ", ...) + "   ·   "` 形成循环文本；`_tickerFormat` 打开 `MeasureTrailingSpaces`，`_tickerWidth` 取含尾部空格的实测宽度。`AdvanceTicker()` 按 `TickerSpeed` 推进并模 `_tickerWidth`；`DrawMarquee()` 先把起始 x 左移到可覆盖裁剪窗的上一份副本，再按周期绘制，因此 offset 归零时画面连续、不出现空白跳帧。
- 介绍文本：`IntroLeadParagraphs` 两行开场白 + `IntroFeatureText` 以 `|` 分隔的七段正文；`IntroRichTokens()` 逐字/逐词切分，问号保留显示，其余标点在显示前转为空格。`ArtworkPanel.BuildIntroLayout()` 扫描人物位图每行带 alpha≥160 的最右像素，得到 `minLeft` 和 `maxRight`；开场白用 `Math.Max(minLeft, maxRight - width)` 右对齐；正文按段测量，放不下时跳过过窄行继续向下寻找可用行，段内不拆行并右对齐。开场白使用 `Microsoft YaHei UI` 14.25pt 粗体；正文 11.75pt 常规体，使用 `StringFormat.GenericTypographic`。`DrawIntro()` 只有 line.Lead 两级颜色，已无标黄。
- 圆角与人物透明溢出：`CreateWindowRegion()` 先用 `AddRoundedRectangle(..., OuterCornerRadius=26)` 构造圆角基础区域；`AddOverflowOutline()` 用 `InsideRoundedRect()` 判断一个像素是否已被圆角基础区域覆盖，只把未被覆盖且 alpha≥160 的人物像素追加为 1px 条带，因此圆角不会切掉左下角人物贴图。
- 启动时 NVIDIA Smooth Motion 兼容：`Program.Main()` 在创建窗口前调用 `NvidiaSmoothMotion.DisableForEft()`。该方法通过 `nvapi64.dll` 的 `nvapi_QueryInterface` 取 DRS 委托，创建会话、加载设置、按名称查找 `Escape From Tarkov` 配置，将 `SmoothMotion-Enable`（`0xB0D384C0`）写为 0 并保存；只改 EFT profile，不改全局或其他游戏。启动器构建：`launcher/build.ps1` 调用 .NET Framework `csc.exe` 并嵌入 `app.manifest`、`assets/app.ico`、`assets/zlyq_isnet.png`；部署后运行 `--self-test`。

### 局内菜单技术链路

- `gui/menu/menu.cpp` 的主窗口设置 `SetNextWindowBgAlpha(0)`、`WindowBorderSize=0` 并移除整窗投影；顶栏使用独立 22px 圆角盒，和内容大框共用 `column_w = 窗口宽 - 18×2 - 84 - 16`，右侧五个导航盒从 `窗口右缘 - 18 - 84` 开始，因此竖栏完全位于顶栏/内容框之外并留 16px 透明间距。
- 品牌图标：`ensure_brand_icon_texture()` 把 RCDATA 1403 的 PNG 经 `stbi` 解为 RGBA，再调用 `dxhook::create_texture_rgba()` 生成 D3D11 SRV 或 D3D12 SRV。`dl->AddImage(..., ImGui::GetColorU32(ImVec4(1,1,1,1)))` 让图标乘上菜单的 `ImGuiStyleVar_Alpha`，与窗口同帧淡入淡出。
- 中文搜索：`gui/dxhook/dxhook.cpp` 在菜单显示时恢复默认 IME 上下文，并在 `WM_IME_COMPOSITION` 的 `GCS_RESULTSTR` 上用 `ImmGetCompositionStringW` 提取提交串，经 `ImGuiIO::AddInputCharacterUTF16` 送入输入队列。
- 构建链路：修改 `ta_source/TarkovAddons` 后以 `cmake --build ... --target TarkovAddons --clean-first --parallel 8`（MSVC vcvars64）生成 `build/out/prod/with_aimbot/TarkovAddons.dll`，复制 DLL/PDB/MAP 到 `launcher/payload`；启动器另行用 `build.ps1` 构建。当前产物见下节哈希。

## 刷物资排查与修复方案（待实施）

这里的“刷物资”指 **Item Spawner 的创建物品**（包括放进背包/装备和丢到脚下）；当前状态是**方案已定、尚未修改代码**。

### 调用链

1. 菜单点击 `create_item_impl()`（`module/impl/ItemModule.cpp`）。函数在第一行检查 `game_state::is_in_raid`，局外/仓库点击会直接返回，不写任何日志。
2. 队列在游戏线程 `ItemModule::gameworld_update()` 消费，首先打印 `item spawn: request id=... mode=... slot=...`；若 `game_state::item_factory` 为空，打印 `No Item Factory` 并清掉队列。
3. ItemFactory 由 `GameWorld.InitLevel` 的 hook 发布（`module/common_hooks.h` 安装，`module/impl/ItemModule.h` 的 `hk_init_level` 接收 `item_factory` 参数），成功时打印 `item factory captured @0x... (InitLevel #N)`；参数表是 `(this, item_factory, config, bool load_bundles_and_create_pools, resources, progress, cancellationToken)`。
4. 有 Factory 后，先走 `ItemFactory.GetPresetItem(templateId)`（1 参数）；失败时回退 `ItemFactory.CreateItem("", templateId, null)`（3 参数）。预设通过 `_itemNamedPresets` / `_itemPresets` 字段访问。
5. 放进装备：`InventoryController._inventoryController` → `get_Inventory()` → `Inventory.Equipment` → `GetSlot(slot_index)` → `get_ContainedItem()` → `CompoundItem.Grids` → `Grid.FindFreeSpace(item)` → `Grid.PlaceItem(item, space)`。丢到世界：`ThrowItem` / `ObjectsFactory`，依赖 bundle 和 asset pool；日志和现有诊断会分别报告 `GetPresetItem`、`CreateItem`、`Grid.FindFreeSpace`、`Grid.PlaceItem` 或 `ThrowItem` 段。

### 证据与当前判断

- 最新日志没有出现一条 `item spawn: request`，最近的 `gc-stats` 均为 `in_raid=0`：如果测试是在主菜单/藏身处/仓库点击，代码会按设计直接返回，这还不是偏移问题。
- 1.4.0.1.49629 的一次 18:02 会话出现过 `item factory captured`，说明 `InitLevel` 6 参数 hook 在该构建上至少工作过一次；近期会话没有该行，但可能只是尚未进入开启 InitLevel 的世界。
- 物品创建和放置主链大量使用 IL2CPP 的按名称/参数个数解析（`get_field`、`get_method`、`resolve_method`），并没有写死物品方法 RVA。真正需要改的可能不是兼容 profile 的 RVA，而是 `InitLevel` 的参数个数/顺序、某方法重载或字段名在新构建中的变化。

### 排查与修复步骤（按分支推进）

1. **确认请求段**：复制 `tarkovaddons_log.txt` 后进入离线战局，用一个小物品（如绷带或小弹药）分别测“放进装备”和“丢到脚下”。可临时使用已有环境变量 `TA_TEST_SPAWN_ITEM=<template_id>` 绕过 UI 自动排队。若仍没有 `item spawn: request`，先排查 `is_in_raid` 状态和按钮→队列链路，不改其它偏移。
2. **确认 Factory 段**：进战局后看是否出现 `item factory captured`。若没有，枚举 `GameWorld.InitLevel` 的当前重载及参数个数/顺序，再决定修改 `hook_method_deferred(..., "InitLevel", 6, ...)` 的 arity 和 `init_level_sig`。不能只把 6 盲改成 7。
3. **确认创建段**：若 Factory 有但创建返回空，枚举 `ItemFactory.GetPresetItem` / `CreateItem` 的当前参数表和字段名，更新调用签名或 fallback；日志中的 `GetPresetItem returned null` / `factory returned no item` 是分支信号。
4. **确认放置段**：物品创建成功后失败，逐项检查 `Equipment.GetSlot`、`Grids`、`Grid.FindFreeSpace`、`Grid.PlaceItem` 的解析结果与兼容性 hook 参数；若只有“丢到脚下”失败，转查 `ThrowItem`、bundle 和 `ObjectsFactory.Pools.InitAndFillPools` 链。
5. **不会先做的事**：不改兼容 profile 中与物品无关的启动 RVA，不猜 `gravity/velocity/GameWorld` 字段偏移，不直接把 `InitLevel` 改成 7。每修一段先在日志里确认对应的 `item spawn:` / `item factory captured` 标记，再做下一段。

当前结论：刷物资问题**未验证为偏移错误**；下一步应先做战局内 `TA_TEST_SPAWN_ITEM` 或 UI 点击诊断，按日志分支后再修改方法签名或调用链。

## 相关文档

- [当前进度与交接文档](docs/2026-12-29_当前进度与交接文档.md)
- [1.4.0.49629 启动崩溃修复记录](docs/49629启动崩溃修复记录.md)
- [局外启动器交接文档](docs/局外启动器交接文档.md)
- [符号索引](docs/SYMBOL_MAP.md)
- [stage1 行为注记](docs/stage1_behavior_notes.md)
