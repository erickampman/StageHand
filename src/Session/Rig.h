#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "Core/Sequence.h"
#include "uw/plugin/PluginDescriptor.h"
#include "Core/UwNames.h"
#include "Session/Rack.h"

namespace stagehand {

// The rig (docs/rig.md): what every song shares, loaded once and kept across
// song switches. Two effect buses, which the rows' sends feed, and the master
// level.

// An effect in one of a bus's slots, as saved: like a rack slot's plugin.
struct RigEffect {
    PluginDescriptor       plugin;   // format + id identify it; path is a hint
    std::vector<std::byte> state;    // opaque; empty = the plugin's defaults

    bool operator==(const RigEffect& o) const {
        return plugin.format == o.plugin.format && plugin.id == o.plugin.id && plugin.path == o.plugin.path &&
               state == o.state;
    }
};

struct RigBus {
    static constexpr std::size_t kEffects = 2;
    std::array<std::optional<RigEffect>, kEffects> effects;   // in series; an empty slot passes audio on
    float         returnDb    = 0.0f;
    bool          muted       = false;
    std::uint32_t firstOutput = 0;   // 0-based here, 1-based in the file
    bool          preFader    = false;   // sends taken before the rows' faders (still after mute)

    bool operator==(const RigBus&) const = default;
};

struct Rig {
    std::string                      name;
    std::array<RigBus, kRigBuses>    buses;
    float                            masterDb = 0.0f;
    // The looper footswitch (docs/looper.md, "Controls"): the performer's, so
    // the same in every song. It drives the current looper. Its action is unused.
    std::optional<SequenceTrigger>   looperSwitch;
    // Panic's control (docs/panic.md): a press is a Panic, in every song. Its
    // action is unused.
    std::optional<SequenceTrigger>   panic;
    // Control links for all songs (docs/controls.md): bus effects, returns,
    // the master, and a plugin's parameters in every row that has it.
    std::vector<ControlLinkSetup>    controls;
    // Where the click plays (docs/sequences.md, section 7): a playback device,
    // by name; "" = none chosen. The stage's, so the same in every song; each
    // rack says whether it clicks, and how loud (MetronomeSettings).
    std::string                      clickOutput;
    // MIDI clock out (docs/sequences.md, section 8): a MIDI destination, by
    // name ("" = none), and/or a source other apps listen to ("StageHand
    // Clock"). The stage's, as the click's output is. With clockWhileStopped,
    // clocks go on at the tempo while the transport is stopped (after Stop),
    // so gear that keeps its own grid keeps StageHand's tempo.
    std::string                      clockOutput;
    bool                             clockPublished    = false;
    bool                             clockWhileStopped = false;

    bool operator==(const Rig&) const = default;
};

} // namespace stagehand
