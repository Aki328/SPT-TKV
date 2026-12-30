#pragma once
//
// item_contents -- did the item the spawner just built arrive with an empty
// stack slot?
//
// THE CAUSE THIS REPORTS. ItemModule creates items with
// ItemFactory.GetPresetItem(templateId). That returns a stored preset when the
// template has one -- the weapon and armour builds -- and otherwise falls back
// to a bare ItemFactory.CreateItem("", templateId, null), which constructs the
// item's containers from the template and leaves them EMPTY
// (ISIL-references/.../EFT/ItemFactory.txt:7640, the CreateItem call in
// GetPresetItem's miss arm). The game's own loot path never uses a preset:
// LootItemSerializer carries a FlatItem[] holding every child item and rebuilds
// the tree with FlatItemsToTree (:411/:434), so a found ammo box has its
// cartridges and a spawned one does not.
//
// WHICH ITEMS. Only two template families declare stack slots --
// AmmoBoxTemplate.StackSlots and MagazineTemplate.Cartridges, the latter also
// covering CylinderMagazineTemplate and SpringDrivenCylinderTemplate -- and the
// runtime classes behind them are AmmoBox, Magazine, CylinderMagazine and
// SpringDrivenCylinder. That is the whole set; there is no third.
//
// WHY STACK SLOTS AND NOT GRIDS. A Grid or a Slot is a place to put something
// the player owns, so a fresh backpack or rig is legitimately empty and warning
// about it would fire on almost every spawn. A StackSlot is the one container
// whose contents the server supplies as items (rounds in a box, cartridges in a
// magazine), so "capacity > 0 and nothing in it" is the signature above and
// nothing else.
//
// PURE: no IL2CPP, no logger, no Windows headers -- only <string>/<vector>.
// eft_api::read_item_stack_slots fills these records; this file holds only the
// decision and the words, so tools/harness/test_item_contents.cpp can pin both.

#include <string>
#include <vector>

namespace item_contents {

struct stack_slot
{
    // StackSlot.ID from the item ("cartridges" on AmmoBox and Magazine), or a
    // name this file supplies when the read did not resolve.
    std::string id;
    // Rounds present. StackSlot.Count sums StackObjectsCount over the items in
    // the slot (StackSlot.txt:152), so 0/120 means "no rounds", not "no item".
    int count = 0;
    // The template's declared capacity (StackSlot.MaxCount). -1 from the reader
    // when the field did not resolve; anything <= 0 means "no declared
    // capacity" here.
    int capacity = 0;
};

// A container big enough to hold something, holding nothing.
//
// `count == 0` rather than `<= 0`: a negative count means the read did not
// resolve (the reader returns -1 on a miss), and a failed read must not be
// reported as an empty box. Both halves fail closed, so a bad read is silent
// instead of being a false alarm.
inline bool came_empty(const stack_slot& slot)
{
    return slot.capacity > 0 && slot.count == 0;
}

inline bool any_came_empty(const std::vector<stack_slot>& slots)
{
    for (const stack_slot& slot : slots)
        if (came_empty(slot)) return true;
    return false;
}

// "cartridges 0/120" -- the EMPTY slots only. A list that also named the full
// ones would bury the one that matters, which is the same reason this is a
// separate function from any_came_empty().
inline std::string empty_summary(const std::vector<stack_slot>& slots)
{
    std::string out;
    for (const stack_slot& slot : slots)
    {
        if (!came_empty(slot)) continue;
        if (!out.empty()) out += ", ";
        out += slot.id.empty() ? "stack slot" : slot.id;
        out += ' ';
        out += std::to_string(slot.count);
        out += '/';
        out += std::to_string(slot.capacity);
    }
    return out;
}

} // namespace item_contents
