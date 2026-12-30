#pragma once
// THE SELECTED SIDEQUEST, and it is SHARED.
//
// WHY IT IS SHARED, and the alternative was rejected deliberately: the ESP
// card and the Loot Teleporter card are different cards, but "my current
// sidequest" is ONE thing. Two independent pickers would mean picking the
// quest twice, and -- worse -- the teleporter's "Teleport Sidequest Loot"
// button would silently move nothing while the ESP card showed a perfectly
// good quest, because the teleporter's picker had nothing picked. A control
// that is inert for a reason nobody can see is the exact failure this
// project keeps paying for.
//
// So the selection is a process-global, published whole, and BOTH cards'
// pickers are views of it.
//
// PUBLISHED, and not a plain global: the selection is written on the render
// thread (a click in the picker) and read on the game thread (the predicate
// runs once per loot item there), and the item set is a shared_ptr that is
// SWAPPED rather than mutated -- so a reader on the other thread holds a set
// nothing is writing to. That is the same rule the handbook table and the
// quest list follow.
//
// NO DEPENDENCIES: no IL2CPP, no Windows headers, no project headers -- so a
// harness case can compile it and ask it the questions, the way
// module/hideout_requirement_state.h and module/hideout_gate_label.h are.

#include <atomic>
#include <memory>
#include <string>
#include <unordered_set>

namespace sidequest_selection {

    // The selection: WHICH quest, and the items it wants.
    //
    // The item set is resolved ONCE, when the selection changes, because the
    // predicate runs once per loot item and resolving a quest's ids on every
    // one of them would be a table lookup per item.
    struct selection {
        // The quest's template id, or EMPTY for none.
        std::string quest_id;
        // The quest's item ids, as the set the predicate reads. Empty when
        // nothing is picked, or when the quest names no items.
        std::shared_ptr<const std::unordered_set<std::string>> item_ids;
    };

    // The published selection.
    inline std::atomic<std::shared_ptr<const selection>>& store() {
        static std::atomic<std::shared_ptr<const selection>> published;
        return published;
    }

    // The current selection, or an empty one.
    //
    // NEVER NULL: a default-constructed atomic<shared_ptr> is null, and every
    // reader would have to check -- so the accessor hands back an empty
    // selection instead, and "nothing is picked" is a value rather than a
    // state a caller can forget to handle.
    inline std::shared_ptr<const selection> current() {
        auto loaded = store().load(std::memory_order_acquire);
        if (loaded) return loaded;
        static const std::shared_ptr<const selection> empty =
            std::make_shared<const selection>();
        return empty;
    }

    // The selected quest's items, or an empty set.
    //
    // A shared_ptr, so the caller holds the set alive for as long as it reads
    // it -- the set is swapped, not mutated, so a reader is never looking at
    // a half-replaced one.
    inline std::shared_ptr<const std::unordered_set<std::string>> item_ids() {
        const auto now = current();
        if (!now || !now->item_ids) return {};
        return now->item_ids;
    }

    // The selected quest id, or "".
    inline std::string quest_id() {
        const auto now = current();
        return now ? now->quest_id : std::string{};
    }

    // Is a quest picked that actually named items?
    //
    // BOTH HALVES ARE ONE QUESTION, and that is the whole reason this exists
    // rather than each caller writing `ids && !ids->empty()`: a quest whose
    // target list named no items publishes an EMPTY set, and an empty set must
    // read as "no restriction", not as "match nothing". A caller that tested
    // only for null would turn such a quest into an ESP that shows no loot at
    // all -- a filter that hides everything looks like a broken feature.
    //
    // Takes the SET rather than reading the store, so a caller that resolved the
    // selection once for a whole scan pays one atomic load and not one per item.
    inline bool has_selection(
        const std::shared_ptr<const std::unordered_set<std::string>>& ids) {
        return ids && !ids->empty();
    }

    // Does THIS SET want this item?
    //
    // One spelling of "the sidequest wants it", because there are two readers
    // with opposite conventions and they must not disagree about the membership
    // half: the loot filter REJECTS what is not wanted, and the display
    // thresholds (provisions, minimum value, the beyond-normal-distance
    // high-value gate) BYPASS themselves for what is. An empty set wants
    // nothing, so the bypass cannot fire without a selection.
    inline bool wants(
        const std::shared_ptr<const std::unordered_set<std::string>>& ids,
        const std::string& template_id) {
        if (!has_selection(ids) || template_id.empty()) return false;
        return ids->find(template_id) != ids->end();
    }

    // Publish a new selection.
    //
    // The whole selection is built first and swapped in second, so a reader
    // never sees a quest id without its items or the other way round.
    inline void publish(std::string quest,
        std::shared_ptr<const std::unordered_set<std::string>> ids) {
        auto next = std::make_shared<selection>();
        next->quest_id = std::move(quest);
        next->item_ids = std::move(ids);
        store().store(std::move(next), std::memory_order_release);
    }

    // The empty selection: nothing picked.
    inline void clear() {
        publish(std::string(), std::shared_ptr<const std::unordered_set<std::string>>());
    }

} // namespace sidequest_selection
