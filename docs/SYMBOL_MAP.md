# 模块-符号索引

数据源: symbols/demangled_by_obj.txt (28705 行, 格式 obj|RVA|demangled)

## 大对象排名 (用户符号数)
| .obj | syms | 内容 |
|---|---|---|
| dllmain.cpp | 3556 | 入口+引导序列 |
| EspModule.cpp | 2749 | 透视(骨骼/物品/任务) |
| dxhook.cpp | 1327 | D3D11/DXGI hook + 渲染 |
| HideoutModule.cpp | 1509 | 藏身处 |
| ItemModule.cpp | 1091 | 物品系统 |
| WorldModule.cpp | 1092 | 世界观察 |
| AimbotModule.cpp | 888 | 自瞄+弹道 |
| ConfigModule.cpp | 826 | 配置系统 |
| QuestModule.cpp | 723 | 任务 |
| PlayerModule.cpp | 694 | 玩家 |

## 命名空间/类 (195)
aimbot / aimbot_bones / ballistics / ballistics_game / skeleton_vis /
esp_bones / esp_text / optics::lens / grenade_probe / eft_api / il2utils /
unity / scan / common_hooks / final_ending_map / asset_bundles /
material_catalogue / cutscene_api / main_thread / module_paths / game_state /
logger / globals / LockedDoorsModule / BotControlModule / LootTeleportModule ...

## 关键 RVA
- AimbotModule::gameworld_update::lambda1    0x18007a430
- il2utils::get_method<> (热点单例)          0x180061960
- scan::find_pattern                         0x1803a4780
- scan::find_pattern_xref                    0x1803a4900
- common_hooks::hk_tarkov_application_update 0x1801a44c0
- common_hooks::hk_game_world_do_world_tick  0x1801a3930

## 还原管线
map Publics by Value -> dbghelp UnDecorateSymbolName -> STL/CRT 过滤 ->
symbols/per_source/ (97 文件, 20040 用户符号) -> 头文件生成
