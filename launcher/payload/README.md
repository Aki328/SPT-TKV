# Payload

这个目录存放 king 启动器需要挂载的运行时文件：

- `TarkovAddons.dll`
- `TarkovLauncherBypass.dll`
- `vk_swiftshader.dll`
- `ta\` 下的运行时配置、兼容性清单、地图与配置

启动器会自动跳过 `*.pdb`、`*.map`、`*.log`、`*.md`，这些文件只用于调试。

启动器只负责挂载与恢复，不启动 BsgLauncher，也不使用远程线程注入。请保持 `ta\launcher.cfg` 中的 stage1/stage2 指向这两份 DLL。
