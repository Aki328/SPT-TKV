# Stage1 (TarkovLauncherBypass.dll) 行为注记 - 无符号, 字符串/导入还原

## 补丁目标(manifest 驱动)
- load_be_client / be_client_start / be_client_init  → GameAssembly.dll RVA+pattern
- BattlEye.BEClient.Init → 强制 return 0
- be_service_check → 强制 return true (仅 UnityPlayer 已加载时)
- hwid_check @ 0x<rva> → HWID 校验旁路 (状态存 hwid.bin)

## Hook 层
- CreateProcessInternalW (kernel32) - 挂起态拦截 EscapeFromTarkov.exe
- SuspendThread/ResumeThread + WriteProcessMemory 预注入
- NtQueryInformationProcess - 反调试

## 隐匿
- Unlinking LDR Entry (PEB 三链)
- Stripping Headers (内存 PE 头擦除)
- Module Hiding Failed - 失败诊断

## 内嵌组件
- Zydis (x86/x64 解码, trampoline 重定位)
- minijson (manifest.json 解析)
- xcrypt_cbc/cfb/ctr/ecb/ofb (VIA Padlock 指令名表 - 仅 CPU 特征检测, 非加密实现)

## 日志
tarkovaddons_launcher_log.txt
