#pragma once

#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "Core/MidiFilter.h"
#include "Core/MidiSourceRef.h"
#include "Core/Sequence.h"
#include "uw/plugin/PluginDescriptor.h"
#include "Core/UwNames.h"
#include "Session/ControlLinks.h"

namespace stagehand {

// The rig's effect buses (docs/rig.md); equal to the engine's kBusCount.
inline constexpr std::size_t kRigBuses = 2;

// One of a slot's effects, as saved: a MIDI effect (a CLAP note effect in
// front of its plugin; docs/midi-effects.md) or an audio effect (after it;
// docs/rig.md, "Audio effects on a row"). Found or not, it round-trips unchanged.
struct RackEffect {
    std::string            id;                 // unique in its slot; names its state file
    std::string            name;               // display name
    PluginDescriptor       plugin;             // format + id identify it; path is a hint
    std::vector<std::byte> state;              // opaque plugin state; empty = plugin defaults
    bool                   bypassed = false;   // left out: the row's MIDI (or audio) goes around it
};
using RackMidiEffect = RackEffect;

// One plugin slot as saved: the plugin's identity, its opaque state, and the
// host-owned settings (docs/domain-model.md, Save / restore). Found or not, it
// round-trips unchanged through load and save.
struct RackSlot {
    std::string            id;                 // unique in the rack; names its state file
    std::string            name;               // display name
    PluginDescriptor       plugin;             // format + id identify it; path is a hint
    std::vector<std::byte> state;              // opaque plugin state; empty = plugin defaults
    // Silent (gain ramps to 0), its notes released, and once quiet not run at
    // all (SlotRuntime::muted). A file's "enabled": false loads as muted.
    bool                   muted       = false;
    float                  gainDb      = 0.0f;
    // How much goes to each of the rig's effect buses, after the fader: a level
    // in dB, or none (off). "sends": [dbA, dbB] in the file, null for off.
    std::array<std::optional<float>, kRigBuses> sendDb;
    std::uint32_t          firstOutput = 0;    // 0-based here, 1-based in the file
    std::uint16_t          notePort    = 0;
    MidiSourceRef          source;
    // Groups, channels, note and velocity ranges, transpose. Its source fields
    // (allSources, source) are ignored here; Session sets them from `source`.
    MidiFilter             filter;
    // Its MIDI effects, in order: what it hears goes through them to its plugin.
    std::vector<RackMidiEffect> midiEffects;
    // Its audio effects, in order: its plugin's audio goes through them.
    // Ids are unique across both lists (each names a state file).
    std::vector<RackEffect>     audioEffects;
};

// The transport's MIDI control (docs/sequences.md, section 7).
struct TransportSettings {
    std::vector<SequenceTrigger> triggers;            // their actions start and stop the transport
    bool                         startOnNote = false; // while stopped, a note-on starts it
    MidiSourceRef                startOnNoteSource;   // from this input; All = any input

    bool operator==(const TransportSettings&) const = default;
};

// The beat lights and the click (docs/sequences.md, section 7).
struct MetronomeSettings {
    bool        everyNote    = false;    // count every note (6/8: six), not the counted beats (6/8: two)
    bool        click        = false;
    float       clickLevelDb = -12.0f;
    double      countInBars  = 0.0;      // before bar 1 at a start: 0 (none), 0.5, 1 or 2 bars (docs/perform.md)
    bool        flash        = false;    // the window's edge flashes on each pulse (docs/perform.md, decision 13)
    // Where it plays is the rig's (Rig::clickOutput). Read from older racks
    // only, which kept it here: taken into the rig if it has none.
    std::string clickOutput;

    bool operator==(const MetronomeSettings&) const = default;
};

// A looper (docs/looper.md), saved as a container: its settings. What it
// records never is.
struct LooperSetup {
    std::string              id;            // unique among the rack's loopers
    std::string              name;
    MidiSourceRef            source;        // the input it records; All = any input
    std::uint16_t            channelMask = 0xFFFF;
    std::vector<std::string> targets;       // the rows it plays into
    double                   quantize    = 0.25;   // in beats; 0 = off (the played timing)
    bool                     atBar       = true;   // start, end and stop at a bar, else a beat
    std::uint32_t            fixedLength = 0;      // 0 = ended by a press
    bool                     fixedInBars = true;   // with 0: Tap to end rounds up to the bar, else the beat
    bool                     cleanup     = true;   // fat fingers' slips not played (docs/looper.md, 7c)
    bool                     recordAtStart = false;   // arms itself when its song comes in (docs/looper.md, 19)

    bool operator==(const LooperSetup&) const = default;
};

// A complete setup (docs/rack-format.md). Its sequences are kept separate from
// `slots` because a sequence is a MIDI source, not something that makes sound.
struct Rack {
    std::string           name;
    double                tempoBpm           = 120.0;   // the host tempo (docs/sequences.md, section 1)
    int                   timeSigNumerator   = 4;
    int                   timeSigDenominator = 4;
    std::vector<RackSlot> slots;
    std::vector<Sequence> sequences;
    std::vector<LooperSetup> loopers;   // docs/looper.md
    TransportSettings     transport;
    MetronomeSettings     metronome;
    std::vector<ControlLinkSetup> controls;   // this song's control links (docs/controls.md)
};

// A slot id from a display name: lowercase letters and digits, other runs of
// characters as one '-' (the file format's id rule). "slot" if nothing is left.
inline std::string slotIdFrom(std::string_view name) {
    std::string id;
    for (const char c : name) {
        if (std::isalnum(static_cast<unsigned char>(c)))
            id += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        else if (!id.empty() && id.back() != '-')
            id += '-';
    }
    while (!id.empty() && id.back() == '-') id.pop_back();
    return id.empty() ? "slot" : id;
}

} // namespace stagehand
