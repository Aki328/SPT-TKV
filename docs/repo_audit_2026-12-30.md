# 仓库卫生与源码完整性核查（2026-12-30）

## 1. 源码完整性结论

- **`ta_source/`（游戏内 C++ 源码）：完整可用。**
  - 正式构建入口 `ta_source/CMakeLists.txt` 与子项目 `TarkovAddons`、`TarkovLauncherBypass`、`TarkovLauncherEntrypoint/vk_swiftshader` 的 CMake/vcxproj 引用源文件零缺失。
  - 第三方库齐全：共享库位于 `ta_source/external/`（safetyhook、Zydis、nlohmann/json），项目私有库位于 `ta_source/TarkovAddons/external/`（imgui、tracy、nanosvg、stb）。
  - 使用 MSVC + CMake + Ninja 实测 `ta_source` 配置与生成成功。
  - 个别未被构建清单引用的探针文件（如 `module/grenade_throw_probe.h`）含相对路径失效引用，不影响正式目标编译。
- **启动器 `launcher/`（C#）：可编译。**
  - 已实测 `launcher/build.ps1` 编译生成 `TarkovOfflineLabLauncher.exe` 通过。
  - 构建期外部依赖：登录音乐（可选，环境变量 `TA_LOGIN_MUSIC` 或默认图片目录文件）与 `legacy_payload.zip`（可选）。原脚本将两者写死为强制依赖，已改为缺省告警并跳过嵌入；未嵌入音乐时登录音乐功能不可用，未嵌入 `legacy_payload.zip` 时调用旧版 payload 模式会抛出异常。
- **根目录旧骨架（已归档）：不可独立构建。**
  - 原根 `CMakeLists.txt` 引用不存在的 `ta_source/TarkovAddons/{core,hooks,render,maps,ui}` 目录及错误的 external 布局，属早期逆向骨架残留，已移至 `archive/stage1-skeleton/`。
  - 原 `launcher_bypass/` 为残缺骨架，完整源码在 `ta_source/TarkovLauncherBypass/`；骨架已归档至 `archive/stage1-skeleton/`。

## 2. 目录与清理记录

- 消除外层同名嵌套 `SPT-TKV/SPT-TKV/`，项目文件直接位于仓库根。
- 运行时目录 `payload/` 归位到 `launcher/payload/`（`launcher/build.ps1` 读取此处）。
- 删除运行时日志 `tarkovaddons_log.txt` 与空目录 `work/`。
- 原始压缩包 `SPT-TKV.zip`、`payload.rar` 移出工作区另行备份（避免与已解压文件重复），未直接删除。
- 中文目录 `仅运行需要文件_源码/`（旧版启动器重复源码）迁入 `archive/legacy-launcher/`。
- `README.md` 目录结构与实际对齐，并去除本仓库顶层说明中的本机个人绝对路径依赖描述（历史交接文档原貌保留于 `docs/` 与归档目录）。

## 3. 标准 Git 规划

- 仓库根新增 `.gitignore`（排除 `build/`、`bin/`、`obj/`、IDE 缓存、日志/转储及 `launcher/payload/` 下二进制，同时保留配置/地图文本）。
- 更新 `.gitattributes`（统一行尾、二进制标记）与根级 `.editorconfig`。
- `ta_source/` 下原有的子级 `.gitignore` / `.editorconfig` 予以保留，作为子项目局部规则。
- 外部的 `reverse-skill` 技能仓库（独立 Git 仓库）与 `tools` 工具链安装目录保持独立，不纳入本仓库。
