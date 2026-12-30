# Payload

本目录存放编译启动器时所需的运行时输入文件，`launcher/build.ps1` 会从 `launcher/payload/` 读取它们并压缩内嵌到启动器 EXE 中。

## 必需文件

- `TarkovAddons.dll`：游戏内主插件（stage2）
- `TarkovLauncherBypass.dll`：前置反射注入模块（stage1）
- `TarkovAddons.srdi.bin`、`TarkovLauncherBypass.srdi.bin`：上述两份 DLL 对应的 sRDI 反射壳
  - 若 DLL 的修改时间晚于对应的 `.srdi.bin`，构建脚本会报错，需先重新生成反射壳。
- `ta/`：运行时目录，包含：
  - `launcher.cfg`：链路配置，`stage1` / `stage2` 分别指向上述两个 DLL
  - `compatibility/profiles/<游戏版本>/manifest.json`：IL2CPP 兼容清单（当前默认 `1.4.0.1.49629`）
  - `maps/` 地图数据与 `configs/` 默认配置

## 加载方式与可选文件

- 启动器默认采用**仅内存模式**：将 `*.srdi.bin` 与 `ta/` 下非日志/非调试文件打包嵌入 EXE，运行时解压到命名共享内存并反射映射，不依赖 `vk_swiftshader.dll` 代理链，也不向游戏目录释放 DLL。
- `*.pdb`、`*.map`、`*.log`、`*.md` 仅供调试或说明使用，打包时会自动跳过。
- 本目录下的二进制文件（`*.dll`、`*.srdi.bin` 等）已被根目录 `.gitignore` 忽略，不会提交到 Git 仓库；仅文本配置、地图与本文档纳入版本管理。
