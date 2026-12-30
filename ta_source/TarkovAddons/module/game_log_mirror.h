#pragma once
//
// game_log_mirror -- a bounded ring of the GAME's own error text.
//
// WHY THIS EXISTS, which is the whole reason it is a ring and not a log call.
//
// On 2026-10-16 a 9-argument `GameWorld.ThrowItem` returned null three times in
// a row and the mod's log could say nothing more than "refused". The cause was
// in the game's hands the entire time:
//
//   Exception: assets/content/items/barter/item_tools_toolset/
//              item_tools_toolset.bundle is not loaded. You should load it first.
//     at EFT.EasyAssetsExtensions.GetAsset[T] (IEasyAssets, String key, String)
//     at EFT.ObjectsFactory.CreateLootPrefab (Item, ECameraType, IPlayer)
//     at EFT.GameWorld.ThrowItem (Item, IPlayer, Vector3, Quaternion, ...)
//
// `ObjectsFactory.CreateItem` catches that, calls `Debug.LogError`, and returns
// null (ObjectsFactory.txt:5706, `xor eax,eax` before the epilogue). So the
// message was written to `%LOCALAPPDATA%\...\Player.log` -- 14 MB, in a file we
// were not reading -- while our log said "refused" and nothing else. Recovering
// it took a user pointing at the Unity log by hand.
//
// The fix is not to read Player.log (it is not ours, it is not flushed while
// the game runs, and it rotates). It is to mirror `Debug.LogError` /
// `Debug.LogException` into our own log, so the game's diagnosis arrives in the
// same file as the symptom, at the same moment.
//
// DELIBERATELY NOT HOOKED: `Debug.Log`. It is the game's chatter, it is called
// thousands of times a session, and every mirrored entry costs a UTF-16 -> UTF-8
// transcode and a heap allocation on a frame path. `LogError` and `LogException`
// measured 33 + N lines for a WHOLE session, and they are the two that carry a
// swallowed failure. A mirror that fires on everything is a mirror that gets
// switched off.
//
// THIS FILE IS PURE. No IL2CPP, no logger, no Windows headers -- only
// <array>/<cstdint>/<mutex>/<string>. That is deliberate: the interesting logic
// (the ring, the truncation, the "captured nothing" report) is then compiled and
// exercised by tools/harness/test_game_log_mirror.cpp against THIS header rather
// than against a copy of it, which is the whole point -- a checker that compares
// a transcription proves nothing about the thing it transcribes.
//
// WHY `since()` ALWAYS PRINTS A COUNT, even when it captured nothing: a refusal
// line that omits this when the mirror was silent is indistinguishable from a
// refusal line written by a build with no mirror at all. "0 message(s) captured"
// is an observation; a missing line is an absence of one.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>

namespace game_log_mirror {

enum class kind : std::uint8_t {
    error,      // UnityEngine.Debug.LogError(object)
    exception_, // UnityEngine.Debug.LogException(System.Exception)
};

inline const char* kind_name(const kind k)
{
    switch (k)
    {
        case kind::error:
            return "ERR";
        case kind::exception_:
            return "EXC";
    }
    return "??";
}

// Longest message kept verbatim. EFT's LogException carries a full managed
// stack trace, which is kilobytes, and this ring shares one log with everything
// else the mod says. The head is kept because that is where the message and the
// innermost frames are; the dropped length is stated rather than silently lost,
// so a reader can tell a truncated message from a short one.
//
// 400 WAS TOO SHORT, and it cost a diagnosis. The 2026-10-20 run captured
// "Object reference not set to an instance of an object" with
// "[+2514 chars dropped]" -- so the log said WHICH method NREd and nothing
// about the frames under it, which is exactly the part that names the caller.
// 4000 fits a whole EFT stack trace (the longest seen is ~3000) and the ring
// holds 64 of them, so the worst case is 256 KB of heap for a feature that
// only allocates while the game is logging errors.
inline constexpr std::size_t kMaxEntryChars = 4000;

// Entries retained. Sized so that a whole failed call's worth of errors -- and
// the frame's worth of ordinary ones around it -- survives until something asks.
inline constexpr std::size_t kRingCapacity = 64;

// Entries `since()` will print. The count line always reports the true number,
// so a burst larger than this is visibly truncated rather than quietly short.
inline constexpr std::size_t kSinceMaxEntries = 6;

struct entry
{
    std::uint64_t seq = 0;
    kind k = kind::error;
    std::string text;
};

namespace detail {

inline std::mutex& ring_mutex()
{
    static std::mutex m;
    return m;
}

inline std::array<entry, kRingCapacity>& ring()
{
    static std::array<entry, kRingCapacity> r{};
    return r;
}

inline std::size_t& next_slot()
{
    static std::size_t n = 0;
    return n;
}

// Monotonic counter of everything ever pushed. Never wraps in practice (a
// session is hours, not 2^64 entries), and it is the sequence number entries are
// stamped with, so `mark()` is a cheap "everything after this point" cursor.
inline std::uint64_t& issued()
{
    static std::uint64_t n = 0;
    return n;
}

// One entry stays on ONE log line. The log is flushed per line and is read with
// Select-String, so an embedded newline would split a 20-frame stack trace into
// 20 greps that no pattern spans. A newline becomes '|' and a RUN of them becomes
// one, so the frames stay contiguous and the entry stays addressable. The
// untruncated text is still in Player.log, which is where a reader goes when 400
// characters is not enough.
//
// The separator is '|' and not ' | ': the next line already brings its own
// indentation, so "head|  at FrameOne" needs no extra space and adding one would
// double it against every frame that already indents.
inline std::string collapse(const std::string& in)
{
    std::string out;
    out.reserve((std::min)(in.size(), kMaxEntryChars) + 32);
    for (const char c : in)
    {
        if (c == '\n' || c == '\r')
        {
            // Collapse a run of them into one separator rather than emitting "| | |".
            if (!out.empty() && out.back() != '|')
                out.push_back('|');
            continue;
        }
        out.push_back(c);
    }
    return out;
}

inline std::string clamp(const std::string& in)
{
    if (in.size() <= kMaxEntryChars)
        return in;
    return in.substr(0, kMaxEntryChars) + " ...[+" +
        std::to_string(in.size() - kMaxEntryChars) + " chars dropped]";
}

} // namespace detail

// The sequence number to hand to `since()`. Takes the same lock `push()` does,
// so a mark cannot observe a half-written entry.
inline std::uint64_t mark()
{
    std::lock_guard<std::mutex> lock(detail::ring_mutex());
    return detail::issued();
}

inline void push(const kind k, std::string text)
{
    text = detail::clamp(detail::collapse(text));
    std::lock_guard<std::mutex> lock(detail::ring_mutex());
    const std::uint64_t seq = ++detail::issued();
    entry& slot = detail::ring()[detail::next_slot()];
    slot.seq = seq;
    slot.k = k;
    slot.text = std::move(text);
    detail::next_slot() = (detail::next_slot() + 1) % kRingCapacity;
}

// The true number of entries pushed after `seq`, WITHOUT formatting anything.
//
// `since()` ALWAYS returns a non-empty string -- it leads with the count line
// even when it captured nothing -- so `since(seq).empty()` can never mean "the
// game stayed silent". A caller that wants that answer (the "broken entity"
// warning must not fire when the game said nothing) gates on THIS, not on the
// string. Same monotonic counter as `since()`, same lock, so the two cannot
// disagree about what "after seq" contains.
inline std::uint64_t captured_count(const std::uint64_t seq)
{
    std::lock_guard<std::mutex> lock(detail::ring_mutex());
    const std::uint64_t total = detail::issued();
    return total > seq ? total - seq : 0;
}

// Everything pushed after `seq`, ALWAYS led by a count.
//
// THREE things here are load-bearing, and two of them were wrong in the first
// version of this function until the harness case caught them:
//
//  1. THE COUNT COMES FROM THE MONOTONIC COUNTER, not from counting the slots.
//     The first version counted the 64 slots and reported THAT, so a window that
//     saw 84 messages while the ring held 64 reported "64 captured". A count
//     that saturates silently at the ring size is a lie shaped like a
//     measurement -- the exact defect AGENTS.md is about. `issued() - seq` is
//     the true number and costs nothing.
//
//  2. THE NEWEST ARE PRINTED, not the oldest. A refusal asks "what did the game
//     say while it was refusing", and the message immediately before the refusal
//     is the one that says why. The first version walked forward from the mark,
//     which walks away from exactly the right data.
//
//  3. THE COUNT IS ALWAYS THERE. "0 captured" is an observation; a missing line
//     is an absence of one, and the two are indistinguishable to anyone reading
//     the log later.
inline std::string since(const std::uint64_t seq)
{
    std::lock_guard<std::mutex> lock(detail::ring_mutex());

    const std::uint64_t total = detail::issued();
    const std::uint64_t true_count = total > seq ? total - seq : 0;

    std::size_t retained = 0;
    for (const entry& e : detail::ring())
    {
        if (e.seq > seq)
            ++retained;
    }

    std::string out = "game-mirror: " + std::to_string(true_count) +
        " message(s) captured since mark " + std::to_string(seq);
    if (true_count == 0)
    {
        out += " (installed=0 if the mirror never printed its install line)";
        return out;
    }
    if (retained < true_count)
    {
        out += " -- the oldest " + std::to_string(true_count - retained) +
            " were overwritten before you asked (ring holds " +
            std::to_string(kRingCapacity) + ")";
    }

    // Sequence order, oldest first WITHIN the printed window. The ring is
    // circular, so slot order and age order differ once it has wrapped; two
    // passes over the window rather than a sort, because the window is bounded
    // by design.
    const std::uint64_t n = (std::min)(true_count, static_cast<std::uint64_t>(kSinceMaxEntries));
    for (std::uint64_t want = total - n + 1; want <= total; ++want)
    {
        for (const entry& e : detail::ring())
        {
            if (e.seq != want)
                continue;
            out += "\n  #" + std::to_string(e.seq) + " " + kind_name(e.k) + " " + e.text;
            break;
        }
    }
    if (true_count > n)
    {
        out += "\n  ...[" + std::to_string(true_count - n) + " older than the last " +
            std::to_string(n) + " not shown, cap " + std::to_string(kSinceMaxEntries) + "]";
    }
    return out;
}

inline std::uint64_t total_pushed()
{
    std::lock_guard<std::mutex> lock(detail::ring_mutex());
    return detail::issued();
}

} // namespace game_log_mirror
