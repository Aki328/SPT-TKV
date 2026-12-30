// game_log_mirror's ring -- the properties the world-drop refusal line depends on.
//
// Included as the REAL header (../../TarkovAddons/module/game_log_mirror.h), not
// a transcription of it. That is the whole point of keeping that header free of
// IL2CPP, logger and windows.h: a checker that compares a copy proves nothing
// about the thing it copied, which is the defect this tree has already shipped
// three times (tools/README.md).
//
// What is being held:
//   1. `since()` after a mark reports what was pushed in between -- the property
//      the refusal line is built on, and the one a FIFO ring gets wrong once it
//      wraps.
//   2. It reports the TRUE count even past the print cap. A cap that silently
//      shortens the list would make a burst of errors look like one error.
//   3. It says "0 captured" rather than nothing. A refusal line with no
//      game-mirror lines on it is indistinguishable from a build with no mirror.
//   4. Newline collapsing: EFT's LogException carries a whole stack trace, and
//      the log is read with Select-String, so an entry spanning lines would be
//      split across greps no pattern spans.
//   5. Truncation states what it dropped. A 400-char clamp that silently eats
//      the rest reads as a short message.
//
// The negative control is the last case: a ring with no cap, asserted NOT to
// print the true count, so case 2 is shown to be able to fail.

#include "../../TarkovAddons/module/game_log_mirror.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const char* what)
{
    if (!cond)
    {
        std::printf("FAIL: %s\n", what);
        ++g_failures;
    }
    else
    {
        std::printf("ok  : %s\n", what);
    }
}

using game_log_mirror::kind;

// Pushes a numbered run. Deliberately a run rather than one call: the ring only
// becomes interesting once it has turned over.
void repeat_pushes(size_t n, kind k = kind::error)
{
    for (size_t i = 0; i < n; ++i)
        game_log_mirror::push(k, "msg" + std::to_string(i));
}

} // namespace

int main()
{
    using namespace game_log_mirror;

    // --- the empty case, which is the one the refusal line hits most ---------
    {
        const std::uint64_t m = mark();
        const std::string out = since(m);
        check(out.find("0 message(s) captured") != std::string::npos,
            "since() says 0 captured when nothing was pushed");
        check(!out.empty(),
            "since() is never an empty string, so its absence means the caller forgot to call it");
    }

    // --- captured_count() is the "did anything arrive?" gate -----------------
    //
    // since() always returns a non-empty string (it leads with the count line),
    // so a caller that gates the "broken entity" warning on since(seq).empty()
    // fires it on every drop. captured_count() is the predicate that returns the
    // true number without formatting, so the warning can fire only when the game
    // actually said something.
    {
        const std::uint64_t m = mark();
        check(captured_count(m) == 0,
            "captured_count() is 0 when nothing was pushed after the mark");
        push(kind::error, "first");
        push(kind::error, "second");
        check(captured_count(m) == 2,
            "captured_count() is the true count after pushes");
        const std::uint64_t m2 = mark();
        check(captured_count(m2) == 0,
            "a fresh mark resets captured_count() to 0");
        check(!since(m2).empty(),
            "and since() is still non-empty at 0 captured, which is why it cannot gate the warning itself");
    }

    // --- the ordinary case ---------------------------------------------------
    {
        const std::uint64_t m = mark();
        push(kind::error, "first");
        push(kind::exception_, "second");
        const std::string out = since(m);
        check(out.find("2 message(s) captured") != std::string::npos, "count is exact");
        check(out.find("ERR first") != std::string::npos, "entries carry their kind");
        check(out.find("EXC second") != std::string::npos, "entries carry their kind (exception)");
        check(out.find("first") < out.find("second"),
            "entries are in sequence order, oldest first");
    }

    // --- a mark EXCLUDES what came before it ---------------------------------
    {
        push(kind::error, "before the mark");
        const std::uint64_t m = mark();
        push(kind::error, "after the mark");
        const std::string out = since(m);
        check(out.find("1 message(s) captured") != std::string::npos, "the mark excludes earlier pushes");
        check(out.find("before the mark") == std::string::npos, "pre-mark text is not reported");
        check(out.find("after the mark") != std::string::npos, "post-mark text is reported");
    }

    // --- wrap-around: more pushes than the ring holds ------------------------
    //
    // This is the case a FIFO buffer without the sequence number gets wrong: the
    // 64 slots have all turned over, and only the newest are still there. It is
    // also where the FIRST version of since() reported a count taken from the
    // slots, so 84 messages read as "64 captured" -- a count that saturates
    // silently at the ring size is a lie shaped like a measurement.
    {
        const std::uint64_t m = mark();
        repeat_pushes(kRingCapacity + 20);
        const std::string out = since(m);
        check(out.find(std::to_string(kRingCapacity + 20) + " message(s) captured") != std::string::npos,
            "count stays TRUE after the ring has wrapped (it does not saturate at the ring size)");
        check(out.find("were overwritten before you asked") != std::string::npos,
            "and the report says the oldest were dropped");
        check(out.find("msg63") == std::string::npos,
            "the overwritten oldest entry is gone rather than reported twice");
        // The NEWEST are what get printed -- a refusal wants the message the
        // game emitted last, not the oldest thing still in the window.
        check(out.find("msg83") != std::string::npos, "the newest entry is printed");
        check(out.find("msg44") == std::string::npos,
            "the window starts at the newest end, so the old half is not what is printed");
    }

    // --- the print cap truncates the LIST but never the COUNT ----------------
    {
        const std::uint64_t m = mark();
        repeat_pushes(kSinceMaxEntries + 5);
        const std::string out = since(m);
        check(out.find(std::to_string(kSinceMaxEntries + 5) + " message(s) captured") != std::string::npos,
            "a list past the cap still reports the true count");
        check(out.find("older than the last") != std::string::npos, "the cap says that it truncated");
    }

    // --- newline collapsing keeps one entry on one line ----------------------
    {
        const std::uint64_t m = mark();
        push(kind::exception_, "head\n  at FrameOne\n  at FrameTwo\n\n  at FrameThree");
        const std::string out = since(m);
        check(out.find('\n') != std::string::npos, "the report itself is multi-line (so it is a block)");
        // Exactly one newline: the one that introduces the single entry. Any more
        // came from the payload.
        size_t newlines = 0;
        for (const char c : out)
            if (c == '\n')
                ++newlines;
        check(newlines == 1,
            "a multi-line payload is collapsed onto a single entry line");
        check(out.find("head|") != std::string::npos, "frames survive, separated by '|'");
        check(out.find("at FrameThree") != std::string::npos, "the last frame is not dropped");
    }

    // --- truncation states what it dropped ------------------------------------
    {
        const std::uint64_t m = mark();
        push(kind::exception_, std::string(kMaxEntryChars + 250, 'x'));
        const std::string out = since(m);
        check(out.find("chars dropped") != std::string::npos, "a clamped message says so");
        check(out.find("+250 chars dropped") != std::string::npos, "and says how much");
    }

    // --- NEGATIVE CONTROL ----------------------------------------------------
    //
    // The cap that does NOT report the true count, compiled and asserted not to
    // have case 2's property. Without this, case 2 is a test that could pass for
    // the wrong reason -- e.g. if `since()` had grown to print an inner loop's
    // iteration count instead of the ring's.
    {
        struct naive_ring
        {
            std::vector<std::string> v;
            void push(const std::string& s) { v.push_back(s); }
            std::string since() const
            {
                std::string out = std::to_string(v.size() < kSinceMaxEntries ? v.size() : kSinceMaxEntries) +
                    " message(s) captured";
                for (std::size_t i = 0; i < v.size() && i < kSinceMaxEntries; ++i)
                    out += "\n  " + v[i];
                return out;
            }
        };
        naive_ring naive;
        for (size_t i = 0; i < kSinceMaxEntries + 5; ++i)
            naive.push("msg" + std::to_string(i));
        check(naive.since().find(std::to_string(kSinceMaxEntries + 5) + " message(s) captured") ==
                std::string::npos,
            "NEGATIVE CONTROL: a count taken from the printed list is NOT the true count");
    }

    if (g_failures)
    {
        std::printf("\n%d check(s) FAILED\n", g_failures);
        return 1;
    }
    std::printf("\nall checks passed\n");
    return 0;
}
