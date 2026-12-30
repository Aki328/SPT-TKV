# king 局外启动器

这是一个独立的 WinForms 单 EXE 启动器。运行依赖以 Deflate 压缩进 EXE，启动后只在内存中展开并通过命名共享内存提供给 stage1/stage2；不向游戏目录生成或释放 `TarkovAddons.dll`、`TarkovLauncherBypass.dll`、`vk_swiftshader.dll` 或 `ta` 文件。启动时需要管理员权限。

## 运行行为

- 默认寻找 `E:\steam\steamapps\common\Escape from Tarkov\launcher\BsgLauncher.exe`。
- 可通过 `TA_GAME_ROOT` 覆盖游戏根目录、`launcher` 目录或 `BsgLauncher.exe` 路径。
- 从 `payload/` 收集两个反射加载壳和 `ta\` 数据，由 `build.ps1` 压缩成 `payload.bin` 并作为托管资源嵌入 EXE；当前为 29 个运行时条目。
- 启动后解压到私有内存并复制到 `Local\KingEftPayloadV1` 命名共享内存；不会生成依赖目录或临时 DLL。
- 只用 `CreateRemoteThread` 注入反射壳。stage1 从共享内存读取兼容清单与 stage2 壳，用户启动 `BsgLauncher.exe` 后再注入游戏进程；不依赖 `vk_swiftshader.dll` 代理链，也不写 `active-session.txt`。
- 监视 `BsgLauncher.exe`、`EscapeFromTarkov.exe` 和 `EscapeFromTarkov_BE.exe`；游戏退出后关闭共享区并释放本进程占用的内存。若存在旧版文件挂载标记，仍会先执行一次旧文件恢复。
- 运行时仅使用内存共享区；配置文件修改保存在会话内存中，重新启动后会回到内嵌的 `legit_sel` 默认配置。退出游戏后不会留下运行时依赖。
- 启动时仅修改 EFT 配置中的 NVIDIA Smooth Motion 设置，不修改全局配置。

## 仅内存模式限制

- 依赖 DLL 由反射加载器手动映射，Windows 不会替它们登记模块 TLS。两个原生 DLL 改为静态 CRT；第一方线程局部状态改用 FLS，Tracy 与 stb 的线程局部路径关闭。
- 游戏内 `chams` 依赖把 Unity 资产包写成磁盘文件后由 `AssetBundle.LoadFromFileAsync` 加载；仅内存版本会关闭 chams，避免产生资产包文件。
- 小地图配置、SVG/JSON 和兼容清单从共享内存读取；`tile_cache` 写盘关闭，SVG 底图与雷达仍可用。
- 价格缓存的网络刷新写盘关闭，`crash_probe`、调试探针和默认运行日志不写文件。`KING_MEMORY_DEBUG_LOG`、`KING_STAGE1_TRACE`、`KING_STAGE2_TRACE` 只在手动设置时用于隔离测试，正常启动不设置。

## 当前界面

- 技术栈：WinForms，入口窗口为 `LoginForm`，主窗口为 `KingForm`。
- 登录页不要求账号密码，点击“进入启动器”即可进入主界面。
- 登录页使用圆角卡片、阴影、半透明深青背景和 900ms ease-out 过渡；登录页淡出、缩放 `1 → 0.96`、上移 20px，主界面淡入、缩放 `1.04 → 1`、下移 20px 后回位。
- 音频在点击“进入启动器”后才播放，每次进程最多播放一次；MP3 以 `login_music.mp3` 资源嵌入 EXE，运行时仅生成临时播放副本，播放结束或退出时删除。
- 主界面右侧面板左上角的“返回主界面”会返回登录/进入界面；再次点击“进入启动器”可回到主界面，挂载线程不会重复启动。
- “以后启动不播放音频”设置写入 `%LOCALAPPDATA%\king-launcher\preferences.ini`，再次启动仍然有效，再次点击可恢复播放。
- 左右人物间距已略微拉开。介绍文案保留人物轮廓作为左侧锚点，使用较大行距和 `Microsoft YaHei UI`；开场白和正文已更新为确认版 PVE 文案，开场白与正文统一右对齐；正文按 `|` 分段，段内不拆行，只在段与段之间换行；长句优先放入可用宽度更大的行，过窄行自动留空。
- 窗口标题为 `king`，图标使用 `assets/app.ico`；窗口为无边框异形区域，支持从面板、标题和人物区域拖动。

## 介绍文案

开场白：

- 被 Boss 折磨得气得差点去见尼基塔浮木了吗？
- 我看你骨骼惊奇，这里有个魔法赠与你

正文：

> King 是给 PVE 版准备的作弊启动器 | 经过磨练的人，屏幕上能看见更多常人看不见的东西 | 物资、撤离点、玩家和 Boss 一眼看穿 | 任务、等级、装备和藏身处一键安排 | 无敌、无限弹药、无后坐力随时待命 | 别人进图是求生，你进图是体验当 Boss | 别人压枪靠手，你压枪靠设置

正文按 `|` 分段，段内不截断，只在段与段之间换行并右对齐；长句优先排到人物轮廓更靠左、可用宽度更大的行，过窄行会自动留空；`？` 正常显示，其余标点仍按原规则转为空格。

## 动画与音频开关

- `KING_DISABLE_ANIMATIONS=1`：关闭进入/返回动画，直接切换。
- Windows `SPI_GETCLIENTAREAANIMATION` 关闭时也会直接切换。
- 音频是否播放由主界面的“以后启动不播放音频”按钮控制。

## 构建

在 launcher 目录执行：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1
Copy-Item .\bin\TarkovOfflineLabLauncher.exe .\bin\TarkovOfflineLabLauncher.new.exe -Force
```

构建脚本会嵌入：

- `app.manifest`
- `assets/zlyq_isnet.png`
- `assets/right_meme.png`
- `assets/app.ico`
- `login_music.mp3`
- 压缩后的 `payload.bin`（`TarkovLauncherBypass.srdi.bin`、`TarkovAddons.srdi.bin` 及 `ta\` 运行时数据）

`payload\*.srdi.bin` 必须比对应的 DLL 新，否则 `build.ps1` 会直接报错。DLL 改动后需要重新生成 sRDI 壳，再构建启动器；两个原生 DLL 以静态 CRT 构建，sRDI 壳带当前线程的 TLS 索引/原始数据初始化，并关闭了导入混淆延时。

## 自检

```powershell
.\bin\TarkovOfflineLabLauncher.exe --self-test
```

自检同时验证旧版备份/恢复逻辑、内嵌压缩包解压、两个反射壳条目和共享内存头，不启动 BsgLauncher。最近一次结果：`EXIT=0`。

## 主要文件

- `OfflineLauncher.cs`：全部 WinForms、动画、挂载和音频逻辑。
- `MemoryPayload.cs`：内嵌 payload 解压、命名共享内存搭建和远程壳注入。
- `build.ps1`：x64 构建脚本和资源嵌入配置。
- `app.manifest`：管理员权限清单。
- `payload/`：构建输入；其中两个 `*.srdi.bin` 和 `ta\` 数据会被压缩进 EXE，运行时不会从该目录挂载。
- `OfflineLauncher.tarkov-humor.diff`：旧版塔科夫幽默文案差异（历史文件）。

## 恢复

本轮修改前的源码和 EXE 备份：

```text
OfflineLauncher.cs.before-tarkov-copy-20261229
bin\TarkovOfflineLabLauncher.new.exe.before-tarkov-copy-20261229
```

恢复命令：

```powershell
Copy-Item .\OfflineLauncher.cs.before-tarkov-copy-20261229 .\OfflineLauncher.cs -Force
Copy-Item .\bin\TarkovOfflineLabLauncher.new.exe.before-tarkov-copy-20261229 .\bin\TarkovOfflineLabLauncher.new.exe -Force
```
