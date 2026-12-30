#pragma once
// What the hideout card prints for a requirement that is NOT an item.
//
// WHY A HEADER FOR THIS, WHEN THE REQUIREMENTS ARE READ IN IL2CPP: because the
// interesting part is a DECISION -- "can this gate be named, and if so what
// does it say?" -- and a decision that can only be reached by walking managed
// objects cannot be tested. This header has no dependencies at all -- no
// IL2CPP, no Windows headers, no project headers -- so a harness case can
// compile it and ask it the questions that matter:
//
//   * does an AREA gate say WHICH area?          (it must)
//   * does a SKILL gate say WHICH skill?         (it must)
//   * does a gate whose name is a Mongo id print?  (it must not -- an id is
//     not information)
//   * does a gate this mod cannot name print?    (it must not -- the row is
//     left out entirely)
//
// WHAT THE OLD CODE DID, because "it printed a class name" is the whole story:
//
//     out.is_item = false;
//     out.label = cls;                       // "AreaRequirement"
//     ... strip the "Requirement" suffix ... // "Area"
//
// and the card drew the label and then, unconditionally, a "%d / %d" of
// have/need. For a gate those two numbers are the ITEM's, so a row read:
//
//     Area
//     -1 / 0
//
// "Area" is a CLASS NAME, not a requirement, and "-1 / 0" is the have/need
// pair's "not evaluated" sentinel printed where no quantity was ever asked
// for. The row said nothing at all.
//
// The gates the card used to print blind, and where each one's name lives
// (from the 115147510 dump of Assembly-CSharp/EFT/Hideout):
//
//     AreaRequirement           AreaType (EAreaType, 0x38), RequiredLevel (0x3C)
//     SkillRequirement          SkillName (string, 0x38), SkillLevel (0x40)
//     ResourceRequirement       TemplateId (string, 0x38), Resource (0x40)
//     TraderLoyaltyRequirement  TraderId (string, 0x48), LoyaltyLevel (0x40)
//     TraderUnlockRequirement   TraderId (string, 0x40)
//     QuestRequirement          QuestId (string, 0x38)
//
// The first five can be named from here. QuestRequirement cannot -- a quest id
// is a Mongo id, and this mod does not resolve quest ids to names on this
// path -- so its row is left OUT rather than printed as an id.

#include <cstddef>
#include <string>

namespace hideout_gate {

// The gates whose name this mod can reach.
//
// `quest` and `other` are both UNNAMEABLE, and they are named apart anyway so
// that a reader can see which is which: a quest id is a Mongo id, and so is
// every gate the game has not taught this mod about.
enum class kind {
	// "Bitcoin, level 2" -- the area's own name, from the game's
	// LocalizeAreaName, plus the level the area has to reach.
	area,
	// "Medic, level 3" -- the requirement's SkillName, plus the level.
	skill,
	// "Fuel x10" -- the resource's item name, plus the amount.
	resource,
	// "Screwdriver x1" -- a TOOL, which is an ItemRequirement subclass, so it
	// carries a template id and a count and can be named like an item.
	tool,
	// "Prapor" -- a trader the hideout needs unlocked.
	trader,
	// "Prapor, loyalty 2" -- a trader whose LOYALTY the hideout needs.
	trader_loyalty,
	// A quest id. Unnameable here: the row is left out.
	quest,
	// A gate this mod has not been taught about. Unnameable: left out.
	other,
};

// The gate a requirement class is.
//
// EXACT class names, because the game has several that share a base
// (TraderRequirement is abstract, and the two concrete ones differ in what
// they ask for; ToolRequirement extends ItemRequirement and is handled as an
// item elsewhere).
inline kind kind_of(const std::string& class_name) {
	if (class_name == "AreaRequirement") return kind::area;
	if (class_name == "SkillRequirement") return kind::skill;
	if (class_name == "ResourceRequirement") return kind::resource;
	if (class_name == "ToolRequirement") return kind::tool;
	if (class_name == "TraderLoyaltyRequirement") return kind::trader_loyalty;
	if (class_name == "TraderUnlockRequirement") return kind::trader;
	if (class_name == "QuestRequirement") return kind::quest;
	return kind::other;
}

// A Mongo id.
//
// MongoDB's ObjectId is 12 bytes, so an id in the game's data is TWENTY-FOUR hex characters
// ("5a0327ba86f77456b9154236" is a quest id; an item template id is the same shape). The
// sixteen-byte form is 32 characters and is accepted too.
//
// This is the test that keeps an id out of the card. An id is not a NAME -- printing it asks
// the player to recognise a 24-character hex string, which is the same as printing nothing but
// making it look like an answer.
inline bool is_mongo_id(const std::string& s) {
	if (s.size() != 24 && s.size() != 32) return false;
	for (std::size_t i = 0; i < s.size(); ++i) {
		const char c = s[i];
		const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')
			|| (c >= 'A' && c <= 'F');
		if (!hex) return false;
	}
	return true;
}

// Everything the decision needs, already read.
//
// The lookups are done by the CALLER (they need the game's localisation
// tables), and the results arrive here as plain strings. That is what keeps
// this header free of dependencies, and it is also what makes the decision
// itself the thing under test.
struct input {
	// Which gate this is.
	kind gate = kind::other;

	// The area's own localised name, for an area gate.
	std::string area_name;

	// The raw name the requirement carries: a skill's SkillName, a trader's
	// TraderId. It can be a locale key or a plain identifier.
	std::string raw_name;

	// The localisation of raw_name, or "" when the game has no entry for it.
	std::string localized;

	// The resource's item name, for a resource gate.
	std::string item_name;

	// The level: an area's RequiredLevel, a skill's SkillLevel.
	int level = 0;

	// The resource's amount.
	int amount = 0;

	// The trader's loyalty level.
	int loyalty = 0;
};

// What the card prints for a gate, or "" when the gate cannot be named.
//
// EMPTY IS THE SIGNAL, and it is the whole point: the card skips a
// requirement with an empty label, so an unnamed gate leaves no row behind
// rather than a row that says nothing.
//
// The rules:
//
//   * An AREA names itself through the game's own LocalizeAreaName, so the
//     area's name is the caller's job and an area with no name is dropped.
//   * A SKILL names itself through its SkillName. That name can be a locale
//     key, so the localisation wins when there is one and the raw name is the
//     fallback -- either way it is a skill, never the word "Skill".
//   * A RESOURCE names itself through its item name (the same "ShortName" key
//     the item requirements use). A resource whose item cannot be named is
//     dropped.
//   * A TRADER names itself through its TraderId, with the loyalty level
//     added when there is one.
//   * A QUEST is dropped: its id is a Mongo id and this mod does not resolve
//     it here.
//   * Anything else is dropped.
//
// A NAME THAT IS A MONGO ID IS DROPPED, in every case: it is an id this mod
// cannot resolve, and a row carrying one is noise with the look of an answer.
inline std::string label_of(const input& in) {
	switch (in.gate) {
	case kind::area: {
		if (in.area_name.empty()) return {};
		return in.area_name + ", level " + std::to_string(in.level);
	}
	case kind::skill: {
		// THE LOCALISATION WINS, and it is asked for FIRST, because a SkillName can
		// BE a locale key -- and a key that the game's own table resolved is a
		// name, not an id. Dropping the id before asking the table would throw
		// away exactly the case the table exists for.
		if (!in.localized.empty())
			return in.localized + ", level " + std::to_string(in.level);
		if (in.raw_name.empty() || is_mongo_id(in.raw_name)) return {};
		return in.raw_name + ", level " + std::to_string(in.level);
	}
	case kind::resource: {
		if (in.item_name.empty()) return {};
		return in.item_name + " x" + std::to_string(in.amount);
	}
	case kind::tool: {
		// A tool is an item, so it is named the way an item is.
		if (in.item_name.empty()) return {};
		return in.item_name + " x" + std::to_string(in.amount);
	}
	case kind::trader: {
		if (!in.localized.empty()) return in.localized;
		if (in.raw_name.empty() || is_mongo_id(in.raw_name)) return {};
		return in.raw_name;
	}
	case kind::trader_loyalty: {
		if (!in.localized.empty())
			return in.localized + ", loyalty " + std::to_string(in.loyalty);
		if (in.raw_name.empty() || is_mongo_id(in.raw_name)) return {};
		return in.raw_name + ", loyalty " + std::to_string(in.loyalty);
	}
	case kind::quest:
	case kind::other:
	default:
		return {};
	}
}

} // namespace hideout_gate
