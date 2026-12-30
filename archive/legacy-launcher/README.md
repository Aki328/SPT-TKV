# 旧版仅运行需要文件启动器源码

这是 `仅运行需要文件\TarkovOfflineLabLauncher.exe` 对应的旧版磁盘 payload 启动器源码。已修复 `GamePaths.FindBsgLauncher()` 自动寻址，不再硬编码本机 `E:\steam\...` 路径。

自动探测顺序：`TA_GAME_ROOT` 环境变量、运行中的 BsgLauncher、GameAssembly/卸载注册表项、Steam `libraryfolders.vdf` 中的全部库、所有固定磁盘的常见安装目录、启动器同目录。

构建（需要管理员权限，以写入旧版目录）：

```powershell
powershell -ExecutionPolicy Bypass -File .\build.ps1 -OldDir "D:\桌面\塔科夫魔法开发\12_30界面与功能完善版\仅运行需要文件"
```
