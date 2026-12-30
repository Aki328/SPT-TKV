#include "common.h"
#include "SeasonalPerksModule.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <string>

#include "../../gui/menu/imgui_addons.h"
#include "../../il2cpp/il2utils.h"
#include "../../util/i18n.h"
#include "../../util/logger.h"
#include "../eft_api.h"
#include "../game_state.h"
#include "../../util/thread_local_store.h"

// Everything that has to be reached from the two detours lives here. The
// detours are called on the game thread, and so is gameworld_update, which is
// where the local state and the readout are refreshed -- so the plain fields
// below need no atomic. The ones the RENDER thread also writes through a
// toggle are the atomics owned by PublishedCheckboxValue, and local_state is
// atomic because the detours read it unconditionally while the module writes
// it.
namespace seasonal_perks_detail
{
    // EPerkRuntimeStatId IS ONE BYTE, and the detour has to say so. The
    // generated signature takes it as `uint8_t`:
    //
    //   EFT_NumericPerkRuntimeValue_o* EFT_PerkRuntimeState__GetNumericValue(
    //       EFT_PerkRuntimeState_o* __this, uint8_t valueId, const MethodInfo*);
    //
    // and every caller sets only DL -- ActiveHealthController's
    // get_EnergyDrainMultiplier is `mov dl,1`, the getter itself is
    // `movzx ebx,dl`. Windows x64 leaves the upper 24 bits of EDX undefined for
    // a sub-32-bit argument, so an `int id` reads bits nobody wrote: a caller
    // whose RDX happened to hold anything at all made `id >= 22` true and the
    // override was skipped. That is why every checked perk did nothing until
    // 2026-11-09, while the card kept reporting values it never wrote.
    //
    // The width is also GATED at install (valid_getter): the method is
    // resolved by name and arity, and a build that changed the enum's
    // underlying type must fail loudly here rather than silently detour with
    // the wrong idea of `id`.
    using get_value_t = Il2CppObject* (*)(Il2CppObject*, std::uint8_t, const MethodInfo*);
    using build_aggregate_t = void (*)(Il2CppObject*, const MethodInfo*);

    std::atomic<bool> apply_bushborne{false};
    std::atomic<bool> apply_sprinter{false};
    std::atomic<bool> apply_third_leg{false};
    std::atomic<bool> apply_marathon{false};
    std::atomic<bool> apply_exhaustion{false};
    std::atomic<bool> apply_youth{false};
    std::atomic<bool> apply_thrombophilia{false};
    std::atomic<bool> apply_hemophilia{false};
    std::atomic<bool> apply_polyphagia{false};
    std::atomic<bool> apply_chronic_fatigue{false};
    std::atomic<bool> apply_hypodipsia{false};
    std::atomic<bool> apply_polydipsia{false};
    std::atomic<bool> apply_sturdy_bones{false};
    std::atomic<bool> apply_osteoporosis{false};
    std::atomic<bool> apply_dr_jekyll{false};
    std::atomic<bool> apply_safecracker{false};

    // The ONE runtime state whose reads are overridden: the local player's.
    // Compared by pointer only, so a stale value after a raid cannot be
    // dereferenced -- and the detours also require is_in_raid, which the raid
    // end event clears before the world is torn down.
    std::atomic<Il2CppObject*> local_state{nullptr};

    const Il2CppClass* state_class = nullptr;
    const Il2CppClass* numeric_class = nullptr;
    const Il2CppClass* bool_class = nullptr;
    const Il2CppClass* manager_class = nullptr;
    const Il2CppClass* profile_class = nullptr;
    const Il2CppClass* stat_id_class = nullptr;

    FieldInfo* values_field = nullptr;
    FieldInfo* numeric_value_field = nullptr;
    FieldInfo* numeric_default_field = nullptr;
    FieldInfo* bool_value_field = nullptr;
    FieldInfo* bool_default_field = nullptr;
    FieldInfo* profile_perks_field = nullptr;
    FieldInfo* manager_state_field = nullptr;
    FieldInfo* manager_common_field = nullptr;
    FieldInfo* manager_personal_field = nullptr;
    FieldInfo* on_changed_field = nullptr;

    const MethodInfo* build_method = nullptr;

    get_value_t original_numeric = nullptr;
    get_value_t original_bool = nullptr;

    // Game-thread only. True while the game's own aggregate is being rebuilt:
    // the effect classes read the very stats this module overrides, so an
    // override during the rebuild would feed the effect a neutral value and
    // corrupt the aggregate it is computing.
    ThreadLocalBox<bool> rebuilding;

    enum class rule_kind : std::uint8_t
    {
        multiply,
        offset,
        flag,
    };

    // One row per (perk, stat) pair. The value is the perk's own effect, from
    // the official wiki's Seasons page: a multiplier for everything that is
    // expressed as a percentage, a flat offset for the two capacity statistics
    // (the wiki states them in stamina points), and `flag` for the one boolean.
    // Several rows share a perk because it touches several statistics (Youth)
    // and several share a statistic because the clients' aggregate composes
    // them (Sprinter and Third Leg on run speed).
    struct stat_rule
    {
        std::uint8_t stat;
        rule_kind kind;
        float value;
        const std::atomic<bool>* enabled;
    };

    const stat_rule k_rules[] = {
        { 13, rule_kind::multiply, 0.25f, &apply_bushborne },      // noise
        { 14, rule_kind::multiply, 0.25f, &apply_bushborne },      // slowdown
        { 12, rule_kind::multiply, 1.05f, &apply_sprinter },
        { 12, rule_kind::multiply, 0.99f, &apply_third_leg },
        { 7, rule_kind::multiply, 0.80f, &apply_marathon },
        { 21, rule_kind::multiply, 0.80f, &apply_marathon },
        { 8, rule_kind::multiply, 0.80f, &apply_exhaustion },
        { 9, rule_kind::multiply, 0.80f, &apply_exhaustion },
        { 10, rule_kind::offset, -10.f, &apply_exhaustion },
        { 11, rule_kind::offset, -10.f, &apply_exhaustion },
        { 1, rule_kind::multiply, 0.80f, &apply_youth },           // energy drain
        { 10, rule_kind::offset, 10.f, &apply_youth },             // capacity
        { 11, rule_kind::offset, 10.f, &apply_youth },             // hands capacity
        { 3, rule_kind::multiply, 0.75f, &apply_thrombophilia },
        { 3, rule_kind::multiply, 1.25f, &apply_hemophilia },
        { 1, rule_kind::multiply, 0.80f, &apply_polyphagia },
        { 1, rule_kind::multiply, 1.20f, &apply_chronic_fatigue },
        { 2, rule_kind::multiply, 0.80f, &apply_hypodipsia },
        { 2, rule_kind::multiply, 1.15f, &apply_polydipsia },
        { 4, rule_kind::multiply, 0.75f, &apply_sturdy_bones },    // fracture
        { 6, rule_kind::multiply, 0.80f, &apply_sturdy_bones },    // fall damage
        { 4, rule_kind::multiply, 1.25f, &apply_osteoporosis },    // fracture
        { 6, rule_kind::multiply, 1.20f, &apply_osteoporosis },    // fall damage
        { 5, rule_kind::flag, 1.f, &apply_dr_jekyll },
        { 16, rule_kind::multiply, 0.75f, &apply_safecracker },
    };

    constexpr std::size_t k_rule_count = sizeof(k_rules) / sizeof(k_rules[0]);

    // Checkbox order, used only to tell "the checked set changed" from "it did
    // not" when deciding whether to recompute the aggregate.
    const std::atomic<bool>* const k_toggles[] = {
        &apply_bushborne, &apply_sprinter, &apply_third_leg, &apply_marathon,
        &apply_exhaustion, &apply_youth, &apply_thrombophilia, &apply_hemophilia,
        &apply_polyphagia, &apply_chronic_fatigue, &apply_hypodipsia, &apply_polydipsia,
        &apply_sturdy_bones, &apply_osteoporosis, &apply_dr_jekyll, &apply_safecracker,
    };

    constexpr std::size_t k_toggle_count = sizeof(k_toggles) / sizeof(k_toggles[0]);

    // Checkbox order, matching k_toggles. For the debug readout only.
    const char* const k_perk_names[] = {
        "Bushborne", "Sprinter", "Third Leg", "Marathon Runner",
        "Exhaustion", "Youth", "Thrombophilia", "Hemophilia",
        "Polyphagia", "Chronic Fatigue", "Hypodipsia", "Polydipsia",
        "Sturdy Bones", "Osteoporosis", "Dr. Jekyll", "Safecracker",
    };

    std::uint32_t enabled_bits()
    {
        std::uint32_t bits = 0;
        for (std::size_t i = 0; i < k_toggle_count; ++i)
            if (k_toggles[i]->load(std::memory_order_relaxed))
                bits |= 1u << static_cast<unsigned>(i);
        return bits;
    }

    // True when at least one checked perk touches `id`. The hook asks this
    // before doing anything else, so an unchecked stat costs one pass over 25
    // rows and no write.
    bool any_rule(const int id)
    {
        for (std::size_t i = 0; i < k_rule_count; ++i)
            if (k_rules[i].stat == id && k_rules[i].enabled->load(std::memory_order_relaxed))
                return true;
        return false;
    }

    // The stat as the checked set defines it. Derived from the entry's own
    // DefaultValue, never from its current Value: Value accumulates, so
    // multiplying it on every read would compound without bound, and after the
    // aggregate has been rebuilt Value already holds the profile's real result.
    float forced_number(const int id, const float base)
    {
        float value = base;
        for (std::size_t i = 0; i < k_rule_count; ++i) {
            const stat_rule& rule = k_rules[i];
            if (rule.stat != id || !rule.enabled->load(std::memory_order_relaxed))
                continue;
            if (rule.kind == rule_kind::multiply)
                value *= rule.value;
            else if (rule.kind == rule_kind::offset)
                value += rule.value;
        }
        return value;
    }

    template <typename T>
    T read_field(Il2CppObject* object, const FieldInfo* field)
    {
        if (!object || !field || field->offset <= 0) return T{};
        return *reinterpret_cast<T*>(reinterpret_cast<std::uintptr_t>(object) + field->offset);
    }

    template <typename T>
    void write_field(Il2CppObject* object, const FieldInfo* field, const T value)
    {
        if (!object || !field) return;
        il2utils::try_write_field(object, field, value);  // ABI-ATTR(D): resolve_field()->offset write — hardened via try_write_field
    }

    // System.Collections.Generic.List<T>.get_Count. The manager keeps its
    // active perks in two lists, and their counts are the card's only honest
    // statement about "which perks are active" -- the ids themselves add no
    // information this build can resolve to a name.
    int list_count(Il2CppObject* list)
    {
        if (!list) return 0;
        return Il2CppObjectInstance(list).call_or<int>("get_Count", 0, 0);
    }

    // One override decision, in one place, for both element shapes. The entry
    // is the object the game's own getter just returned, so its class is the
    // shape the caller will read.
    void apply(Il2CppObject* self, Il2CppObject* value, const int id, const bool is_bool)
    {
        if (!value || rebuilding) return;
        if (!game_state::is_in_raid) return;
        if (self != local_state.load(std::memory_order_relaxed)) return;
        if (id < 0 || id >= SeasonalPerksModule::k_stat_count) return;
        if (!any_rule(id)) return;

        if (is_bool)
        {
            if (value->klass != bool_class) return;
            if (!read_field<bool>(value, bool_value_field))
                write_field(value, bool_value_field, true);
            return;
        }

        if (value->klass != numeric_class) return;
        const float target = forced_number(id, read_field<float>(value, numeric_default_field));
        // Exact comparison on purpose: the target is built from the entry's own
        // DefaultValue and the wiki's exact factors, so "differs" is not a
        // tolerance question. A tolerance would also hide a perk whose effect
        // is smaller than the tolerance.
        if (read_field<float>(value, numeric_value_field) != target)
            write_field(value, numeric_value_field, target);
    }

    Il2CppObject* hook_numeric(Il2CppObject* self, const std::uint8_t id, const MethodInfo* method)
    {
        Il2CppObject* value = original_numeric(self, id, method);
        apply(self, value, id, false);
        return value;
    }

    Il2CppObject* hook_bool(Il2CppObject* self, const std::uint8_t id, const MethodInfo* method)
    {
        Il2CppObject* value = original_bool(self, id, method);
        apply(self, value, id, true);
        return value;
    }

    // Write every checked statistic into the state's own Values array.
    //
    // The getter hooks cannot be the only write path, because several
    // consumers take a copy when they are notified and never read again:
    // Physical copies stats 7 and 21 into Stamina.ConsumptionMultiplier, dirties
    // the capacity Compute<float> objects for 8-11, and MovementContext
    // re-caches the run-speed curve -- all inside OnPerksChanged. Those copies
    // are made during the notification, so the values have to be in the entries
    // BEFORE it, whether or not anything called the getter in between.
    void apply_all(Il2CppObject* state)
    {
        if (!state || !values_field) return;
        Il2CppObject* values = read_field<Il2CppObject*>(state, values_field);
        const auto entries = eft_api::il2cpp_array_range<Il2CppObject*>(
            reinterpret_cast<Il2CppArray*>(values), SeasonalPerksModule::k_stat_count);
        // The RULES are walked, not the array: a statistic no checked perk
        // touches must keep the aggregate the game computed for it.
        for (std::size_t i = 0; i < k_rule_count; ++i) {
            const stat_rule& rule = k_rules[i];
            if (!rule.enabled->load(std::memory_order_relaxed)) continue;
            const std::size_t id = rule.stat;
            if (id >= SeasonalPerksModule::k_stat_count) continue;
            Il2CppObject* entry = entries[id];
            if (!entry || !entry->klass) continue;
            apply(state, entry, static_cast<int>(id), entry->klass == bool_class);
        }
    }

    // Fire the manager's own perk-changed event. This is the second half of
    // PerkManager.Refresh, whose body is BuildAggregateState() followed by
    // `OnChanged?.Invoke()`, and it is called separately because the rebuild
    // must come BEFORE the overrides are written (it resets every entry) while
    // the notification must come AFTER (consumers read their copy then).
    //
    // It goes through the delegate's Invoke because that is what the game's own
    // call compiles to: GameAssembly 0x18067ACC0 loads invoke_impl, method and
    // invoke_impl_this off the delegate and jumps -- including the multicast
    // case, where invoke_impl is the list-walking stub.
    void notify(Il2CppObject* manager)
    {
        if (!manager || !on_changed_field) return;
        Il2CppObject* handler = read_field<Il2CppObject*>(manager, on_changed_field);
        if (!handler) return;
        Il2CppObjectInstance(handler).call_or_void<void (*)(Il2CppObject*)>("Invoke", 0);
    }

    // Rebuild the game's aggregate from its own inputs. Called with the
    // override suppressed for the duration, so every effect starts from the
    // real defaults: unchecking a perk has to restore the profile's values
    // instead of leaving a forced one behind. Both GetNumericValue and
    // GetBoolValue are called by the effect classes, which is why `rebuilding`
    // exists.
    void rebuild(Il2CppObject* manager)
    {
        if (!manager || !build_method || !build_method->methodPointer) return;
        rebuilding = true;
        reinterpret_cast<build_aggregate_t>(build_method->methodPointer)(manager, build_method);
        rebuilding = false;
    }

    // Rebuild, write, notify -- in that order. Called when the local state is
    // first seen with something checked, and whenever the checked set changes.
    //
    // The order is the contract. The rebuild resets every entry to its default,
    // so a write before it is lost; and the consumers take their copies DURING
    // the notification, so a write after it reaches nothing. Neither half alone
    // makes a cached statistic (stamina consumption, capacity, run speed) move.
    void refresh(Il2CppObject* manager, Il2CppObject* state)
    {
        rebuild(manager);
        apply_all(state);
        notify(manager);
    }

    // The stat id is a byte-backed ENUM, and an enum is a VALUETYPE in the
    // metadata signature. The generated `uint8_t valueId` is the codegen
    // lowering the enum to its underlying type -- that is the ABI the detour
    // matches, NOT the parameter's Il2CppType. Demanding IL2CPP_TYPE_U1 on the
    // parameter itself can never hold for an enum: that refused every install
    // (2026-11-13).
    //
    // The one-byte guarantee is read off the enum's OWN value__ field, whose
    // Il2CppType IS the underlying type. NOT off the class's actualSize: this
    // runtime's size-init stamps actualSize = 0x11 on every valuetype -- a
    // marker, not a width (measured 2026-11-18 on build 1.3.0.2.48779:
    // GameAssembly.dll 0x5D4110 `mov edi,11h; mov [klass+100h],edi`, guarded
    // by the byval_arg valuetype bit; EPerkRuntimeStatId logged actualSize=17
    // with size_inited=1). An actualSize == 1 gate therefore refused every
    // install on this build, at startup AND at the hideout-open retry.
    bool stat_id_is_byte(const Il2CppType* type)
    {
        if (!type || type->byref || type->type != IL2CPP_TYPE_VALUETYPE) return false;
        if (!stat_id_class || !stat_id_class->enumtype) return false;
        const FieldInfo* underlying = il2utils::resolve_field(stat_id_class, "value__");
        return underlying && underlying->type && !underlying->type->byref
            && underlying->type->type == IL2CPP_TYPE_U1;
    }

    bool valid_getter(const MethodInfo* method, const Il2CppClass* owner)
    {
        // `id` is the method's ONLY parameter and the detour's ABI must match
        // the caller's; stat_id_is_byte is why the width is read off the enum
        // class rather than the parameter's signature type.
        return method && method->klass == owner && method->methodPointer
            && !(method->flags & 0x10) && method->parameters_count == 1
            && method->parameters && method->parameters[0]
            && stat_id_is_byte(method->parameters[0])
            && method->return_type && !method->return_type->byref
            && method->return_type->type == IL2CPP_TYPE_CLASS;
    }

    // One-time install diagnostic: names every conjunct of the getter gate and
    // the raw values behind it, so a refused install says WHICH check failed
    // instead of "fields or getters do not match". Added 2026-11-18 after the
    // gate kept refusing on build 1.3.0.2.48779 with every name and arity
    // measured present -- the failing conjunct is a runtime value no static
    // dump can show. Init-time only; never on a per-frame path.
    std::string describe_getter(const MethodInfo* method, const Il2CppClass* owner)
    {
        if (!method) return "method=null";
        std::string s = std::string("klass=") + (method->klass == owner ? "owner" : "OTHER")
            + " ptr=" + (method->methodPointer ? "y" : "n")
            + " flags=0x" + ([&] { char b[16]; std::snprintf(b, sizeof(b), "%x", method->flags); return std::string(b); }())
            + " argc=" + std::to_string(method->parameters_count);
        if (!method->parameters || !method->parameters[0]) {
            s += " params=null";
        } else {
            const Il2CppType* p = method->parameters[0];
            s += " p0.type=0x" + ([&] { char b[16]; std::snprintf(b, sizeof(b), "%x", static_cast<unsigned>(p->type)); return std::string(b); }())
                + " byref=" + std::to_string(static_cast<unsigned>(p->byref));
        }
        s += " ret=";
        if (!method->return_type) s += "null";
        else s += "0x" + ([&] { char b[16]; std::snprintf(b, sizeof(b), "%x", static_cast<unsigned>(method->return_type->type)); return std::string(b); }())
            + std::string(" byref=") + std::to_string(static_cast<unsigned>(method->return_type->byref));
        s += " statid_class=";
        if (!stat_id_class) s += "null";
        else {
            const FieldInfo* underlying = il2utils::resolve_field(stat_id_class, "value__");
            s += std::string("enum=") + std::to_string(static_cast<unsigned>(stat_id_class->enumtype))
                + " actualSize=" + std::to_string(stat_id_class->actualSize)
                + " size_inited=" + std::to_string(static_cast<unsigned>(stat_id_class->size_inited))
                + " value__=";
            if (!underlying || !underlying->type) s += "null";
            else s += "0x" + ([&] { char b[16]; std::snprintf(b, sizeof(b), "%x", static_cast<unsigned>(underlying->type->type)); return std::string(b); }());
        }
        return s;
    }

    bool valid_build(const MethodInfo* method, const Il2CppClass* owner)
    {
        return method && method->klass == owner && method->methodPointer
            && !(method->flags & 0x10) && method->parameters_count == 0
            && method->return_type && !method->return_type->byref
            && method->return_type->type == IL2CPP_TYPE_VOID;
    }

    const char* stat_name(const int id)
    {
        // Indexed by EFT.EPerkRuntimeStatId. Named after the perk that sets the
        // stat wherever one of the season-one personal modifiers does, so the
        // readout speaks the same language as the checkboxes; a stat no perk
        // uses keeps its enum name and says why there is no control for it.
        static constexpr const char* names[SeasonalPerksModule::k_stat_count] = {
            "PmcExperienceMultiplier (server)", "Energy drain (Polyphagia / Chronic Fatigue / Youth)",
            "Hydration drain (Hypodipsia / Polydipsia)", "Bleeding chance (Thrombophilia / Hemophilia)",
            "Fracture chance (Sturdy Bones / Osteoporosis)", "Persistent fresh wounds (Dr. Jekyll)",
            "Fall damage (Sturdy Bones / Osteoporosis)", "Stamina drain (Marathon Runner)",
            "Stamina recovery (Exhaustion)", "Hands stamina recovery (Exhaustion)",
            "Stamina capacity (Exhaustion / Youth)", "Hands stamina capacity (Exhaustion / Youth)",
            "Run speed (Sprinter / Third Leg)", "Bush noise (Bushborne)", "Bush slowdown (Bushborne)",
            "BoltReloadTimeMultiplier (no perk)", "Mechanical key usage (Safecracker)",
            "ElectronicKeyUsageChanceMultiplier (no perk)", "RagfairTraderOffersOnly (server)",
            "DisableInsurance (server)", "CraftTimeMultiplier (server)",
            "Hands stamina drain (Marathon Runner)",
        };
        return id >= 0 && id < SeasonalPerksModule::k_stat_count ? names[id] : "?";
    }

    std::string float_text(const float value)
    {
        char buffer[32];
        std::snprintf(buffer, sizeof(buffer), "%.3f", static_cast<double>(value));
        return buffer;
    }
}

SeasonalPerksModule::SeasonalPerksModule()
    : Module("Seasonal Perks", ProfileEditor, "seasonal_perks_mod"),
      apply_bushborne_cb_(conf(new PublishedCheckboxValue(false, "seasonal_perks_bushborne_cb",
          seasonal_perks_detail::apply_bushborne))),
      apply_sprinter_cb_(conf(new PublishedCheckboxValue(false, "seasonal_perks_sprinter_cb",
          seasonal_perks_detail::apply_sprinter))),
      apply_third_leg_cb_(conf(new PublishedCheckboxValue(false, "seasonal_perks_third_leg_cb",
          seasonal_perks_detail::apply_third_leg))),
      apply_marathon_cb_(conf(new PublishedCheckboxValue(false, "seasonal_perks_marathon_cb",
          seasonal_perks_detail::apply_marathon))),
      apply_exhaustion_cb_(conf(new PublishedCheckboxValue(false, "seasonal_perks_exhaustion_cb",
          seasonal_perks_detail::apply_exhaustion))),
      apply_youth_cb_(conf(new PublishedCheckboxValue(false, "seasonal_perks_youth_cb",
          seasonal_perks_detail::apply_youth))),
      apply_thrombophilia_cb_(conf(new PublishedCheckboxValue(false, "seasonal_perks_thrombophilia_cb",
          seasonal_perks_detail::apply_thrombophilia))),
      apply_hemophilia_cb_(conf(new PublishedCheckboxValue(false, "seasonal_perks_hemophilia_cb",
          seasonal_perks_detail::apply_hemophilia))),
      apply_polyphagia_cb_(conf(new PublishedCheckboxValue(false, "seasonal_perks_polyphagia_cb",
          seasonal_perks_detail::apply_polyphagia))),
      apply_chronic_fatigue_cb_(conf(new PublishedCheckboxValue(false,
          "seasonal_perks_chronic_fatigue_cb", seasonal_perks_detail::apply_chronic_fatigue))),
      apply_hypodipsia_cb_(conf(new PublishedCheckboxValue(false, "seasonal_perks_hypodipsia_cb",
          seasonal_perks_detail::apply_hypodipsia))),
      apply_polydipsia_cb_(conf(new PublishedCheckboxValue(false, "seasonal_perks_polydipsia_cb",
          seasonal_perks_detail::apply_polydipsia))),
      apply_sturdy_bones_cb_(conf(new PublishedCheckboxValue(false, "seasonal_perks_sturdy_bones_cb",
          seasonal_perks_detail::apply_sturdy_bones))),
      apply_osteoporosis_cb_(conf(new PublishedCheckboxValue(false, "seasonal_perks_osteoporosis_cb",
          seasonal_perks_detail::apply_osteoporosis))),
      apply_dr_jekyll_cb_(conf(new PublishedCheckboxValue(false, "seasonal_perks_dr_jekyll_cb",
          seasonal_perks_detail::apply_dr_jekyll))),
      apply_safecracker_cb_(conf(new PublishedCheckboxValue(false, "seasonal_perks_safecracker_cb",
          seasonal_perks_detail::apply_safecracker))),
      status_info_(conf(new InfoDrawValue([this] { draw_status(); }, "seasonal_perks_info"))) {
    apply_bushborne_cb_->set_tooltip("seasonal_perks_bushborne_tip");
    apply_sprinter_cb_->set_tooltip("seasonal_perks_sprinter_tip");
    apply_third_leg_cb_->set_tooltip("seasonal_perks_third_leg_tip");
    apply_marathon_cb_->set_tooltip("seasonal_perks_marathon_tip");
    apply_exhaustion_cb_->set_tooltip("seasonal_perks_exhaustion_tip");
    apply_youth_cb_->set_tooltip("seasonal_perks_youth_tip");
    apply_thrombophilia_cb_->set_tooltip("seasonal_perks_thrombophilia_tip");
    apply_hemophilia_cb_->set_tooltip("seasonal_perks_hemophilia_tip");
    apply_polyphagia_cb_->set_tooltip("seasonal_perks_polyphagia_tip");
    apply_chronic_fatigue_cb_->set_tooltip("seasonal_perks_chronic_fatigue_tip");
    apply_hypodipsia_cb_->set_tooltip("seasonal_perks_hypodipsia_tip");
    apply_polydipsia_cb_->set_tooltip("seasonal_perks_polydipsia_tip");
    apply_sturdy_bones_cb_->set_tooltip("seasonal_perks_sturdy_bones_tip");
    apply_osteoporosis_cb_->set_tooltip("seasonal_perks_osteoporosis_tip");
    apply_dr_jekyll_cb_->set_tooltip("seasonal_perks_dr_jekyll_tip");
    apply_safecracker_cb_->set_tooltip("seasonal_perks_safecracker_tip");
}

// Returns whether the hooks are installed. Called once at init and again when
// the hideout first opens: the startup attempt can meet perk classes the game
// has not initialized yet, and the hideout is a moment they are demonstrably
// live (the profile's PerkManager is in use there).
bool SeasonalPerksModule::try_install() {
    using namespace seasonal_perks_detail;

    const Il2CppImage* image = il2utils::resolve_image("Assembly-CSharp.dll");
    if (!image) {
        logger::warn("seasonal perks: Assembly-CSharp.dll did not resolve; the card is not installed");
        return false;
    }

    state_class = il2utils::resolve_class(image, "EFT", "PerkRuntimeState");
    numeric_class = il2utils::resolve_class(image, "EFT", "NumericPerkRuntimeValue");
    bool_class = il2utils::resolve_class(image, "EFT", "BoolPerkRuntimeValue");
    manager_class = il2utils::resolve_class(image, "EFT", "PerkManager");
    profile_class = il2utils::resolve_class(image, "EFT", "Profile");
    stat_id_class = il2utils::resolve_class(image, "EFT", "EPerkRuntimeStatId");
    if (!state_class || !numeric_class || !bool_class || !manager_class || !profile_class
        || !stat_id_class) {
        logger::warn("seasonal perks: the perk type set did not resolve; the card is not installed");
        return false;
    }
    // Observe-only: do NOT force Class::Init here -- that races the game's own
    // lazy class init (the stall/crash the observe-only reads elsewhere avoid).
    // The width gate (stat_id_is_byte) reads the enum's value__ field, which only
    // exists once the class's fields are set up; require the game to have
    // initialised the enum instead of priming it, and refuse the install otherwise.
    // try_install is re-invoked on the hideout-open edge, when the perk classes are
    // demonstrably live, so this retries instead of forcing.
    if (!il2cpp::il2cpp_class_initialized_observe(stat_id_class))
    {
        logger::warn("seasonal perks: EPerkRuntimeStatId is not initialised yet; "
                     "the card is not installed (retrying at hideout)");
        return false;
    }

    // Resolved by name, never by offset: the offsets in docs/SEASONAL_PERKS.md
    // are evidence about this build, not an interface.
    values_field = il2utils::resolve_field(state_class, "Values");
    numeric_value_field = il2utils::resolve_field(numeric_class, "Value");
    numeric_default_field = il2utils::resolve_field(numeric_class, "DefaultValue");
    bool_value_field = il2utils::resolve_field(bool_class, "Value");
    bool_default_field = il2utils::resolve_field(bool_class, "DefaultValue");
    profile_perks_field = il2utils::resolve_field(profile_class, "Perks");
    manager_state_field = il2utils::resolve_field(manager_class, "_runtimeState");
    manager_common_field = il2utils::resolve_field(manager_class, "_activeCommonPerks");
    manager_personal_field = il2utils::resolve_field(manager_class, "_activePersonalPerks");
    on_changed_field = il2utils::resolve_field(manager_class, "OnChanged");

    const MethodInfo* numeric_method = il2utils::resolve_method(state_class, "GetNumericValue", 1);
    const MethodInfo* bool_method = il2utils::resolve_method(state_class, "GetBoolValue", 1);
    build_method = il2utils::resolve_method(manager_class, "BuildAggregateState", 0);

    const bool fields_ready = values_field && numeric_value_field && numeric_default_field
        && bool_value_field && bool_default_field && profile_perks_field
        && manager_state_field && manager_common_field && manager_personal_field
        && on_changed_field;
    if (!fields_ready || !valid_getter(numeric_method, state_class)
        || !valid_getter(bool_method, state_class) || !valid_build(build_method, manager_class)) {
        std::string missing;
        auto need = [&missing](const void* p, const char* name) {
            if (!p) { missing += name; missing += ' '; }
        };
        need(values_field, "Values"); need(numeric_value_field, "Numeric.Value");
        need(numeric_default_field, "Numeric.DefaultValue"); need(bool_value_field, "Bool.Value");
        need(bool_default_field, "Bool.DefaultValue"); need(profile_perks_field, "Profile.Perks");
        need(manager_state_field, "_runtimeState"); need(manager_common_field, "_activeCommonPerks");
        need(manager_personal_field, "_activePersonalPerks"); need(on_changed_field, "OnChanged");
        logger::warn("seasonal perks: install gate refused on this build; the card is not installed. "
            "fields_missing=[" + missing + "] numeric{" + describe_getter(numeric_method, state_class)
            + "} bool{" + describe_getter(bool_method, state_class)
            + "} build=" + (build_method ? (valid_build(build_method, manager_class) ? "ok" : "BAD") : "null"));
        return false;
    }

    il2utils::hook_method(state_class, "GetNumericValue", 1, &hook_numeric, &original_numeric);
    il2utils::hook_method(state_class, "GetBoolValue", 1, &hook_bool, &original_bool);
    available_ = original_numeric && original_bool;
    if (!available_) {
        logger::warn("seasonal perks: hook installation incomplete; the card is not installed");
        return false;
    }
    logger::info("seasonal perks: hooked EFT.PerkRuntimeState::GetNumericValue and ::GetBoolValue; "
        "the toggles are off by default and apply to the local player only");
    return true;
}

void SeasonalPerksModule::init() {
    try_install();
}

void SeasonalPerksModule::application_update() {
    // The second install attempt, on the hideout-open edge. application_update
    // runs every frame including menus and the hideout; gameworld_update does
    // not (common_hooks stops it outside a raid), so the retry cannot live
    // there. One attempt per open edge, and never once a trampoline exists --
    // re-running hook_method on an already-hooked getter would chain detours.
    const bool open = game_state::hideout_open;
    const bool entered = open && !hideout_was_open_;
    hideout_was_open_ = open;
    if (!entered || available_ || seasonal_perks_detail::original_numeric
        || seasonal_perks_detail::original_bool)
        return;
    logger::info("seasonal perks: the hideout opened; retrying the install the startup attempt refused");
    try_install();
}

void SeasonalPerksModule::gameworld_update(const Il2CppClass*, Il2CppObjectInstance game_world,
    Il2CppObjectInstance main_player) {
    TA_ZONE_N("seasonal_perks::gameworld_update");
    (void)game_world;

    if (!game_state::is_in_raid) {
        if (seasonal_perks_detail::local_state.exchange(nullptr) != nullptr) {
            std::lock_guard<std::mutex> lock(snapshot_mutex_);
            snapshot_ = {};
            logger::info("seasonal perks: left the raid; the local perk state was dropped");
        }
        applied_bits_ = 0;
        return;
    }

    if (!available_)
        return;

    Il2CppObject* player = main_player.get_instance();
    if (!player)
        return;

    // get_Profile is a pure field return (`mov rax,[rcx+0AB0h]; ret`): read
    // Player._profile directly (player was null-checked above).
    Il2CppObject* profile = *reinterpret_cast<Il2CppObject**>(
        reinterpret_cast<uintptr_t>(player)
        + game_structs::Player::profile);
    Il2CppObject* manager = seasonal_perks_detail::read_field<Il2CppObject*>(
        profile, seasonal_perks_detail::profile_perks_field);
    Il2CppObject* state = seasonal_perks_detail::read_field<Il2CppObject*>(
        manager, seasonal_perks_detail::manager_state_field);

    Il2CppObject* previous =
        seasonal_perks_detail::local_state.load(std::memory_order_relaxed);
    if (state != previous) {
        seasonal_perks_detail::local_state.store(state, std::memory_order_relaxed);
        applied_bits_ = seasonal_perks_detail::enabled_bits();
        if (state) {
            logger::info("seasonal perks: the local PerkRuntimeState is available; the card can now "
                "apply the 16 season-one personal modifiers to this player");
            // The state is freshly aggregated, but the player's Physical may
            // already have cached its perk-derived values, and the toggles can
            // be on before the raid starts -- so bring the checked set in line
            // and notify. With nothing checked there is nothing to write and no
            // reason to disturb the game's own aggregate.
            if (applied_bits_ != 0)
                seasonal_perks_detail::refresh(manager, state);
        } else {
            logger::info("seasonal perks: the local profile has no PerkRuntimeState (yet)");
        }
        capture(state, manager);
        debug_readout("local state acquired");
        return;
    }

    if (!state) {
        capture(nullptr, nullptr);
        return;
    }

    const std::uint32_t bits = seasonal_perks_detail::enabled_bits();
    if (bits != applied_bits_) {
        applied_bits_ = bits;
        // Rebuild first so unchecking restores the profile's own values;
        // write second, because the rebuild resets every entry; notify last,
        // because the consumers take their copies during the notification.
        seasonal_perks_detail::refresh(manager, state);
        logger::info("seasonal perks: the checked set changed; the aggregate was rebuilt, the checked "
            "statistics were written, and the game's perk-changed notification was raised");
        capture(state, manager);
        debug_readout("checked set changed");
        return;
    }
    capture(state, manager);
}

// Debug-only: which toggles are checked, and what the entries ACTUALLY hold
// (the snapshot's applied flag, not the checked set's intent). Called on the
// state-acquisition and checked-set-change edges only -- never per frame --
// and nothing is built unless the Debug Log toggle is on.
void SeasonalPerksModule::debug_readout(const char* why) const {
    if (!logger::debug_enabled())
        return;
    using namespace seasonal_perks_detail;

    const std::uint32_t bits = enabled_bits();
    std::string checked;
    for (std::size_t i = 0; i < k_toggle_count; ++i) {
        if (!(bits & (1u << static_cast<unsigned>(i))))
            continue;
        if (!checked.empty())
            checked += ", ";
        checked += k_perk_names[i];
    }

    snapshot shown;
    {
        std::lock_guard<std::mutex> lock(snapshot_mutex_);
        shown = snapshot_;
    }

    std::string text = std::string("seasonal perks debug (") + why + "): checked=["
        + (checked.empty() ? "none" : checked) + "]";
    if (!shown.have_state) {
        text += " no local state";
    } else if (shown.row_count == 0) {
        text += " no stat deltas";
    } else {
        for (int i = 0; i < shown.row_count; ++i) {
            const stat_row& row = shown.rows[i];
            text += " | ";
            text += stat_name(row.id);
            text += " = ";
            text += row.is_bool ? (row.bool_value ? "true" : "false") : float_text(row.value);
            text += row.applied ? " [applied]" : " [NOT applied]";
        }
    }
    logger::debug(text);
}

void SeasonalPerksModule::capture(Il2CppObject* state, Il2CppObject* manager) {
    snapshot next;
    if (state && manager) {
        using namespace seasonal_perks_detail;
        next.have_state = true;
        next.common_perks = list_count(read_field<Il2CppObject*>(manager, manager_common_field));
        next.personal_perks = list_count(read_field<Il2CppObject*>(manager, manager_personal_field));

        Il2CppObject* values = read_field<Il2CppObject*>(state, values_field);
        const auto entries = eft_api::il2cpp_array_range<Il2CppObject*>(
            reinterpret_cast<Il2CppArray*>(values), k_stat_count);

        for (std::size_t i = 0; i < entries.size() && next.row_count < k_stat_count; ++i) {
            Il2CppObject* entry = entries[i];
            if (!entry || !entry->klass)
                continue;
            const int id = static_cast<int>(i);
            const bool targeted = any_rule(id);

            stat_row row;
            row.id = id;

            // Both branches print the entry's OWN Value -- the number the
            // game's readers get -- and mark the row "applied" only when that
            // value is the one the checked set defines. The old readout printed
            // the intended value and therefore could never disagree with the
            // code: on 2026-11-09 it showed drain multipliers next to perks
            // that had not been written at all.
            if (entry->klass == bool_class) {
                row.is_bool = true;
                const bool neutral = read_field<bool>(entry, bool_default_field);
                const bool actual = read_field<bool>(entry, bool_value_field);
                if (!targeted && actual == neutral)
                    continue;
                row.bool_value = actual;
                row.applied = targeted && actual != neutral;
            } else if (entry->klass == numeric_class) {
                const float neutral = read_field<float>(entry, numeric_default_field);
                const float actual = read_field<float>(entry, numeric_value_field);
                if (!targeted && actual == neutral)
                    continue;
                row.value = actual;
                row.applied = targeted && actual == forced_number(id, neutral);
            } else {
                continue;
            }

            next.rows[next.row_count++] = row;
        }
    }

    std::lock_guard<std::mutex> lock(snapshot_mutex_);
    snapshot_ = next;
}

void SeasonalPerksModule::draw_status() const {
    snapshot shown;
    {
        std::lock_guard<std::mutex> lock(snapshot_mutex_);
        shown = snapshot_;
    }

    if (!shown.have_state) {
        imgui_addons::status_line(i18n::tr("seasonal_perks_waiting_inf"));
        return;
    }

    imgui_addons::status_line(i18n::tr("seasonal_perks_active_inf") + ": "
        + std::to_string(shown.common_perks) + " / " + std::to_string(shown.personal_perks));

    if (shown.row_count == 0) {
        imgui_addons::status_line(i18n::tr("seasonal_perks_no_delta_inf"));
        return;
    }

    for (int i = 0; i < shown.row_count; ++i) {
        const stat_row& row = shown.rows[i];
        std::string text = std::string(seasonal_perks_detail::stat_name(row.id)) + " = ";
        if (row.is_bool)
            text += row.bool_value ? "true" : "false";
        else
            text += seasonal_perks_detail::float_text(row.value);
        if (row.applied)
            text += " " + i18n::tr("seasonal_perks_forced_inf");
        imgui_addons::status_line(text);
    }
}

void SeasonalPerksModule::draw_menu_extra() {
    ImGui::TextWrapped("%s", i18n::tr(available_ ? "seasonal_perks_help_inf"
                                                  : "seasonal_perks_unavailable_inf").c_str());
}
