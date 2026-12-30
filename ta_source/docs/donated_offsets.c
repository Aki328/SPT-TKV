New Offsets 14/12/2026


Code:

    1.3.5.49322
    #pragma once
    #include <cstddef>
    #include <cstdint>
     
     
     
     
    namespace eftt::offsets {
     
    // === GOM ===
     
    inline constexpr std::uint64_t GameObjectManager   = unityPlayerBase + 0x2053CB0
     
    // === GameWorld ===
    inline constexpr std::size_t   GameWorld_ObservedPlayersCorpses     = 0x40; // [OK] EFT.GameWorld.ObservedPlayersCorpses
    inline constexpr std::size_t   GameWorld_LocationId                 = 0xE8; // [OK] EFT.GameWorld.<LocationId>k__BackingField
    inline constexpr std::size_t   GameWorld_SharedBallistics           = 0x190; // [OK] EFT.GameWorld._sharedBallisticsCalculator
    inline constexpr std::size_t   GameWorld_LootList                   = 0x1B0; // [OK] EFT.GameWorld.LootList
    inline constexpr std::size_t   GameWorld_AllAlivePlayersList        = 0x1C8; // [OK] EFT.GameWorld.AllAlivePlayersList
    inline constexpr std::size_t   GameWorld_RegisteredPlayers          = 0x1D0; // [OK] EFT.GameWorld.RegisteredPlayers
    inline constexpr std::size_t   GameWorld_LootItems                  = 0x1D8; // [OK] EFT.GameWorld.LootItems
    inline constexpr std::size_t   GameWorld_QuestItemsList             = 0x1E0; // [OK] EFT.GameWorld.QuestItemsList
    inline constexpr std::size_t   GameWorld_AllObservedPlayersByRaid   = 0x218; // [OK] EFT.GameWorld.allObservedPlayersByRaidID
    inline constexpr std::size_t   GameWorld_MainPlayer                 = 0x230; // [OK] EFT.GameWorld.MainPlayer
    inline constexpr std::size_t   GameWorld_Grenades                   = 0x2B8; // [OK] EFT.GameWorld.Grenades
    inline constexpr std::size_t   GameWorld_BtrController              = 0x28; // [OK] EFT.GameWorld.<BtrController>k__BackingField
    inline constexpr std::size_t   GameWorld_ExfiltrationController     = 0x68; // [OK] EFT.GameWorld.<ExfiltrationController>k__BackingField
    inline constexpr std::uint64_t GameWorld_GetObserved_Rva            = 0x24FD920ULL; // [OK] EFT.GameWorld::GetObservedPlayerByRaidID
     
    // === BTR ===
    inline constexpr std::size_t   BtrController_SpawnBTR               = 0x40; // [OK] EFT.Vehicle.BtrController._spawnBTR
    inline constexpr std::size_t   BtrController_BtrVehicle             = 0x48; // [OK] EFT.Vehicle.BtrController.<BtrVehicle>k__BackingField
    inline constexpr std::size_t   BtrController_BtrView                = 0x50; // [OK] EFT.Vehicle.BtrController.<BtrView>k__BackingField
    inline constexpr std::size_t   BtrController_MapPathsConfiguration  = 0x60; // [OK] EFT.Vehicle.BtrController.MapPathsConfiguration
    inline constexpr std::size_t   BTRView_PhysicsRoot                  = 0x70; // [OK] EFT.Vehicle.BTRView.PhysicsRoot
    inline constexpr std::size_t   BTRView_CurrentSpeed                 = 0x80; // [OK] EFT.Vehicle.BTRView.<CurrentSpeed>k__BackingField
    inline constexpr std::size_t   BTRView_MoveSpeed                    = 0x84; // [OK] EFT.Vehicle.BTRView.<MoveSpeed>k__BackingField
    inline constexpr std::size_t   BTRView_BtrState                     = 0x9C; // [OK] EFT.Vehicle.BTRView._btrState
    inline constexpr std::size_t   BTRView_RouteState                   = 0xB0; // [OK] EFT.Vehicle.BTRView.RouteState
    inline constexpr std::size_t   BTRView_PreviousPosition             = 0xB4; // [OK] EFT.Vehicle.BTRView._previousPosition
    inline constexpr std::size_t   BTRView_CachedTransform              = 0xD8; // [OK] EFT.Vehicle.BTRView._cachedTransform
    inline constexpr std::size_t   BTRView_TimeToEndPause               = 0xE0; // [OK] EFT.Vehicle.BTRView._timeToEndPause
    inline constexpr std::size_t   BTRView_ViewVisible                  = 0xF1; // [OK] EFT.Vehicle.BTRView._viewVisible
    inline constexpr std::size_t   BTRVehicle_BodyViewRoot              = 0x1C0; // [OK] EFT.Vehicle.BTRVehicle.bodyViewRoot
     
    // === Exfiltration ===
    inline constexpr std::size_t   ExfilCtrl_ExfiltrationPoints         = 0x20; // [OK] CommonAssets.Scripts.Game.ExfiltrationController.<ExfiltrationPoints>k__BackingField
    inline constexpr std::size_t   ExfilPoint_Status                    = 0x58; // [OK] EFT.Interactive.ExfiltrationPoint._status
    inline constexpr std::size_t   ExfilPoint_StartTime                 = 0x70; // [OK] EFT.Interactive.ExfiltrationPoint.ExfiltrationStartTime
    inline constexpr std::size_t   ExfilPoint_Root                      = 0x88; // [OK] EFT.Interactive.ExfiltrationPoint._root
    inline constexpr std::size_t   ExfilPoint_Settings                  = 0x98; // [OK] EFT.Interactive.ExfiltrationPoint.Settings
    inline constexpr std::size_t   ExfilPoint_Requirements              = 0xA0; // [OK] EFT.Interactive.ExfiltrationPoint.Requirements
    inline constexpr std::size_t   ExitSettings_Id                      = 0x10; // [OK] EFT.Interactive.ExitTriggerSettings.Id
    inline constexpr std::size_t   ExitSettings_Name                    = 0x18; // [OK] EFT.Interactive.ExitTriggerSettings.Name
    inline constexpr std::size_t   ExitSettings_ExfiltrationType        = 0x20; // [OK] EFT.Interactive.ExitTriggerSettings.ExfiltrationType
    inline constexpr std::size_t   ExitSettings_ExfiltrationTime        = 0x24; // [OK] EFT.Interactive.ExitTriggerSettings.ExfiltrationTime
    inline constexpr std::size_t   ExfilReq_Requirement                 = 0x10; // [OK] EFT.Interactive.ExfiltrationRequirement.Requirement
    inline constexpr std::size_t   ExfilReq_Count                       = 0x20; // [OK] EFT.Interactive.ExfiltrationRequirement.Count
     
    // === Grenades ===
    inline constexpr std::size_t   Throwable_Live                       = 0x4C; // [OK] Throwable._live
    inline constexpr std::size_t   Throwable_IsDestroyed                = 0x4D; // [OK] Throwable._isDestroyed
    inline constexpr std::size_t   Throwable_TimePass                   = 0x58; // [OK] Throwable._timePass
    inline constexpr std::size_t   Grenade_WeaponSource                 = 0x98; // [OK] EFT.Grenade.<WeaponSource>k__BackingField
    inline constexpr std::size_t   Grenade_NeedExplodeByContact         = 0xB0; // [OK] EFT.Grenade._needExplodeByContact
    inline constexpr std::size_t   Grenade_TimeSpent                    = 0xB8; // [OK] EFT.Grenade._timeSpent
    inline constexpr std::size_t   SmokeGrenade_EmitTime                = 0xF8; // [OK] SmokeGrenade._emitTime
     
    // === Player ===
    inline constexpr std::size_t   Player_CharacterController           = 0x40; // [OK] EFT.Player._characterController
    inline constexpr std::size_t   Player_MovementContext               = 0x60; // [OK] EFT.Player.<MovementContext>k__BackingField
    inline constexpr std::size_t   Player_RibcageScaleCurrent           = 0x150; // [OK] EFT.Player.RibcageScaleCurrent
    inline constexpr std::size_t   Player_PlayerBody                    = 0x1A0; // [OK] EFT.Player._playerBody
    inline constexpr std::size_t   Player_IsDeadAlready                 = 0x390; // [OK] EFT.Player._isDeadAlready
    inline constexpr std::size_t   Player_ProceduralWeaponAnimation     = 0x3C0; // [OK] EFT.Player.<ProceduralWeaponAnimation>k__BackingField
    inline constexpr std::size_t   Player_GameWorld                     = 0x778; // [OK] EFT.Player.<GameWorld>k__BackingField
    inline constexpr std::size_t   Player_Destroyed                     = 0x7A8; // [OK] EFT.Player.Destroyed
    inline constexpr std::size_t   Player_RaidId                        = 0xA88; // [OK] EFT.Player.<RaidId>k__BackingField
    inline constexpr std::size_t   Player_PlayerId                      = 0xAA8; // [OK] EFT.Player.<PlayerId>k__BackingField
    inline constexpr std::size_t   Player_Profile                       = 0xAB0; // [OK] EFT.Player.<Profile>k__BackingField
    inline constexpr std::size_t   Player_AIData                        = 0xAF0; // [OK] EFT.Player.<AIData>k__BackingField
    inline constexpr std::size_t   Player_HealthController              = 0xB10; // [OK] EFT.Player._healthController
    inline constexpr std::size_t   Player_HandsController               = 0xB30; // [OK] EFT.Player._handsController
    inline constexpr std::size_t   Player_PlayerBones                   = 0xC50; // [OK] EFT.Player.<PlayerBones>k__BackingField
    inline constexpr std::size_t   Player_IsYourPlayer                  = 0xCA1; // [OK] EFT.Player.<IsYourPlayer>k__BackingField
     
    // === MovementContext ===
    inline constexpr std::size_t   MovementContext_PlayerTransform      = 0x10; // [OK] EFT.MovementContext._playerTransform
    inline constexpr std::size_t   MovementContext_Rotation             = 0xC0; // [OK] EFT.MovementContext._rotation
    inline constexpr std::size_t   MovementContext_PrevSecPos           = 0x164; // [OK] EFT.MovementContext._prevSecPos
    inline constexpr std::size_t   SimpleCharCtrl_Velocity              = 0xF0; // [OK] SimpleCharacterController._velocity
    inline constexpr std::size_t   ImpostorCharCtrl_Velocity            = 0x44; // [OK] ImpostorCharacterController._velocity
     
    // === Profile ===
    inline constexpr std::size_t   Profile_Id                           = 0x10; // [OK] EFT.Profile.Id
    inline constexpr std::size_t   Profile_Info                         = 0x48; // [OK] EFT.Profile.Info
    inline constexpr std::size_t   Profile_Inventory                    = 0x70; // [OK] EFT.Profile.Inventory
    inline constexpr std::size_t   Profile_TaskConditionCounters        = 0x90; // [OK] EFT.Profile.TaskConditionCounters
    inline constexpr std::size_t   Profile_QuestsData                   = 0x98; // [OK] EFT.Profile.QuestsData
    inline constexpr std::size_t   Inventory_QuestRaidItems             = 0x28; // [OK] EFT.InventoryLogic.Inventory.QuestRaidItems
    inline constexpr std::size_t   Inventory_QuestStashItems            = 0x30; // [OK] EFT.InventoryLogic.Inventory.QuestStashItems
    inline constexpr std::size_t   ProfileInfo_Nickname                 = 0x10; // [OK] EFT.ProfileInfo.Nickname
    inline constexpr std::size_t   ProfileInfo_Side                     = 0x50; // [OK] EFT.ProfileInfo.<Side>k__BackingField
    inline constexpr std::size_t   ProfileInfo_GroupId                  = 0x58; // [OK] EFT.ProfileInfo.GroupId
    inline constexpr std::size_t   ProfileInfo_TeamId                   = 0x60; // [OK] EFT.ProfileInfo.TeamId
    inline constexpr std::size_t   ProfileInfo_Settings                 = 0x90; // [OK] EFT.ProfileInfo.<Settings>k__BackingField
    inline constexpr std::size_t   ProfileSettings_Role                 = 0x10; // [OK] EFT.ProfileSettings.Role
    inline constexpr std::size_t   ProfileSettings_BotDifficulty        = 0x14; // [OK] EFT.ProfileSettings.BotDifficulty
    inline constexpr std::size_t   AIData_IsAI                          = 0x108; // [OK] AIData.<IsAI>k__BackingField
     
    // === Quests ===
    inline constexpr std::size_t   QuestStatusData_Id                   = 0x10; // [OK] EFT.Quests.QuestStatusData.Id
    inline constexpr std::size_t   QuestStatusData_Status               = 0x1C; // [OK] EFT.Quests.QuestStatusData.Status
    inline constexpr std::size_t   QuestStatusData_CompletedConditions  = 0x28; // [OK] EFT.Quests.QuestStatusData.CompletedConditions
    inline constexpr std::size_t   QuestStatusData_Template             = 0x38; // [OK] EFT.Quests.QuestStatusData.Template
    inline constexpr std::size_t   QuestStatusData_Quest                = 0x40; // [OK] EFT.Quests.QuestStatusData.Quest
    inline constexpr std::size_t   Quest_CompletedConditions            = 0x48; // [OK] EFT.Quests.Conditional`1.<CompletedConditions>k__BackingField
    inline constexpr std::size_t   Quest_Status                         = 0x50; // [OK] EFT.Quests.Conditional`1.<QuestStatus>k__BackingField
    inline constexpr std::size_t   Quest_Template                       = 0x70; // [OK] EFT.Quests.Quest._template
    inline constexpr std::size_t   CompletedCondCol_BackendData         = 0x10; // [OK] EFT.Quests.CompletedConditionsCollection._backendData
    inline constexpr std::size_t   CompletedCondCol_LocalChanges        = 0x18; // [OK] EFT.Quests.CompletedConditionsCollection._localChanges
    inline constexpr std::size_t   QuestTemplate_LocationId             = 0x18; // [OK] EFT.Quests.QuestTemplate.<LocationId>k__BackingField
    inline constexpr std::size_t   QuestTemplate_Conditions             = 0x68; // [OK] EFT.Quests.QuestTemplate.<Conditions>k__BackingField
    inline constexpr std::size_t   BindableList_List                    = 0x58; // [OK] Diz.Binding.BindableList`1.List
    inline constexpr std::size_t   Condition_Id                         = 0x10; // [OK] EFT.Quests.Condition.<id>k__BackingField
    inline constexpr std::size_t   Condition_Value                      = 0x28; // [OK] EFT.Quests.Condition.<value>k__BackingField
    inline constexpr std::size_t   Condition_ChildConditions            = 0x68; // [OK] EFT.Quests.Condition.ChildConditions
    inline constexpr std::size_t   ConditionMultipleTargets_Target      = 0xE0; // [OK] EFT.Quests.ConditionMultipleTargets.target
    inline constexpr std::size_t   ConditionLocation_Target             = 0xE0; // [OK] EFT.Quests.ConditionLocation.target
    inline constexpr std::size_t   ConditionOneTarget_Target            = 0xE0; // [OK] EFT.Quests.ConditionOneTarget.target
    inline constexpr std::size_t   TaskConditionCounter_Id              = 0x18; // [OK] EFT.Quests.TaskConditionCounter.Id
    inline constexpr std::size_t   TaskConditionCounter_Value           = 0x40; // [OK] EFT.Quests.TaskConditionCounter._value
    inline constexpr std::size_t   ConditionCounterCreator_Template     = 0xE0; // [OK] EFT.Quests.ConditionCounterCreator._templateConditions
    inline constexpr std::size_t   ConditionCounterTemplate_Conditions  = 0x10; // [OK] ConditionCounterTemplate.Conditions
    inline constexpr std::size_t   ConditionCounterCreator_Conditions   = 0xE8; // [OK] EFT.Quests.ConditionCounterCreator.<Conditions>k__BackingField
     
    // === Location ===
    inline constexpr std::size_t   TarkovApplication_RaidSettings       = 0xD8; // [OK] EFT.TarkovApplication._raidSettings
    inline constexpr std::size_t   RaidSettings_LocationId              = 0x30; // [OK] EFT.RaidSettings.LocationId
    inline constexpr std::size_t   RaidSettings_SelectedLocation        = 0xA8; // [OK] EFT.RaidSettings._selectedLocation
    inline constexpr std::size_t   RaidSettings_LocationSettings        = 0xB0; // [OK] EFT.RaidSettings._locationSettings
    inline constexpr std::size_t   LocationSettings_Locations           = 0x10; // [OK] JsonType.LocationSettings.locations
    inline constexpr std::size_t   Location_MongoId                     = 0x20; // [OK] Location._Id
    inline constexpr std::size_t   Location_Id                          = 0x28; // [OK] Location.Id
    inline constexpr std::size_t   Location_HighLevelId                 = 0x68; // [OK] Location.HighLevelLocationId
     
    // === Item ===
    inline constexpr std::size_t   ItemHandsController_HandsHierarchy   = 0x68; // [OK] ItemHandsController._handsHierarchy
    inline constexpr std::size_t   ItemHandsController_Item             = 0x70; // [OK] ItemHandsController._item
    inline constexpr std::size_t   TransformLinks_Self                  = 0x28; // [OK] TransformLinks.Self
    inline constexpr std::size_t   Item_StackObjectsCount               = 0x24; // [OK] EFT.InventoryLogic.Item.StackObjectsCount
    inline constexpr std::size_t   Item_Template                        = 0x60; // [OK] EFT.InventoryLogic.Item.<Template>k__BackingField
    inline constexpr std::size_t   ItemTemplate_Name                    = 0x10; // [OK] EFT.InventoryLogic.ItemTemplate.Name
    inline constexpr std::size_t   ItemTemplate_ShortName               = 0x18; // [OK] EFT.InventoryLogic.ItemTemplate.ShortName
    inline constexpr std::size_t   ItemTemplate_QuestItem               = 0x34; // [OK] EFT.InventoryLogic.ItemTemplate.QuestItem
    inline constexpr std::size_t   ItemTemplate_BackgroundColor         = 0x38; // [OK] EFT.InventoryLogic.ItemTemplate.BackgroundColor
    inline constexpr std::size_t   ItemTemplate_Width                   = 0x3C; // [OK] EFT.InventoryLogic.ItemTemplate.Width
    inline constexpr std::size_t   ItemTemplate_Height                  = 0x40; // [OK] EFT.InventoryLogic.ItemTemplate.Height
    inline constexpr std::size_t   ItemTemplate_CreditsPrice            = 0x60; // [OK] EFT.InventoryLogic.ItemTemplate.CreditsPrice
    inline constexpr std::size_t   ItemTemplate_Rarity                  = 0x80; // [OK] EFT.InventoryLogic.ItemTemplate.Rarity
    inline constexpr std::size_t   ItemTemplate_Id                      = 0xE0; // [OK] EFT.InventoryLogic.ItemTemplate.<_id>k__BackingField
    inline constexpr std::size_t   ItemTemplate_InternalName            = 0xF8; // [OK] EFT.InventoryLogic.ItemTemplate.<_name>k__BackingField
     
    // === Handbook ===
    inline constexpr std::uint64_t HandbookDataLoader_Apply_Rva         = 0x9BF620ULL; // [OK] HandbookDataLoader::Apply
    inline constexpr std::uint64_t ItemUiContext_GetInstance_Rva        = 0x15A6220ULL; // [OK] EFT.UI.ItemUiContext::get_Instance
    inline constexpr std::uint64_t ItemUiContext_GetHandbook_Rva        = 0x15A6670ULL; // [OK] EFT.UI.ItemUiContext::get_Handbook
    inline constexpr std::size_t   HandbookInfo_Items                   = 0x18; // [OK] EFT.HandBook.HandbookInfo`1.<Items>k__BackingField
    inline constexpr std::size_t   Handbook_Items                       = 0x48; // [OK] EFT.HandBook.Handbook.Items
    inline constexpr std::size_t   HandbookData_Id                      = 0x10; // [OK] EFT.HandBook.BaseHandbookData.Id
    inline constexpr std::size_t   HandbookData_Price                   = 0x20; // [OK] EFT.HandBook.BaseHandbookData.Price
    inline constexpr std::size_t   HandbookData_Name                    = 0x40; // [OK] EFT.HandBook.HandbookData.Name
    inline constexpr std::size_t   ItemUiContext_RagFair                = 0x2F0; // [OK] EFT.UI.ItemUiContext._ragfair
    inline constexpr std::size_t   RagFair_Handbook                     = 0x2D0; // [DIFF] EFT.UI.Ragfair.RagFair._handbook
     
    // === Loot ===
    inline constexpr std::size_t   DictionaryListHydra_Access           = 0x10; // [OK] DictionaryListHydra`2._access
    inline constexpr std::size_t   DictionaryListHydra_Iteration        = 0x18; // [OK] DictionaryListHydra`2._iteration
    inline constexpr std::size_t   LootItem_ItemOwner                   = 0x68; // [OK] EFT.Interactive.LootItem.ItemOwner
    inline constexpr std::size_t   LootItem_Name                        = 0x78; // [OK] EFT.Interactive.LootItem.Name
    inline constexpr std::size_t   LootItem_TemplateId                  = 0x90; // [OK] EFT.Interactive.LootItem.TemplateId
    inline constexpr std::size_t   LootItem_ValidProfiles               = 0xA0; // [OK] EFT.Interactive.LootItem.ValidProfiles
    inline constexpr std::size_t   LootItem_Item                        = 0x100; // [OK] EFT.Interactive.LootItem._item
    inline constexpr std::size_t   LootItem_StartPosition               = 0x11C; // [OK] EFT.Interactive.LootItem._startPosition
    inline constexpr std::size_t   Corpse_Side                          = 0x158; // [OK] EFT.Interactive.Corpse.<Side>k__BackingField
    inline constexpr std::size_t   Corpse_PlayerProfileID               = 0x198; // [OK] EFT.Interactive.Corpse.PlayerProfileID
    inline constexpr std::size_t   LootableContainer_ItemOwner          = 0x198; // [OK] EFT.Interactive.LootableContainer.ItemOwner
    inline constexpr std::size_t   LootableContainer_Template           = 0x1A0; // [OK] EFT.Interactive.LootableContainer.Template
    inline constexpr std::size_t   LootableContainer_ClosedPosition     = 0x1A8; // [OK] EFT.Interactive.LootableContainer.ClosedPosition
    inline constexpr std::size_t   ItemController_RootItem              = 0xD0; // [OK] EFT.InventoryLogic.ItemController.<RootItem>k__BackingField
    inline constexpr std::size_t   CompoundItem_Grids                   = 0x78; // [OK] EFT.InventoryLogic.CompoundItem.Grids
    inline constexpr std::size_t   CompoundItem_Slots                   = 0x80; // [OK] EFT.InventoryLogic.CompoundItem.Slots
    inline constexpr std::size_t   Grid_ItemCollection                  = 0x48; // [OK] EFT.InventoryLogic.Grid.<ItemCollection>k__BackingField
    inline constexpr std::size_t   GridItemCollection_ItemsList         = 0x18; // [OK] EFT.InventoryLogic.GridItemCollection.ItemsList
    inline constexpr std::size_t   Slot_ContainedItem                   = 0x48; // [OK] EFT.InventoryLogic.Slot.<ContainedItem>k__BackingField
    inline constexpr std::size_t   Slot_ID                              = 0x58; // [OK] EFT.InventoryLogic.Slot.<ID>k__BackingField
     
    // === ObservedPlayer ===
    inline constexpr std::size_t   ObservedPlayerView_RaidId            = 0x20; // [OK] EFT.NextObservedPlayer.ObservedPlayerView.<RaidId>k__BackingField
    inline constexpr std::size_t   ObservedPlayerView_Controller        = 0x28; // [OK] EFT.NextObservedPlayer.ObservedPlayerView.<ObservedPlayerController>k__BackingField
    inline constexpr std::size_t   ObservedPlayerView_Voice             = 0x40; // [OK] EFT.NextObservedPlayer.ObservedPlayerView.<Voice>k__BackingField
    inline constexpr std::size_t   ObservedPlayerView_Id                = 0x90; // [OK] EFT.NextObservedPlayer.ObservedPlayerView.<Id>k__BackingField
    inline constexpr std::size_t   ObservedPlayerView_GroupId           = 0x98; // [OK] EFT.NextObservedPlayer.ObservedPlayerView.<GroupId>k__BackingField
    inline constexpr std::size_t   ObservedPlayerView_TeamId            = 0xA0; // [OK] EFT.NextObservedPlayer.ObservedPlayerView.<TeamId>k__BackingField
    inline constexpr std::size_t   ObservedPlayerView_SimplifiedSkel    = 0xB0; // [OK] EFT.NextObservedPlayer.ObservedPlayerView.<UsedSimplifiedSkeleton>k__BackingField
    inline constexpr std::size_t   ObservedPlayerView_Side              = 0xB4; // [OK] EFT.NextObservedPlayer.ObservedPlayerView.<Side>k__BackingField
    inline constexpr std::size_t   ObservedPlayerView_IsAI              = 0xC0; // [OK] EFT.NextObservedPlayer.ObservedPlayerView.<IsAI>k__BackingField
    inline constexpr std::size_t   ObservedPlayerView_ProfileId         = 0xC8; // [OK] EFT.NextObservedPlayer.ObservedPlayerView.<ProfileId>k__BackingField
    inline constexpr std::size_t   ObservedPlayerView_NickName          = 0xD8; // [OK] EFT.NextObservedPlayer.ObservedPlayerView.<NickName>k__BackingField
    inline constexpr std::size_t   ObservedPlayerView_AccountId         = 0xE0; // [OK] EFT.NextObservedPlayer.ObservedPlayerView.<AccountId>k__BackingField
    inline constexpr std::size_t   ObservedPlayerView_PlayerBones       = 0xF0; // [OK] EFT.NextObservedPlayer.ObservedPlayerView.<PlayerBones>k__BackingField
    inline constexpr std::size_t   ObservedPlayerView_PlayerBody        = 0xF8; // [OK] EFT.NextObservedPlayer.ObservedPlayerView.<PlayerBody>k__BackingField
    inline constexpr std::size_t   ObservedCtrl_Model                   = 0x20; // [OK] EFT.NextObservedPlayer.ObservedPlayerController.<Model>k__BackingField
    inline constexpr std::size_t   ObservedCtrl_InfoContainer           = 0xE8; // [OK] EFT.NextObservedPlayer.ObservedPlayerController.<InfoContainer>k__BackingField
    inline constexpr std::size_t   ObservedCtrl_MovementController      = 0xF0; // [OK] EFT.NextObservedPlayer.ObservedPlayerController.<MovementController>k__BackingField
    inline constexpr std::size_t   ObservedCtrl_HealthController        = 0x100; // [OK] EFT.NextObservedPlayer.ObservedPlayerController.<HealthController>k__BackingField
    inline constexpr std::size_t   ObservedCtrl_AudioController         = 0x110; // [OK] EFT.NextObservedPlayer.ObservedPlayerController.<AudioController>k__BackingField
    inline constexpr std::size_t   ObservedCtrl_HandsController         = 0x140; // [OK] EFT.NextObservedPlayer.ObservedPlayerController.<HandsController>k__BackingField
    inline constexpr std::size_t   ObservedCtrl_BodyPosition            = 0x28; // [OK] ObservedPlayerController.<Model> + Movement + BodyPosition
    inline constexpr std::size_t   ObservedCtrl_HeadRotation            = 0x34; // [OK] ObservedPlayerController.<Model> + Movement + HeadRotation
    inline constexpr std::size_t   ObservedCtrl_Velocity                = 0x48; // [OK] ObservedPlayerController.<Model> + Movement + Velocity
    inline constexpr std::size_t   ObservedCtrl_PlayerState             = 0x64; // [OK] ObservedPlayerController.<Model> + Movement + State
    inline constexpr std::size_t   ObservedMovementCtrl_StateContext    = 0xB0; // [OK] EFT.NextObservedPlayer.ObservedPlayerMovementController.<ObservedPlayerStateContext>k__BackingField
    inline constexpr std::size_t   ObservedStateContext_Velocity        = 0xF8; // [OK] EFT.NextObservedPlayer.ObservedPlayerStateContext._velocity
     
    // === Health ===
    inline constexpr std::size_t   ObservedHealth_HealthStatus          = 0x10; // [OK] ObservedPlayerHealthController.HealthStatus
    inline constexpr std::size_t   ObservedHealth_IsAlive               = 0x14; // [OK] ObservedPlayerHealthController.<IsAlive>k__BackingField
    inline constexpr std::size_t   ObservedHealth_SpectatorValues       = 0x70; // [OK] ObservedPlayerHealthController._spectatorHealthValues
    inline constexpr std::size_t   BaseHealth_BodyState                 = 0xA8; // [OK] EFT.HealthSystem.BaseHealthController`1._bodyState
    inline constexpr std::size_t   BodyPartState_HealthValue            = 0x18; // [OK] BodyPartState.Health
    inline constexpr std::size_t   HealthValue_Current                  = 0x10; // [OK] HealthValue.Value + ValueStruct.Current
    inline constexpr std::size_t   HealthValue_Maximum                  = 0x14; // [OK] HealthValue.Value + ValueStruct.Maximum
     
    // === Ballistics ===
    inline constexpr std::size_t   FirearmCtrl_BallisticsCalculator     = 0x120; // [OK] FirearmController.BallisticsCalculator
    inline constexpr std::size_t   BallisticsCalculator_Shots           = 0x28; // [OK] EFT.Ballistics.BallisticsCalculator.Shots
    inline constexpr std::size_t   Shot_BulletState                     = 0x10; // [OK] EFT.Ballistics.Shot.<BulletState>k__BackingField
    inline constexpr std::size_t   Shot_Damage                          = 0x5C; // [OK] EFT.Ballistics.Shot.Damage
    inline constexpr std::size_t   Shot_PenetrationPower                = 0x60; // [OK] EFT.Ballistics.Shot.PenetrationPower
    inline constexpr std::size_t   Shot_BlockedBy                       = 0x80; // [OK] EFT.Ballistics.Shot.BlockedBy
    inline constexpr std::size_t   Shot_DeflectedBy                     = 0xA8; // [OK] EFT.Ballistics.Shot.DeflectedBy
    inline constexpr std::size_t   Shot_TimeSinceShot                   = 0xF0; // [OK] EFT.Ballistics.Shot.TimeSinceShot
    inline constexpr std::size_t   Shot_StartPosition                   = 0xF4; // [OK] EFT.Ballistics.Shot.StartPosition
    inline constexpr std::size_t   Shot_CurrentPosition                 = 0x118; // [OK] EFT.Ballistics.Shot._currentPosition
    inline constexpr std::size_t   Shot_HittedBallisticCollider         = 0x138; // [OK] EFT.Ballistics.Shot.HittedBallisticCollider
    inline constexpr std::size_t   Shot_HitPoint                        = 0x150; // [OK] Shot._hit + RaycastHit.m_Point
    inline constexpr std::size_t   Shot_HitNormal                       = 0x15C; // [OK] Shot._hit + RaycastHit.m_Normal
    inline constexpr std::size_t   Shot_HitDistance                     = 0x16C; // [OK] Shot._hit + RaycastHit.m_Distance
    inline constexpr std::size_t   Shot_Player                          = 0x190; // [OK] EFT.Ballistics.Shot.Player
    inline constexpr std::size_t   Shot_PlayerRaidId                    = 0x198; // [OK] EFT.Ballistics.Shot.PlayerRaidId
    inline constexpr std::size_t   Shot_FireIndex                       = 0x1A8; // [OK] EFT.Ballistics.Shot.FireIndex
    inline constexpr std::size_t   Shot_ShotProcessed                   = 0x1D0; // [OK] EFT.Ballistics.Shot.ShotProcessed
    inline constexpr std::size_t   BallisticCollider_MaterialType       = 0x34; // [OK] EFT.Ballistics.BallisticCollider._typeOfMaterial
    inline constexpr std::size_t   BodyPartCollider_BodyPartType        = 0x74; // [OK] BodyPartCollider.BodyPartType
    inline constexpr std::size_t   BodyPartCollider_PlayerBridge        = 0x88; // [OK] BodyPartCollider.playerBridge
     
    // === ObservedPlayer ===
    inline constexpr std::size_t   ObservedAudio_Fraction               = 0x178; // [OK] EFT.NextObservedPlayer.ObservedPlayerAudioController._fraction
    inline constexpr std::size_t   ObservedHands_Item                   = 0x58; // [OK] EFT.NextObservedPlayer.ObservedPlayerHandsController._item
    inline constexpr std::size_t   ObservedHands_WeaponPrefab           = 0x68; // [OK] EFT.NextObservedPlayer.ObservedPlayerHandsController._weaponPrefab
    inline constexpr std::size_t   ObservedHands_UnderbarrelPrefab      = 0x88; // [OK] EFT.NextObservedPlayer.ObservedPlayerHandsController._underbarrelWeaponPrefab
     
    // === PlayerBones ===
    inline constexpr std::size_t   PlayerBones_WeaponRootThird          = 0x40; // [OK] PlayerBones.Weapon_Root_Third
    inline constexpr std::size_t   PlayerBones_Neck                     = 0x50; // [OK] PlayerBones.Neck
    inline constexpr std::size_t   PlayerBones_Upperarms                = 0xA0; // [OK] PlayerBones.Upperarms
    inline constexpr std::size_t   PlayerBones_Forearms                 = 0xA8; // [OK] PlayerBones.Forearms
    inline constexpr std::size_t   PlayerBones_LeftPalm                 = 0xB0; // [OK] PlayerBones.LeftPalm
    inline constexpr std::size_t   PlayerBones_RightPalm                = 0xB8; // [OK] PlayerBones.RightPalm
    inline constexpr std::size_t   PlayerBones_Spine1                   = 0x250; // [OK] PlayerBones.Spine1
    inline constexpr std::size_t   PlayerBones_Ribcage                  = 0x148; // [OK] PlayerBones.Ribcage
    inline constexpr std::size_t   PlayerBones_Head                     = 0x150; // [OK] PlayerBones.Head
    inline constexpr std::size_t   PlayerBones_LeftShoulder             = 0x158; // [OK] PlayerBones.LeftShoulder
    inline constexpr std::size_t   PlayerBones_RightShoulder            = 0x160; // [OK] PlayerBones.RightShoulder
    inline constexpr std::size_t   PlayerBones_LeftThigh2               = 0x168; // [OK] PlayerBones.LeftThigh2
    inline constexpr std::size_t   PlayerBones_RightThigh2              = 0x170; // [OK] PlayerBones.RightThigh2
    inline constexpr std::size_t   PlayerBones_BodyTransform            = 0x178; // [OK] PlayerBones.BodyTransform
    inline constexpr std::size_t   PlayerBones_Pelvis                   = 0x188; // [OK] PlayerBones.Pelvis
    inline constexpr std::size_t   PlayerBones_LeftThigh1               = 0x190; // [OK] PlayerBones.LeftThigh1
    inline constexpr std::size_t   PlayerBones_RightThigh1              = 0x198; // [OK] PlayerBones.RightThigh1
    inline constexpr std::size_t   PlayerBones_Spine3                   = 0x1A0; // [OK] PlayerBones.Spine3
     
    // === PlayerBody ===
    inline constexpr std::size_t   BifacialTransform_Original           = 0x10; // [OK] EFT.BifacialTransform.Original
    inline constexpr std::size_t   PlayerBody_MeshTransform             = 0x20; // [OK] EFT.PlayerBody._meshTransform
    inline constexpr std::size_t   PlayerBody_SkeletonRootJoint         = 0x40; // [OK] EFT.PlayerBody.SkeletonRootJoint
    inline constexpr std::size_t   PlayerBody_CurrentHeadKey            = 0x50; // [OK] EFT.PlayerBody.<CurrentHeadKey>k__BackingField
    inline constexpr std::size_t   PlayerBody_Side                      = 0x68; // [OK] EFT.PlayerBody._side
    inline constexpr std::size_t   PlayerBody_BodySkins                 = 0x70; // [OK] EFT.PlayerBody.BodySkins
    inline constexpr std::size_t   ResourceKey_Path                     = 0x10; // [OK] EFT.ResourceKey.path
    inline constexpr std::size_t   PlayerBody_BodyRenderers             = 0x80; // [OK] EFT.PlayerBody._bodyRenderers
    inline constexpr std::size_t   PlayerBody_BloodRendererBuffer       = 0x88; // [OK] EFT.PlayerBody._bloodRendererBuffer
    inline constexpr std::size_t   PlayerBody_HoodedDress               = 0x90; // [OK] EFT.PlayerBody._hoodedDress
    inline constexpr std::size_t   PlayerBody_SlotViews                 = 0xB8; // [OK] EFT.PlayerBody.SlotViews
    inline constexpr std::size_t   SlotView_Dresses                     = 0x40; // [OK] SlotView.Dresses
    inline constexpr std::size_t   SlotView_Renderers                   = 0x88; // [OK] SlotView._renderers
    inline constexpr std::size_t   Dress_Renderers                      = 0x38; // [OK] EFT.Visual.Dress.Renderers
    inline constexpr std::size_t   LoddedSkin_Lods                      = 0x20; // [OK] EFT.Visual.LoddedSkin._lods
    inline constexpr std::size_t   Skin_SkinnedMeshRenderer             = 0x28; // [OK] Diz.Skinning.Skin._skinnedMeshRenderer
    inline constexpr std::size_t   TorsoSkin_Skin                       = 0x28; // [OK] EFT.Visual.TorsoSkin._skin
    inline constexpr std::size_t   Skeleton_Bones                       = 0x20; // [OK] Diz.Skinning.Skeleton.Bones
    inline constexpr std::size_t   Skeleton_Keys                        = 0x28; // [OK] Diz.Skinning.Skeleton._keys
    inline constexpr std::size_t   Skeleton_Values                      = 0x30; // [OK] Diz.Skinning.Skeleton._values
     
    // === WeaponPrefab ===
    inline constexpr std::size_t   ItemHands_ControllerObject           = 0x60; // [OK] ItemHandsController._controllerObject
    inline constexpr std::size_t   FirearmCtrl_WeaponPrefab             = 0xE8; // [OK] FirearmController._weaponPrefab
    inline constexpr std::size_t   FirearmCtrl_CCV                      = 0x150; // [OK] FirearmController.CCV
    inline constexpr std::size_t   CCV_GameObject                       = 0x20; // [OK] ContainerCollectionView.GameObject
    inline constexpr std::size_t   AssetPoolObject_Renderers            = 0x38; // [OK] EFT.AssetsManager.AssetPoolObject.Renderers
    inline constexpr std::size_t   WeaponPrefab_WeaponObject            = 0x90; // [OK] WeaponPrefab._weaponObject
    inline constexpr std::size_t   WeaponPrefab_ObjectInstance          = 0x138; // [OK] WeaponPrefab._objectInstance
    inline constexpr std::size_t   WeaponPrefab_Hierarchy               = 0x1E8; // [OK] WeaponPrefab.Hierarchy
    inline constexpr std::size_t   WeaponPrefab_ObjectInstRenderers     = 0x218; // [OK] WeaponPrefab._objectInstanceRenderers
    inline constexpr std::size_t   TransformLinks_Transforms            = 0x20; // [OK] TransformLinks.Transforms
     
    // === Camera ===
    inline constexpr std::uint64_t CameraManager_GetInstance_Rva        = 0x12B74E0ULL; // [OK] EFT.CameraControl.CameraManager::get_Instance
    inline constexpr std::uint64_t CameraManager_GetExist_Rva           = 0x12B75D0ULL; // [OK] EFT.CameraControl.CameraManager::get_Exist
     
    // === VisualMods ===
    inline constexpr std::uint64_t TODSkyProvider_GetInstance_Rva       = 0x721330ULL; // [OK] TODSkyProvider::get_Instance
     
    // === Camera ===
    inline constexpr std::size_t   CameraManagerMono_Camera             = 0x38; // [OK] EFT.CameraControl.CameraManagerMono.<Camera>k__BackingField
    inline constexpr std::size_t   CameraManagerMono_Player             = 0x108; // [OK] EFT.CameraControl.CameraManagerMono._player
    inline constexpr std::size_t   CameraManagerMono_OpticManager       = 0x120; // [OK] EFT.CameraControl.CameraManagerMono._opticCameraManager
    inline constexpr std::size_t   CameraManagerRs_Camera               = 0xE0; // [OK] EFT.CameraControl.CameraManagerRs.<Camera>k__BackingField
    inline constexpr std::size_t   CameraManagerRs_Player               = 0x98; // [OK] EFT.CameraControl.CameraManagerRs._player
    inline constexpr std::size_t   CameraManagerRs_OpticManager         = 0x80; // [OK] EFT.CameraControl.CameraManagerRs._opticCameraManager
    inline constexpr std::size_t   OpticCameraManager_Camera            = 0x68; // [OK] EFT.CameraControl.OpticCameraManager.<Camera>k__BackingField
    inline constexpr std::size_t   OpticCameraManager_CurrentSight      = 0x70; // [OK] EFT.CameraControl.OpticCameraManager.<CurrentOpticSight>k__BackingField
    inline constexpr std::size_t   OpticCameraManagerRs_Camera          = 0x90; // [OK] EFT.CameraControl.OpticCameraManagerRs.<Camera>k__BackingField
    inline constexpr std::size_t   OpticCameraManagerRs_CurrentSight    = 0x98; // [OK] EFT.CameraControl.OpticCameraManagerRs.<CurrentOpticSight>k__BackingField
    inline constexpr std::size_t   OpticSight_LensRenderer              = 0x48; // [OK] EFT.CameraControl.OpticSight.LensRenderer
    inline constexpr std::size_t   OpticSight_DecorLensRenderer         = 0x50; // [OK] EFT.CameraControl.OpticSight.DecorLensRenderer
    inline constexpr std::size_t   OpticSight_ScopeTransform            = 0x58; // [OK] EFT.CameraControl.OpticSight.ScopeTransform
    inline constexpr std::size_t   OpticSight_Renderer                  = 0x88; // [OK] EFT.CameraControl.OpticSight.<Renderer>k__BackingField
    inline constexpr std::size_t   OpticSight_Mesh                      = 0x90; // [OK] EFT.CameraControl.OpticSight.<Mesh>k__BackingField
    inline constexpr std::size_t   OpticSight_Material                  = 0x98; // [OK] EFT.CameraControl.OpticSight.<Material>k__BackingField
     
    // === WeaponMods ===
    inline constexpr std::size_t   PWA_Mask                             = 0x50; // [OK] EFT.Animations.ProceduralWeaponAnimation.Mask
    inline constexpr std::size_t   PWA_Breath                           = 0x58; // [OK] EFT.Animations.ProceduralWeaponAnimation.Breath
    inline constexpr std::size_t   PWA_Walk                             = 0x60; // [OK] EFT.Animations.ProceduralWeaponAnimation.Walk
    inline constexpr std::size_t   PWA_MotionReact                      = 0x68; // [OK] EFT.Animations.ProceduralWeaponAnimation.MotionReact
    inline constexpr std::size_t   PWA_ForceReact                       = 0x70; // [OK] EFT.Animations.ProceduralWeaponAnimation.ForceReact
    inline constexpr std::size_t   PWA_Shootingg                        = 0x78; // [OK] EFT.Animations.ProceduralWeaponAnimation.Shootingg
    inline constexpr std::size_t   PWA_HandShakeEffector                = 0x90; // [OK] EFT.Animations.ProceduralWeaponAnimation.HandShakeEffector
    inline constexpr std::size_t   PWA_AimSwayMax                       = 0x2D8; // [OK] EFT.Animations.ProceduralWeaponAnimation.AimSwayMax
    inline constexpr std::size_t   PWA_AimSwayMin                       = 0x2E4; // [OK] EFT.Animations.ProceduralWeaponAnimation.AimSwayMin
    inline constexpr std::size_t   PWA_AimSwayStrength                  = 0x2FC; // [OK] EFT.Animations.ProceduralWeaponAnimation._aimSwayStrength
    inline constexpr std::size_t   PWA_AimingDisplacementStr            = 0x414; // [OK] EFT.Animations.ProceduralWeaponAnimation.AimingDisplacementStr
    inline constexpr std::size_t   PWA_SwayStrength                     = 0x420; // [OK] EFT.Animations.ProceduralWeaponAnimation._swayStrength
    inline constexpr std::size_t   PWA_DisplacementStr                  = 0x424; // [OK] EFT.Animations.ProceduralWeaponAnimation._displacementStr
    inline constexpr std::size_t   PWA_CurrentOpticSight                = 0x4D0; // [OK] EFT.Animations.ProceduralWeaponAnimation.<CurrentOpticSight>k__BackingField
    inline constexpr std::size_t   PWA_ScreenOpticSight                 = 0x4D8; // [OK] EFT.Animations.ProceduralWeaponAnimation.<ScreenOpticSight>k__BackingField
    inline constexpr std::size_t   PWA_ShotNeedsFovAdjustments          = 0x4E1; // [OK] EFT.Animations.ProceduralWeaponAnimation.<ShotNeedsFovAdjustments>k__BackingField
    inline constexpr std::size_t   PWA_ShotDirection                    = 0x230; // [OK] EFT.Animations.ProceduralWeaponAnimation._shotDirection
     
    // === Firearm ===
    inline constexpr std::size_t   FirearmCtrl_WeaponLn                 = 0x110; // [OK] FirearmController.WeaponLn
    inline constexpr std::size_t   FirearmCtrl_Fireport                 = 0x160; // [OK] FirearmController.Fireport
    inline constexpr std::size_t   FirearmCtrl_Fireports                = 0x168; // [OK] FirearmController.MultiBarrelsFireports
    inline constexpr std::size_t   FirearmCtrl_CurrentFireportIndex     = 0x174; // [OK] FirearmController.CurrentChamberIndex
    inline constexpr std::size_t   Weapon_FireMode                      = 0xA0; // [OK] EFT.InventoryLogic.Weapon.FireMode
    inline constexpr std::size_t   Weapon_Chambers                      = 0xB0; // [OK] EFT.InventoryLogic.Weapon.<Chambers>k__BackingField
    inline constexpr std::size_t   Weapon_MagSlotCache                  = 0xD8; // [OK] EFT.InventoryLogic.Weapon._magSlotCache
    inline constexpr std::size_t   FireModeComponent_FireMode           = 0x28; // [OK] EFT.InventoryLogic.FireModeComponent.FireMode
    inline constexpr std::size_t   Magazine_Cartridges                  = 0xA8; // [OK] EFT.InventoryLogic.Magazine.<Cartridges>k__BackingField
    inline constexpr std::size_t   StackSlot_MaxCount                   = 0x10; // [OK] EFT.InventoryLogic.StackSlot.MaxCount
    inline constexpr std::size_t   StackSlot_Items                      = 0x18; // [OK] EFT.InventoryLogic.StackSlot._items
    inline constexpr std::size_t   AmmoTemplate_InitialSpeed            = 0x1A4; // [OK] EFT.InventoryLogic.AmmoTemplate.InitialSpeed
    inline constexpr std::size_t   AmmoTemplate_BallisticCoeficient     = 0x1B8; // [OK] EFT.InventoryLogic.AmmoTemplate.BallisticCoeficient
    inline constexpr std::size_t   AmmoTemplate_BulletMassGram          = 0x25C; // [OK] EFT.InventoryLogic.AmmoTemplate.BulletMassGram
    inline constexpr std::size_t   AmmoTemplate_BulletDiameterMm        = 0x260; // [OK] EFT.InventoryLogic.AmmoTemplate.BulletDiameterMilimeters
     
    // === VisualMods ===
    inline constexpr std::size_t   CameraManagerRs_IsAiming             = 0x20; // [OK] EFT.CameraControl.CameraManagerRs._isAiming
    inline constexpr std::size_t   CameraManagerRs_EffectController     = 0x28; // [OK] EFT.CameraControl.CameraManagerRs._effectController
    inline constexpr std::size_t   CameraManagerRs_ActualSettings       = 0x38; // [OK] EFT.CameraControl.CameraManagerRs._actualSettings
    inline constexpr std::size_t   CameraManagerRs_Fov                  = 0x48; // [OK] EFT.CameraControl.CameraManagerRs._fov
    inline constexpr std::size_t   CameraManagerRs_FovCoroutine         = 0x60; // [OK] EFT.CameraControl.CameraManagerRs._fovCoroutine
    inline constexpr std::size_t   EmptyEffectCtrl_VisorEffectCtrl      = 0x30; // [OK] EFT.CameraControl.EmptyEffectController._visorEffectController
    inline constexpr std::size_t   EmptyEffectCtrl_FaceCoverMaskCtrl    = 0x40; // [OK] EFT.CameraControl.EmptyEffectController._faceCoverMaskController
    inline constexpr std::size_t   VisorEffectCtrl_VisorEffect          = 0x18; // [OK] EFT.CameraControl.VisorEffectController._visorEffect
    inline constexpr std::size_t   VisorEffect_Intensity                = 0x20; // [OK] VisorEffect.Intensity
    inline constexpr std::size_t   VisorEffect_ScratchesIntensity       = 0x50; // [OK] VisorEffect.ScratcesIntensity
    inline constexpr std::size_t   VisorEffect_BlurSize                 = 0x84; // [OK] VisorEffect.blurSize
    inline constexpr std::size_t   VisorEffect_DistortIntensity         = 0x98; // [OK] VisorEffect.DistortIntensity
    inline constexpr std::size_t   VisorEffect_Visible                  = 0xE4; // [OK] VisorEffect._visible
    inline constexpr std::size_t   FaceCoverMaskCtrl_MaskSize           = 0x28; // [OK] EFT.CameraControl.FaceCoverMaskController._maskSize
    inline constexpr std::size_t   FaceCoverMaskCtrl_Enabled            = 0x40; // [OK] EFT.CameraControl.FaceCoverMaskController.<Enabled>k__BackingField
    inline constexpr std::size_t   FaceCoverMaskCtrl_On                 = 0x41; // [OK] EFT.CameraControl.FaceCoverMaskController.<On>k__BackingField
    inline constexpr std::size_t   LevelSettings_DisableEffects         = 0x68; // [OK] LevelSettings.DisableEffects
    inline constexpr std::size_t   LevelSettings_SkyColor               = 0x88; // [OK] LevelSettings.SkyColor
    inline constexpr std::size_t   LevelSettings_EquatorColor           = 0x98; // [OK] LevelSettings.EquatorColor
    inline constexpr std::size_t   LevelSettings_GroundColor            = 0xA8; // [OK] LevelSettings.GroundColor
    inline constexpr std::size_t   LevelSettings_AmbientIntensity       = 0xB8; // [OK] LevelSettings.AmbientIntensity
    inline constexpr std::size_t   LevelSettings_NightVisionAmbientInt  = 0xEC; // [OK] LevelSettings.NightVisionAmbientIntensity
    inline constexpr std::size_t   LevelSettings_Fog                    = 0x104; // [OK] LevelSettings.fog
    inline constexpr std::size_t   LevelSettings_FogDensity             = 0x118; // [OK] LevelSettings.fogDensity
    inline constexpr std::size_t   TOD_Sky_Cycle                        = 0x38; // [OK] TOD_Sky.<Cycle>k__BackingField
    inline constexpr std::size_t   TOD_Sky_Day                          = 0x50; // [OK] TOD_Sky.Day
    inline constexpr std::size_t   TOD_Sky_Night                        = 0x58; // [OK] TOD_Sky.Night
    inline constexpr std::size_t   TOD_Sky_Light                        = 0x78; // [OK] TOD_Sky.Light
    inline constexpr std::size_t   TOD_Sky_Ambient                      = 0x88; // [OK] TOD_Sky.Ambient
    inline constexpr std::size_t   TOD_Sky_Components                   = 0xA0; // [OK] TOD_Sky.<Components>k__BackingField
    inline constexpr std::size_t   TOD_Cycle_Hour                       = 0x10; // [OK] TOD_CycleParameters._hour
    inline constexpr std::size_t   TOD_DayNight_LightIntensity          = 0x38; // [OK] TOD_DayParameters.LightIntensity
    inline constexpr std::size_t   TOD_DayNight_ShadowStrength          = 0x3C; // [OK] TOD_DayParameters.ShadowStrength
    inline constexpr std::size_t   TOD_DayNight_ColorMultiplier         = 0x40; // [OK] TOD_DayParameters.ColorMultiplier
    inline constexpr std::size_t   TOD_DayNight_AmbientMultiplier       = 0x44; // [OK] TOD_DayParameters.AmbientMultiplier
    inline constexpr std::size_t   TOD_DayNight_ReflectionMultiplier    = 0x48; // [OK] TOD_DayParameters.ReflectionMultiplier
    inline constexpr std::size_t   TOD_Light_UpdateInterval             = 0x10; // [OK] TOD_LightParameters.UpdateInterval
    inline constexpr std::size_t   TOD_Ambient_UpdateInterval           = 0x14; // [OK] TOD_AmbientParameters.UpdateInterval
    inline constexpr std::size_t   TOD_Components_Time                  = 0x118; // [OK] TOD_Components.<Time>k__BackingField
    inline constexpr std::size_t   SkyRs_Cycle                          = 0x30; // [OK] Sky_Rs._cycle
    inline constexpr std::size_t   SkyRs_TodTime                        = 0x38; // [OK] Sky_Rs._todTime
    inline constexpr std::size_t   SkyRs_IndoorLightIntensity           = 0x4C; // [OK] Sky_Rs._indoorLightIntensity
    inline constexpr std::size_t   SkyRs_UpdateInterval                 = 0x64; // [OK] Sky_Rs.<UpdateInterval>k__BackingField
    inline constexpr std::size_t   TOD_Time_LockCurrentTime             = 0x20; // [OK] TOD_Time._lockCurrentTime
    inline constexpr std::size_t   TOD_Time_GameDateTime                = 0x28; // [OK] TOD_Time.<GameDateTime>k__BackingField
    inline constexpr std::size_t   GameDateTime_Locked                  = 0x34; // [OK] EFT.GameDateTime._locked
     
    // === WeaponMods ===
    inline constexpr std::size_t   BreathEffector_Intensity             = 0x30; // [OK] EFT.Animations.BreathEffector.Intensity
    inline constexpr std::size_t   WalkEffector_Intensity               = 0x1C; // [OK] WalkEffector.Intensity
    inline constexpr std::size_t   MotionEffector_Intensity             = 0xB0; // [OK] MotionEffector.Intensity
    inline constexpr std::size_t   ForceEffector_Intensity              = 0x10; // [OK] ForceEffector.Intensity
    inline constexpr std::size_t   HandShakeEffector_ShakeIntensity     = 0x24; // [OK] EFT.Animations.HandShakeEffector._shakeIntensity
    inline constexpr std::size_t   ShotEffector_RecoilPipeline          = 0x10; // [OK] ShotEffector.RecoilPipeline
    inline constexpr std::size_t   ShotEffector_OldShotRecoil           = 0x18; // [OK] ShotEffector.OldShotRecoil
    inline constexpr std::size_t   ShotEffector_NewShotRecoil           = 0x20; // [OK] ShotEffector.NewShotRecoil
    inline constexpr std::size_t   ShotEffector_CurrentRecoilEffect     = 0x28; // [OK] ShotEffector._currentRecoilEffect
    inline constexpr std::size_t   NewRecoil_HandRotationRecoil         = 0x48; // [OK] EFT.Animations.NewRecoil.NewRecoilShotEffect.HandRotationRecoil
    inline constexpr std::size_t   NewRecoil_HandPositionRecoil         = 0x50; // [OK] EFT.Animations.NewRecoil.NewRecoilShotEffect.HandPositionRecoil
    inline constexpr std::size_t   NewRecoil_CameraRotationRecoil       = 0x58; // [OK] EFT.Animations.NewRecoil.NewRecoilShotEffect.CameraRotationRecoil
    inline constexpr std::size_t   NewRecoil_IntensitySeparateFactors   = 0x94; // [OK] EFT.Animations.NewRecoil.NewRecoilShotEffect.IntensitySeparateFactors
    inline constexpr std::size_t   OldRecoil_HandRotationRecoil         = 0x30; // [OK] EFT.Animations.OldRecoilShotEffect.HandRotationRecoil
    inline constexpr std::size_t   OldRecoil_HandPositionRecoil         = 0x38; // [OK] EFT.Animations.OldRecoilShotEffect.HandPositionRecoil
    inline constexpr std::size_t   OldRecoil_CameraRotationRecoil       = 0x40; // [OK] EFT.Animations.OldRecoilShotEffect.CameraRotationRecoil
    inline constexpr std::size_t   OldRecoil_IntensitySeparateFactors   = 0x7C; // [OK] EFT.Animations.OldRecoilShotEffect.IntensitySeparateFactors
    inline constexpr std::size_t   RecoilProcess_Intensity              = 0x18; // [OK] EFT.Animations.RecoilProcessBase.Intensity
    inline constexpr std::int32_t  ProceduralMask_Breathing             = 1; // [FALLBACK] EProceduralAnimationMask
    inline constexpr std::int32_t  ProceduralMask_Walking               = 2; // [FALLBACK] EProceduralAnimationMask
    inline constexpr std::int32_t  ProceduralMask_MotionReaction        = 4; // [FALLBACK] EProceduralAnimationMask
    inline constexpr std::int32_t  ProceduralMask_ForceReaction         = 8; // [FALLBACK] EProceduralAnimationMask
    inline constexpr std::int32_t  ProceduralMask_Shooting              = 16; // [FALLBACK] EProceduralAnimationMask
    inline constexpr std::int32_t  ProceduralMask_DrawDown              = 32; // [FALLBACK] EProceduralAnimationMask
    inline constexpr std::int32_t  ProceduralMask_Aiming                = 64; // [FALLBACK] EProceduralAnimationMask
    inline constexpr std::int32_t  ProceduralMask_HandShake             = 128; // [FALLBACK] EProceduralAnimationMask
     
    // === IL2CPP ===
    inline constexpr std::size_t   Il2CppObject_Class                   = 0x0; // [OK] IL2CPP_RUNTIME_CALIBRATED
    inline constexpr std::size_t   Il2CppClass_Name                     = 0x10; // [OK] IL2CPP_RUNTIME_CALIBRATED
    inline constexpr std::size_t   Il2CppClass_Parent                   = 0x58; // [OK] IL2CPP_RUNTIME_CALIBRATED
    inline constexpr std::size_t   Il2CppClass_StaticFields             = 0xA0; // [OK] IL2CPP_RUNTIME_CALIBRATED
    inline constexpr std::size_t   Il2CppString_Length                  = 0x10; // [OK] System.String._stringLength
    inline constexpr std::size_t   Il2CppString_FirstChar               = 0x14; // [OK] System.String._firstChar
    inline constexpr std::size_t   Il2CppList_Items                     = 0x10; // [OK] System.Collections.Generic.List`1._items
    inline constexpr std::size_t   Il2CppList_Size                      = 0x18; // [OK] System.Collections.Generic.List`1._size
    inline constexpr std::size_t   Il2CppArray_Length                   = 0x18; // [OK] System.Array::get_Length
    inline constexpr std::size_t   Il2CppArray_Data                     = 0x20; // [OK] System.Array::get_Length+8
    inline constexpr std::size_t   Il2CppDict_Entries                   = 0x18; // [OK] System.Collections.Generic.Dictionary`2._entries
    inline constexpr std::size_t   Il2CppDict_Count                     = 0x20; // [OK] System.Collections.Generic.Dictionary`2._count
    inline constexpr std::size_t   Il2CppHashSet_Slots                  = 0x18; // [OK] System.Collections.Generic.HashSet`1._slots
    inline constexpr std::size_t   Il2CppHashSet_Count                  = 0x20; // [OK] System.Collections.Generic.HashSet`1._count
    inline constexpr std::size_t   Il2CppHashSet_LastIndex              = 0x24; // [OK] System.Collections.Generic.HashSet`1._lastIndex
    inline constexpr std::size_t   MongoID_TimeStamp                    = 0x0; // [OK] EFT.MongoID._timeStamp
    inline constexpr std::size_t   MongoID_Counter                      = 0x8; // [OK] EFT.MongoID._counter
    inline constexpr std::size_t   MongoID_StringId                     = 0x10; // [OK] EFT.MongoID._stringID
    inline constexpr std::size_t   UnityObject_CachedPtr                = 0x10; // [OK] UnityEngine.Object.m_CachedPtr
     
    // === UnityNative ===
    inline constexpr std::size_t   NativeTransform_Children             = 0x80; // [OK] UnityPlayer.dll!Transform_Live
    inline constexpr std::size_t   NativeTransform_ChildCount           = 0x90; // [OK] UnityPlayer.dll!Transform_Live
    inline constexpr std::size_t   NativeRenderer_Materials             = 0x168; // [OK] UnityPlayer.dll!Renderer_Live
    inline constexpr std::size_t   NativeRenderer_MaterialCount         = 0x178; // [OK] UnityPlayer.dll!Renderer_Live
     
    // Enums (baseline preserved; field names verified in runtime when available)
    enum class EPlayerSide : std::int32_t { Usec = 1, Bear = 2, Savage = 4 };
    enum class ETagStatus : std::int32_t {
        Bear = 32, Usec = 64, Scav = 128, Healthy = 1024, Injured = 2048,
        BadlyInjured = 4096, Dying = 8192, Birdeye = 16384, Knight = 32768,
        BigPipe = 65536, BlackDivision = 131072, VSRF = 262144, Civilian = 524288
    };
    enum class WildSpawnType : std::int32_t {
        marksman = 0, assault = 1, bossTest = 2, bossBully = 3, followerTest = 4, followerBully = 5,
        bossKilla = 6, bossKojaniy = 7, followerKojaniy = 8, pmcBot = 9, cursedAssault = 10,
        bossGluhar = 11, followerGluharAssault = 12, followerGluharSecurity = 13, followerGluharScout = 14,
        followerGluharSnipe = 15, followerSanitar = 16, bossSanitar = 17, test = 18, assaultGroup = 19,
        sectantWarrior = 20, sectantPriest = 21, bossTagilla = 22, followerTagilla = 23, exUsec = 24,
        gifter = 25, bossKnight = 26, followerBigPipe = 27, followerBirdEye = 28, bossZryachiy = 29,
        followerZryachiy = 30, bossBoar = 32, followerBoar = 33, arenaFighter = 34,
        arenaFighterEvent = 35, bossBoarSniper = 36, crazyAssaultEvent = 37, peacefullZryachiyEvent = 38,
        sectactPriestEvent = 39, ravangeZryachiyEvent = 40, followerBoarClose1 = 41, followerBoarClose2 = 42,
        bossKolontay = 43, followerKolontayAssault = 44, followerKolontaySecurity = 45, shooterBTR = 46,
        bossPartisan = 47, spiritWinter = 48, spiritSpring = 49, peacemaker = 50,
        pmcBEAR = 51, pmcUSEC = 52, skier = 53, sectantPredvestnik = 57, sectantPrizrak = 58, sectantOni = 59,
        infectedAssault = 60, infectedPmc = 61, infectedCivil = 62, infectedLaborant = 63,
        infectedTagilla = 64, bossTagillaAgro = 65, bossKillaAgro = 66, tagillaHelperAgro = 67,
        blackDivision = 68, vsRF = 69, vsRFSniper = 70, assaultTutorial = 71,
        sentry = 72, vsRFFight = 73, civilian = 74, exUsecFree = 75,
        bossWedge = 76, bossBullyBlackDiv = 77, followerBullyBlackDiv = 78, pmcBotBlackDiv = 79,
        bossWedgeLab = 80, followerWedgeLab = 81, pmcBotBlackDivSeason = 82, infectedScreamer = 83,
        bossScourgeEventLab = 84, followerScourgeEventLab = 85
    };
     
    inline constexpr std::size_t   NativeGameObject_Name    = 0x78;
    inline constexpr std::uint64_t Unity_TypeToObjectSet_Rva = 0x2053CC0ULL;
    inline constexpr std::uint64_t Unity_TypeManager_Rva     = 0x2054170ULL;
     
    struct UnityNativeLayout {
        std::uint64_t gomRva                  = 0x2053CB0ULL;
        std::size_t   gomLastTagged           = 0x8;
        std::size_t   gomTaggedNodes          = 0x18;
        std::size_t   gomLastActive           = 0x20;
        std::size_t   gomActiveNodes          = 0x28;
        std::size_t   listNodeNext            = 0x8;
        std::size_t   listNodeObject          = 0x10;
        std::size_t   gameObjectComponents    = 0x48;
        std::size_t   gameObjectTag           = 0x6C;
        std::size_t   gameObjectName          = 0x78;
        std::size_t   monoBehaviourManaged    = 0x28;
        std::size_t   cameraWorldToCamera     = 0x98;
        std::size_t   cameraProjection        = 0xD8;
        std::size_t   cameraFieldOfView       = 0x198;
        std::size_t   cameraNonJitteredSet    = 0x576;
        std::size_t   cameraNonJitteredProj   = 0x778;
        std::size_t   componentGameObject     = 0x48;
        std::size_t   goComponents            = 0x48;
        std::size_t   goComponentCount        = 0x58;
        std::uint32_t transformTypeId         = 0x7A;
        std::size_t   rendererBounds          = 0xD8;
        std::size_t   meshVertexData          = 0x50;
        std::size_t   vdCh0Pos                = 0x8;
        std::size_t   vdCh4Uv0                = 0x18;
        std::size_t   vdStream0Stride         = 0x48;
        std::size_t   vdVertexCount           = 0x78;
        std::size_t   vdVertexBuffer          = 0xA0;
        std::size_t   vdIndexBuffer           = 0xA8;
        std::size_t   vdIndexBufferSize       = 0xB8;
        std::size_t   vdIndexFormat           = 0xC8;
        std::size_t   vdSubMeshCount          = 0xE0;
        std::uint64_t propTable0Rva           = 0x1FED670ULL;
        std::size_t   transformAccess         = 0x50;
        std::size_t   transformInline         = 0x60;
        std::size_t   accessHierarchy         = 0x0;
        std::size_t   accessIndex             = 0x8;
        std::size_t   hierarchyMatrices       = 0x60;
        std::size_t   hierarchyParents        = 0x50;
        std::size_t   materialShader          = 0x50;
        std::size_t   materialCustomQueue     = 0x58;
        std::size_t   materialSavedColors     = 0xA8;
        std::size_t   materialSheetWrapper    = 0x110;
        std::size_t   materialSheetShaderPtr  = 0x10;
        std::size_t   materialSheetInner      = 0x60;
        std::size_t   materialSheetFlags      = 0x178;
        std::size_t   sheetIds                = 0x10;
        std::size_t   sheetCount              = 0x20;
        std::size_t   sheetDescs              = 0x30;
        std::size_t   sheetValues             = 0x50;
        std::size_t   sheetFloatBegin         = 0x70;
        std::size_t   sheetFloatEnd           = 0x78;
        std::size_t   sheetVecBegin           = 0x80;
        std::size_t   sheetVecEnd             = 0x88;
        std::size_t   sheetFloatBias          = 0xB0;
        std::size_t   sheetVecBias            = 0xC0;
        std::size_t   shaderIntShader         = 0x50;
        std::size_t   shaderNameCoreStr       = 0x68;
        std::size_t   intShaderSubShaders     = 0x0;
        std::size_t   intShaderSubCount       = 0x10;
        std::size_t   intShaderActiveSub      = 0x58;
        std::size_t   intShaderRenderQueue    = 0x5C;
        std::size_t   subShaderPasses         = 0x80;
        std::size_t   subShaderPassCount      = 0xE0;
        std::size_t   passStates              = 0x140;
        std::size_t   passStateCount          = 0x150;
        std::size_t   passStateStride         = 0x28;
        std::size_t   passStateBlendOff       = 0x8;
        std::size_t   passStateDepthOff       = 0x10;
        std::size_t   passStateRasterOff      = 0x18;
        std::size_t   passHasDynamicState     = 0x210;
        std::size_t   passPropBindings        = 0x800;
        std::int32_t  propIdColor             = 0x2;
        std::int32_t  propIdTintColor         = 0x3;
        std::int32_t  propIdOutlineColor      = 0x752;
        std::int32_t  propIdOutline           = 0x8F6;
    };

