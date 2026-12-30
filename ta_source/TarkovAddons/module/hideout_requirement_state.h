#pragma once
// The hideout requirement set's state machine, and the decision that drives it.
//
// WHY A HEADER FOR THIS, WHEN THE SET ITSELF LIVES IN EFT_API: because the
// interesting part is a DECISION, and a decision that can only be reached by
// walking IL2CPP objects cannot be tested. This header has no dependencies at
// all -- no IL2CPP, no Windows headers, no project headers -- so a harness
// case can compile it and ask it the questions that matter:
//
//   * does a read that reached the hideout's OBJECT but not its AREA LIST
//     publish an empty set over a good one?   (it must not)
//   * does a read that reached nothing at all publish?   (it must not)
//   * does a read that reached the graph and found NOTHING pending publish
//     the empty set?   (it must -- that is the "All at maximum" answer)
//   * does a partial read (some areas unreadable) wipe a good set?   (it must not)
//
// The first three were all live bugs. The set describes the PROFILE, so a
// read that failed must leave the previous answer alone.
//
// WHAT THE OLD CODE DID, because "it used to be a bool and a flag" is the
// whole story:
//
//     static bool s_attempted_successfully = false;
//     if (!force && s_attempted_successfully) return;   // the latch
//     ...
//     if (!force) return;                                // made the latch unreachable
//     const upgrade_plan plan = collect_upgrade_plan();
//     if (!plan.representation_found) return;            // the wrong field
//     s_attempted_successfully = true;
//     ...
//     out = std::move(next);
//
// Three defects, and they are related:
//
//   1. `if (!force) return;` sat BETWEEN the latch and the walk, so an
//      un-forced caller returned before the walk whether the latch was set or
//      not. The latch gated nothing. The two in-raid consumers, which pass
//      force=false, could never read the set even once.
//   2. The failed-read guard tested `representation_found`, but the NORMAL
//      FIRST READ of a freshly opened hideout has the representation and NOT
//      its area list -- the game's area list is filled by a lazy allocator.
//      So the middle state passed the guard, built an empty `next` from
//      `plan.areas`, and published it over the set: every re-entry into the
//      hideout emptied it.
//   3. The latch was set on the wrong side of the guard, so a FAILED read
//      consumed the attempt. A player who loaded into a raid first would
//      never populate the set even after reaching the hideout.
//
// The three states the plan can be in, which are the same three the
// requirement set's own doc lists (hideout_reflection.h:526-533), are
// NAMED here rather than carried as two booleans that a caller has to
// combine correctly. Defect 2 was a caller combining them wrongly, so the
// combination is the thing under test.

#include <atomic>

// How much the requirement set is known.
enum class hideout_requirement_state {
	// Nothing has ever been read successfully. The set is empty because
	// nothing is KNOWN, which is not the same as the hideout needing
	// nothing -- the difference is the whole point of the state.
	never_read,
	// A read succeeded. The set holds the answer, and it describes the
	// profile, so it does not change because a raid started.
	read,
};

// What a read of the hideout's upgrade graph found.
enum class hideout_read_outcome {
	// Not in the hideout at all. There is no answer to give.
	no_hideout,
	// The HideoutRepresentation was reached, but its AREA LIST was not. The
	// game's area list is filled by a lazy allocator, so this is the NORMAL
	// state of the first collect after the hideout opens -- and it is the
	// state the old guard got wrong.
	object_only,
	// The area list was walked. Whatever it holds is the answer, including
	// nothing at all.
	complete,
};

// Which state a read landed in.
//
// THE FUNCTION THAT DEFECT 2 LIVED IN. The old code tested
// `representation_found` where it meant `reachable`, and the difference is
// exactly the middle state: `object_only`. Naming the three states makes
// that combination impossible to get wrong by accident -- and it is a pure
// function, so a harness case can check it.
inline hideout_read_outcome hideout_read_outcome_from(
	const bool representation_found,
	const bool reachable) {
	if (!representation_found) return hideout_read_outcome::no_hideout;
	if (!reachable) return hideout_read_outcome::object_only;
	return hideout_read_outcome::complete;
}

// What a call to the refresh does.
enum class hideout_requirement_action {
	// Do nothing at all. The set keeps what it has.
	skip,
	// Walk the hideout and publish the result. The set is replaced.
	publish,
};

// The decision.
//
//   state         -- what is known already
//   force         -- the caller is the hideout card, which is the only caller
//                    with a hideout loaded, so it may re-read on demand
//   outcome       -- what the read found
//   areas_unknown -- how many of the areas the walk could not classify. A
//                    partial read knows less than a complete one.
//   previous_empty -- whether the set the caller holds is currently empty.
//
// The rules, in order:
//
//   1. ALREADY READ, AND NOT FORCED: skip. The set describes the profile, so
//      an un-forced caller has nothing to re-read, and the walk is not free.
//   2. THE READ DID NOT REACH THE AREA LIST: skip, and leave the set alone.
//      This is the "a failed read must not empty the set" invariant, and it
//      covers the normal first read -- the object is there and the area list
//      is not.
//   3. THE READ WAS PARTIAL, AND THE SET IS NOT EMPTY: skip. Some areas
//      could not be classified, so the read does not know everything the
//      previous set knew, and replacing a good set with a partial one is a
//      silent loss of requirements. A partial read over an EMPTY set still
//      publishes: it is the best answer there is, and it is strictly more
//      than nothing.
//   4. Otherwise: publish. Including the empty set -- a read that reached
//      the graph and found nothing pending is the "All at maximum" answer,
//      and it is a real answer that the player needs to see.
inline hideout_requirement_action hideout_requirement_decide(
	const hideout_requirement_state state,
	const bool force,
	const hideout_read_outcome outcome,
	const int areas_unknown,
	const bool previous_empty) {
	// 1. The latch. `force` is the only thing that re-reads an already-read set.
	if (state == hideout_requirement_state::read && !force)
		return hideout_requirement_action::skip;
	// 2. A read that did not reach the area list. The set keeps what it has.
	if (outcome != hideout_read_outcome::complete)
		return hideout_requirement_action::skip;
	// 3. A partial read must not shrink a set that knows more than it does.
	if (areas_unknown > 0 && !previous_empty)
		return hideout_requirement_action::skip;
	// 4. Publish, including an empty answer.
	return hideout_requirement_action::publish;
}

// The process-wide state.
//
// One instance, because the SET is a process-global (eft_api::
// g_hideout_required_item_ids) and a second state variable would be a second
// thing that can disagree with the first -- the same split the requirement
// set's own history is a record of.
//
// ATOMIC, because the card reads it on the game thread and the two in-raid
// consumers can reach it from the render thread, and a torn enum read is a
// wrong verdict rather than a stale number.
inline std::atomic<hideout_requirement_state>& hideout_requirement_state_ref() {
	static std::atomic<hideout_requirement_state> s_state{ hideout_requirement_state::never_read };
	return s_state;
}
