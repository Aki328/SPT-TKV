// TarkovLauncherBypass.dll - stage1 完整还原骨架
// 还原自: .rdata 全字符串(lb_strings_ascii.txt) + 导入表(ntdll/shlwapi/kernel32)
// 无符号表( stripped ), 行为按字符串+导入精确重建
//
// 执行序(字符串顺序):
//   1. "TarkovLauncherBypass.dll attached"              注入 BsgLauncher.exe
//   2. "Setting up CreateProcessInternalW hook..."      拦截游戏进程创建
//   3. "Worker thread init starting..."                 后台线程
//   4. "BE patch RVAs from manifest %s"                 读 ta/compatibility/.../manifest.json
//   5. 挂起态补丁: WriteProcessMemory -> ResumeThread
//   6. "Patching HWID Check" -> "HWID Resolution Patched" | "HWID Function Patch Failed - game continues unpatched"
//   7. "Patched BattlEye.BEClient.Init -> return 0"     BE 三个目标全补:
//        load_be_client / be_client_start / be_client_init
//      缺失时: "No GameAssembly BE targets patched ... game runs with BattlEye intact"
//   8. "Patched be_service_check (return true)"
//      未加载时: "UnityPlayer not loaded at entry - be_service_check skipped"
//   9. spoofer=true: "Spoofer Enabled" / false: "s - HWID spoofing disabled"
//  10. "Stage2 injection complete"                      载入 TarkovAddons.dll
//  11. "No game launched this run ... launcher stays open" / "Timeout waiting for game launch after ..."
//
// 模块隐藏(Module Hiding Failed / Unlinking LDR Entry / Stripping Headers):
//   PEB->Ldr InLoadOrderLinks/InMemoryOrderLinks/InInitializationOrderLinks 三链摘除
//   PE 头擦除(防内存特征扫描)
//
// 反调试: NtQueryInformationProcess(ProcessDebugPort/Flags) 旁路
// 日志: tarkovaddons_launcher_log.txt
// JSON 解析: 自带 minijson (parse_error/type_err/null literal/number literal 字符串组)
// 引擎: Zydis(指令解码, trampoline 重定位: SHORT_JUMP_IN_TRAMPOLINE /
//   UNSUPPORTED_INSTRUCTION_IN_TRAMPOLINE / WIDENOP / UNCOND_BR / STRINGOP)

#include "be_patch.h"
#include "hwid_patch.h"

// hwid.bin 格式: "hwid.bin holds <记录数>" ; hwid_check @ 0x<rva>
// manifest 缺失路径: "hwid_check declares no RVA/pattern pair in the manifest - check left alone"
//                    "hwid_check is not in the compatibility manifest - in-game HWID check left alone"
//                    "no compatibility manifest found under <deploy>/ta/compatibility/profiles"
//                    "no compatibility profile is loaded, so the running <game> ..."
