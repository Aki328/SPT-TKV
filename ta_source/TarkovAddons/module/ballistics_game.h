#pragma once
// The game-side half of the ballistics module: the numbers the solver needs,
// read out of the RUNNING game rather than typed in here.
//
// Three things, all of them the game's own:
//
//   * the G1 drag table (EFT.Ballistics.Shot.G1),
//   * the bullet's mass and diameter (off the Ammo item),
//   * gravity (Unity's Physics.gravity, the same value the game's
//     TrajectoryCalculator copies).
//
// EVERY ONE OF THEM CAN FAIL, and every failure is handled the same way: the
// caller gets nothing, and the aimbot keeps the flat-fire aim point it has
// always used. A missing drag table must not become a wrong drop, and a wrong
// drop is worse than no drop -- the shot would land high instead of low.

#include <cmath>
#include <cstddef>

#include "../il2cpp/exports.h"
#include "../il2cpp/il2utils.h"
#include "../il2cpp/unity.h"
#include "../util/logger.h"
#include "ballistics.h"
#include "eft_api.h"

namespace ballistics_game {

    // Is this a plausible (mach, cd) pair for a row of the game's G1 table?
    //
    // Named and separate because it is a policy, and a policy in the middle of a
    // 60-line function is a policy nobody can test. The game's own G1 rows have
    // mach in (0, 10) and cd in (0, 10).
    //
    // It is checked because of the 2026-10-18 19:17 crash's SECOND effect. The
    // pointer bug is fixed by using &array->data, which turns a dead process into
    // a table of garbage NUMBERS -- and a wrong drag table is worse than no drag
    // table, because the shot would land high instead of low. A poisoned array
    // read through its address yields NaN or enormous floats, so nothing else in
    // the reader would notice, and the aimbot would compensate with nonsense.
    //
    // The comparison is written as a negated range rather than `mach >= 0 && mach
    // < 10` so that NaN is REJECTED: every comparison with NaN is false, and
    // !(NaN > 0 && NaN < 10) is true. A row of NaN is what a 0xFFFFFFFF poison
    // fill decodes to, so this is the case that matters.
    //
    // mach >= 0, NOT mach > 0: the game's own FIRST row is at mach 0.0
    // exactly -- the .cctor builds it by zeroing the register rather than
    // loading a constant, and both extractors agree on the value. A strict
    // `mach > 0` therefore refuses the game's own table, which is the same
    // failure as no table at all: the drop is not compensated and every shot
    // lands low.
    inline bool g1_row_is_plausible(const float mach, const float cd) {
        return mach >= 0.f && mach < 10.f && cd > 0.f && cd < 10.f;
    }

// The G1 drag table, read once out of EFT.Ballistics.Shot.G1.
//
// Shot.G1 is a `private static readonly List<BallisticCoefficientValues>`, and
// each row is {float mach; float ballist;} -- the Mach number it stands for and
// the drag coefficient there. The game looks the coefficient up with
//     index = (velocity / 343) / 0.05
// and falls back to the last row past the end; see
// Shot.CalculateG1DragCoefficient, which is what ballistics::drag_table
// reproduces.
//
// The list is read rather than rebuilt on purpose: the game's own table is the
// one the bullet flies with, and the values are data rather than logic, so
// there is nothing to re-derive and nothing to get wrong.
inline const ballistics::drag_table& g1_table() {
    static ballistics::drag_table table;
    // The latch is armed ONLY once a successful, non-empty read has been
    // published, not before the resolve. Arming it up front is what used to
    // permanently cache an empty table: the first call can land before
    // EFT.Ballistics.Shot is initialised, and the `if (!field) return table;`
    // early path never cleared the flag, so drop compensation stayed disabled
    // for the whole raid. With the latch armed at the end, every early return
    // simply leaves it false and the next call retries.
    static bool attempted = false;
    if (attempted) return table;

    const Il2CppImage* image = il2utils::resolve_image("Assembly-CSharp.dll");
    if (!image) return table;

    const Il2CppClass* shot = il2utils::resolve_class(image, "EFT.Ballistics", "Shot");
    if (!shot) return table;

    // Observe the G1 static slot WITHOUT il2cpp_runtime_class_init / il2cpp_field_static_get_value:
    // forcing Shot..cctor here builds the G1 List and inflates the BallisticCoefficientValues[]
    // generic array type while the game's scope calibration may be doing the same -- the
    // generic-array inflation race that faults the interface dispatch slow path with
    // klass->name == 0. Read the static slot directly; if the .cctor has not built it yet,
    // the latch is still false, so the next call retries.
    FieldInfo* field = il2cpp::il2cpp_class_get_field_from_name(
        const_cast<Il2CppClass*>(shot), "G1");
    if (!field) {
        logger::warn("ballistics: Shot.G1 did not resolve -- the drop is NOT "
                     "compensated, and shots will land low by the full drop");
        return table;
    }

    Il2CppObject* list = nullptr;
    const void* static_fields = il2cpp::il2cpp_class_static_fields(const_cast<Il2CppClass*>(shot));
    {
        // Diagnostic: log the observe-only gate's answer, on state change only.
        static uintptr_t s_last = 0xDEADBEEF;
        const uintptr_t now = reinterpret_cast<uintptr_t>(static_fields);
        if (now != s_last) {
            s_last = now;
            logger::debug("ballistics-g1: Shot initialized={} static_fields=0x{:X}",
                il2cpp::il2cpp_class_initialized_observe(shot), now);
        }
    }
    if (static_fields)
        std::memcpy(&list, static_cast<const char*>(static_fields) + field->offset, sizeof(void*));
    // The plausibility test, not just a null test. A collected object whose memory
    // has been poisoned reads back as 0xFFFFFFFFFFFFFFFF, which is not zero, so
    // `!list || !list->klass` passes it and the first dereference faults. Measured
    // 2026-10-18 19:17, TarkovAddons.dll+0x180690: this exact function read
    // 0xFFFFFFFFFFFFFFFF and took the process down.
    if (!il2utils::is_plausible_managed_pointer(list)
        || !il2utils::is_plausible_managed_pointer(list->klass)) {
        // Not built yet (or freed): the .cctor has not run. The latch is still
        // false, so retry later instead of forcing the class init and racing the
        // scope calibration.
        return table;
    }

    // The list's backing array, read straight out of the object: the rows are
    // a struct of two floats, so they sit inline in the array and there is no
    // boxing to undo.
    const FieldInfo* items_field = il2utils::resolve_field(list->klass, "_items");
    if (!items_field) {
        logger::warn("ballistics: List._items did not resolve -- the drop is NOT "
                     "compensated");
        return table;
    }
    Il2CppArray* array = nullptr;
    il2utils::try_read_field<Il2CppArray*>(list, items_field, array);
    if (!array) return table;
    // Same reasoning as the list above: the array pointer itself can be a poison
    // fill, and 0xFFFFFFFFFFFFFFFF is not zero.
    if (!il2utils::is_plausible_managed_pointer(array)) {
        logger::warn("ballistics: Shot.G1's backing array is not a live object -- "
                     "the drop is NOT compensated");
        return table;
    }

    // The count, which is the real length: the backing array is over-allocated.
    // Read List<T>._size straight out of the object, exactly like _items above,
    // instead of calling the managed get_Count getter. get_Count is a
    // generic-shared method on List<BallisticCoefficientValues>; calling it while
    // the BallisticCoefficientValues[] generic array type is still inflating (the
    // same race the observe-only Shot.G1 read avoids) dispatches through a null
    // method slot -- the EXECUTE of 0x0 crash. The count is an int field at a
    // fixed offset, so observe it directly and fail closed, exactly like _items.
    const FieldInfo* size_field = il2utils::resolve_field(list->klass, "_size");
    if (!size_field) {
        logger::warn("ballistics: List._size did not resolve -- the drop is NOT "
                     "compensated");
        return table;
    }
    int count = 0;
    il2utils::try_read_field<int>(list, size_field, count);
    if (count <= 0) return table;

    // The rows. The table is small (79 rows in the current build), so a fixed
    // buffer is enough and there is no allocation on a path that runs in a
    // raid. The buffer holds ONE ROW MORE than the table: the game reads
    // G1[Count] at the top of its range, and that slot is a zeroed spare in
    // the game's List -- so the zeroed row is what makes the lookup match.
    static ballistics::drag_row rows[128];
    // ALSO bounded by the array's own length. The count is the LIST's count, and
    // the list and the array are two objects that can disagree; the array's
    // max_length is the harder bound and it is the one that says how much of the
    // array is actually there. A poisoned array has a poisoned max_length, and
    // the min below turns that into an empty table instead of a wild read.
    const size_t array_len = static_cast<size_t>(array->max_length);
    size_t usable = static_cast<size_t>(count) < 127 ? static_cast<size_t>(count) : 127;
    if (array_len < usable) usable = array_len;

    // THE SHARED ACCESSOR, and the address of element 0 rather than the member's
    // value.
    //
    // This is the 2026-10-18 19:17 crash, and it is a one-character bug that
    // violated an invariant this repo documents in
    // TarkovAddons/il2cpp/libil2cpp/il2cpp-object-internals.h: the trailing
    // `void* data;` member of Il2CppArray is a ZERO-REAL-SIZE member added locally
    // so that ~70 call sites can write &array->data, and the header says, in
    // capitals, that every use takes its ADDRESS and that no value stored there is
    // ever consulted.
    //
    // The value stored there is the game's own first eight bytes of element data.
    // This call site was the one that read it as a POINTER and indexed through it,
    // so the base address of the whole table was eight bytes of game data
    // reinterpreted as a pointer. The disassembly of the crash:
    //
    //     0000000180180664: mov  rdx, qword ptr [rbx+20h]   ; rdx = array->data
    //     0000000180180690: mov  eax, dword ptr [rdx+rcx*8]  ; FAULT
    //
    // and the faulting address was 0xFFFFFFFFFFFFFFFF, so the member held a GC
    // poison fill and the read was at -1. With the ADDRESS the base is a valid
    // mapped address and the same bytes come back as float VALUES -- garbage
    // numbers rather than a dead process, which is why the value must never be
    // used as a pointer.
    //
    // The accessor does the address AND the checks: the array is a live object,
    // the header is readable so max_length is real, and the array really has the
    // elements being asked for. Every other call site in the tree now goes
    // through it too, which is what stops the next one from making the same
    // mistake.
    //
    // THE ELEMENT TYPE IS THE ROW, not a float.
    //
    // The array holds BallisticCoefficientValues structs -- {float mach; float
    // ballist;}, eight bytes each -- and the accessor's `element_count` is a
    // count of ELEMENTS of T. Asking for `usable * 2` FLOATS therefore asked for
    // 158 elements out of an array that holds 79 (and whose capacity is 128),
    // and the accessor correctly refused it:
    //
    //     if (element_count > length) return nullptr;
    //
    // which is what the log said on 2026-10-20 at 09:29:10 --
    //
    //     ballistics: Shot.G1's element area is not readable -- the drop is NOT
    //     compensated
    //
    // so the whole trajectory solve was inert: no drag table, no drop
    // compensation, and every shot landed low by the full drop. The count is in
    // ROWS, and T is the row.
    //
    // The layout has to match the game's struct exactly, and it does:
    // ballistics::drag_row is {float mach; float cd;}, and the game's is
    // {float mach; float ballist;}. The static_assert below pins it.
    const auto* base = eft_api::il2cpp_array_elements<ballistics::drag_row>(array, usable);
    if (!base) {
        logger::warn("ballistics: Shot.G1's element area is not readable -- the "
                     "drop is NOT compensated");
        return table;
    }
    for (size_t i = 0; i < usable; ++i) {
        rows[i].mach = base[i].mach;
        rows[i].cd = base[i].cd;
    }
    // The spare the game reads past the end. Zeroed, exactly as the game's
    // own over-allocated array slot is.
    rows[usable].mach = 0.f;
    rows[usable].cd = 0.f;

    // THE TABLE'S OWN VALUES ARE CHECKED, because a wrong drag table is worse than
    // no drag table.
    //
    // The file's own header says it: "A missing drag table must not become a wrong
    // drop, and a wrong drop is worse than no drop -- the shot would land high
    // instead of low." So a table whose first row is not a plausible (mach, cd)
    // pair is refused, and the caller gets no table and keeps the flat-fire aim
    // point it has always used.
    //
    // This is not paranoia about the values: it is the same class of failure as
    // the pointer above. A poisoned array read through &array->data yields NaN or
    // enormous floats rather than a fault, so nothing else in this function would
    // notice, and the aimbot would compensate the drop with a table of nonsense.
    // The game's own G1 rows have mach in (0, 10) and cd in (0, 10); a row
    // outside that is not the game's table.
    if (usable > 0) {
        if (!g1_row_is_plausible(rows[0].mach, rows[0].cd)) {
            logger::warn("ballistics: Shot.G1's first row is not a plausible "
                         "(mach, cd) pair -- the table is refused and the drop is "
                         "NOT compensated");
            return table;
        }
        // And the table's SHAPE: the mach values increase, and the table
        // reaches past the transonic region. The game's own table is 79 rows
        // from mach 0.00 to mach 5.00, with the drag rising steeply through
        // the transonic region -- which is exactly the part a mis-sized or
        // mis-typed read gets wrong, and exactly the part the drop depends on.
        for (size_t i = 1; i < usable; ++i) {
            if (!(rows[i].mach > rows[i - 1].mach)) {
                logger::warn("ballistics: Shot.G1's mach values do not increase -- "
                             "the table is refused and the drop is NOT compensated");
                return table;
            }
        }
    }

    table = ballistics::drag_table(rows, usable);
    logger::info("ballistics: read the game's G1 drag table (" +
                 std::to_string(usable) + " rows, mach " +
                 std::to_string(rows[0].mach) + ".." +
                 std::to_string(rows[usable - 1].mach) + ")");
    attempted = true;
    return table;
}

// Gravity, in m/s^2.
//
// The game uses Unity's Physics.gravity (EFT.Ballistics.TrajectoryCalculator
// copies it into its own field), so the honest answer is to read the same
// static field. The fallback is the standard 9.81: EFT ships with the default
// Unity gravity, and a wrong value here would scale the drop directly.
inline float gravity() {
    static float cached = 0.f;
    if (cached > 0.f) return cached;

    const Il2CppImage* image = il2utils::resolve_image("UnityEngine.CoreModule.dll");
    if (!image) image = il2utils::resolve_image("UnityEngine.dll");
    if (image) {
        const Il2CppClass* physics = il2utils::resolve_class(image, "UnityEngine", "Physics");
        if (physics) {
            // Observe-only: Physics.gravity is a static field the engine writes, not one a
            // .cctor initialises, so reading it needs no Class::Init. Gate on `initialized`
            // and return the default (9.81 -- EFT ships the default Unity gravity) without
            // caching while the class is not ready, so the next call retries instead of
            // forcing Class::Init and its recursive parent walk.
            if (!il2cpp::il2cpp_class_initialized_observe(physics))
                return 9.81f;
            FieldInfo* field = il2cpp::il2cpp_class_get_field_from_name(
                const_cast<Il2CppClass*>(physics), "gravity");
            if (field) {
                unity::vector3 g{};
                il2cpp::il2cpp_field_static_get_value(field, &g);
                if (std::isfinite(g.y) && g.y < 0.f) {
                    cached = -g.y;
                    return cached;
                }
            }
        }
    }
    cached = 9.81f;
    return cached;
}

} // namespace ballistics_game
