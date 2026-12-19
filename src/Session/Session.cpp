#include "Session/Session.h"
#include "Core/Meter.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace stagehand {

namespace {

std::string keyOf(const MidiSourceRef& ref) {
    switch (ref.kind) {
        case MidiSourceRef::Kind::All:     return "all";
        case MidiSourceRef::Kind::Device:  return "device:" + ref.name;
        case MidiSourceRef::Kind::Virtual: return "virtual:" + ref.name;
        case MidiSourceRef::Kind::Sequence: return "sequence:" + ref.name;
        case MidiSourceRef::Kind::None:    return "none";
    }
    return "all";
}

float dbToGain(float db) {
    return std::pow(10.0f, db / 20.0f);
}

// N, if `name` is "Loop N"; else 0.
std::uint32_t loopNumberOf(const std::string& name) {
    if (name.rfind("Loop ", 0) != 0 || name.size() == 5 || name.size() > 14) return 0;
    std::uint32_t n = 0;
    for (std::size_t i = 5; i < name.size(); ++i) {
        if (name[i] < '0' || name[i] > '9') return 0;
        n = n * 10 + static_cast<std::uint32_t>(name[i] - '0');
    }
    return n;
}

} // namespace

Session::Session(PluginFactory& pluginFactory, HostServices& hostServices, MidiInput& midiInput,
                 Engine& runningEngine)
    : factory(pluginFactory), host(hostServices), midi(midiInput), engine(runningEngine) {}

void Session::addOpenSource(const MidiSourceRef& ref, MidiSourceHandle handle) {
    if (ref.kind == MidiSourceRef::Kind::All || ref.kind == MidiSourceRef::Kind::Sequence ||
        ref.kind == MidiSourceRef::Kind::None || handle == kInvalidMidiSource)
        return;
    if (openSources.emplace(keyOf(ref), handle).second) inputs.push_back(OpenInput{ref, handle});
}

bool Session::sourceOpen(const MidiSourceRef& ref) const {
    return openSources.count(keyOf(ref)) != 0;
}

bool Session::inputConnected(const MidiSourceRef& ref) const {
    return lostSources.count(keyOf(ref)) == 0;
}

std::vector<std::string> Session::syncMidi() {
    std::vector<std::string> changes;
    for (const OpenInput& input : inputs) {
        if (input.ref.kind != MidiSourceRef::Kind::Device) continue;
        const std::string key = keyOf(input.ref);
        const bool        now = midi.sync(input.handle);
        if (now == (lostSources.count(key) == 0)) continue;
        if (now) {
            lostSources.erase(key);
            changes.push_back("MIDI device '" + input.ref.name + "' is back");
        } else {
            lostSources.insert(key);
            changes.push_back("MIDI device '" + input.ref.name + "' disconnected");
        }
    }

    // Everything resolves again; only what changed is committed.
    for (Slot& slot : loaded) {
        if (!slot.plugin) continue;
        const MidiSourceHandle before = slot.source;
        resolveSource(slot);
        if (slot.source != before) graphDirty = true;
    }
    bool sequencesChanged = false;
    for (LooperEntry& entry : looperList) {
        const MidiSourceHandle before = entry.input;
        resolveLooper(entry);
        sequencesChanged = sequencesChanged || entry.input != before;
    }
    for (SequenceEntry& entry : sequenceList) {
        const std::vector<MidiSourceHandle> before = entry.triggerSources;
        resolveTriggers(entry);
        sequencesChanged = sequencesChanged || entry.triggerSources != before;
    }
    {
        const std::vector<MidiSourceHandle> before      = transportTriggerSources;
        const MidiSourceHandle              startBefore = startOnNoteHandle;
        resolveTransport();
        sequencesChanged = sequencesChanged || transportTriggerSources != before || startOnNoteHandle != startBefore;
    }
    const bool                          wasDirty       = sequencesDirty;
    const std::vector<MidiSourceHandle> setlistBefore  = setlistSources;
    const MidiSourceHandle              switchBefore   = looperSwitchSource;
    const MidiSourceHandle              panicBefore    = panicSource;
    const LinkSources                   songLinksBefore = songLinkSources, rigLinksBefore = rigLinkSources;
    const bool                          rigWasModified = rigDirty;
    setSetlistTriggers(std::vector<SetlistTrigger>(setlistControls));
    setLooperSwitch(rigState.saved.looperSwitch);
    setPanicControl(rigState.saved.panic);
    rigDirty         = rigWasModified;   // the same controls: not an edit
    resolveControlLinks();
    sequencesChanged = sequencesChanged || setlistSources != setlistBefore || looperSwitchSource != switchBefore ||
                       panicSource != panicBefore || songLinkSources != songLinksBefore ||
                       rigLinkSources != rigLinksBefore;
    sequencesDirty   = wasDirty || sequencesChanged;
    return changes;
}

bool Session::load(const Rack& rack, double rate, LoadReport& report) {
    return activate(prepare(rack, rate), report);
}

std::unique_ptr<PreparedRack> Session::prepare(const Rack& rack, double rate) {
    auto prepared    = std::make_unique<PreparedRack>();
    prepared->source = rack;
    prepared->rate   = rate;
    prepared->slots.reserve(rack.slots.size());

    // Sequences first. A slot saved with the old "sequence:<id>" source becomes
    // one of that sequence's targets with no live input: it plays as before.
    std::vector<Sequence> sequencesIn = rack.sequences;
    for (const RackSlot& saved : rack.slots)
        if (saved.source.kind == MidiSourceRef::Kind::Sequence)
            for (Sequence& seq : sequencesIn)
                if (seq.id == saved.source.name &&
                    std::find(seq.targets.begin(), seq.targets.end(), saved.id) == seq.targets.end())
                    seq.targets.push_back(saved.id);
    for (const Sequence& seq : sequencesIn)
        prepared->sequences.push_back(
            SequenceEntry{seq, nextSequenceSource++, std::make_shared<SequenceRuntime>(), {}});
    // Loopers come empty: what they record is never saved (docs/looper.md).
    // One with ● at Start arms itself once the engine takes this rack up (19).
    for (const LooperSetup& setup : rack.loopers) {
        auto runtime = std::make_shared<LooperRuntime>();
        runtime->armAtStart.store(setup.recordAtStart, std::memory_order_relaxed);
        prepared->loopers.push_back(LooperEntry{setup, nextSequenceSource++, std::move(runtime), kInvalidMidiSource, {}});
    }
    return prepared;
}

bool Session::prepareStep(PreparedRack& prepared) {
    if (prepared.ready()) return true;
    const RackSlot& saved = prepared.source.slots[prepared.slots.size()];
    Slot            slot;
    slot.saved = saved;
    if (slot.saved.source.kind == MidiSourceRef::Kind::Sequence)
        slot.saved.source = MidiSourceRef{MidiSourceRef::Kind::None, {}};   // converted by prepare()
    const std::string where = "slot '" + saved.id + "': ";

    std::string                   problem;
    std::shared_ptr<HostedPlugin> plugin = createPlugin(saved.plugin, problem, prepared.scanned, prepared.haveScan);
    // State goes in before activation (domain-model.md, save/restore).
    if (plugin && !saved.state.empty() && !plugin->loadState(saved.state.data(), saved.state.size()))
        prepared.warnings.push_back(where + "the plugin rejected its saved state; it starts from its defaults");
    if (plugin && !plugin->activate(prepared.rate, kMaxPluginBlockFrames)) {
        problem = "the plugin failed to activate";
        plugin.reset();
    }
    if (!plugin) {
        slot.loadProblem = problem;
        prepared.warnings.push_back(where + problem + "; kept as a placeholder (not running)");
    } else {
        slot.plugin            = plugin;
        slot.runtime           = std::make_shared<SlotRuntime>(targetGainOf(saved), saved.muted);
        applySends(slot);
        slot.saved.plugin.path = plugin->descriptor().path;   // where it was actually found
    }
    auto loadEffects = [&](std::vector<RackEffect>& list, std::vector<Slot::Effect>& into, const char* kind,
                           const char* passes) {
        for (RackEffect& effect : list) {
            Slot::Effect loaded;
            if (slot.plugin) {
                bool rejected = false;
                loaded = createMidiEffect(effect, prepared.rate, prepared.scanned, prepared.haveScan, rejected);
                if (rejected)
                    prepared.warnings.push_back(where + kind + " '" + effect.id +
                                                "': the plugin rejected its saved state; it starts from its defaults");
                if (loaded.plugin) effect.plugin.path = loaded.plugin->descriptor().path;
                else
                    prepared.warnings.push_back(where + kind + " '" + effect.id + "': " + loaded.loadProblem +
                                                "; kept, and the row's " + passes + " passes it by");
            }
            into.push_back(std::move(loaded));
        }
    };
    loadEffects(slot.saved.midiEffects, slot.midiEffects, "MIDI effect", "MIDI");
    loadEffects(slot.saved.audioEffects, slot.audioEffects, "audio effect", "audio");
    prepared.slots.push_back(std::move(slot));
    return prepared.ready();
}

bool Session::activate(std::unique_ptr<PreparedRack> prepared, LoadReport& report) {
    return activate(std::move(prepared), report, SwitchOptions{});
}

bool Session::activate(std::unique_ptr<PreparedRack> prepared, LoadReport& report, const SwitchOptions& how) {
    while (!prepareStep(*prepared)) {}
    PreparedRack& p = *prepared;
    for (const std::string& warning : p.warnings) report.warnings.push_back(warning);

    // Sources and triggers resolve now, not when prepared: a device may have
    // come or gone since.
    sequenceList = std::move(p.sequences);
    looperList   = std::move(p.loopers);   // the old ones' notes end with the switch
    loopNumber   = 0;
    for (const LooperEntry& entry : looperList) loopNumber = std::max(loopNumber, loopNumberOf(entry.setup.name));
    currentLooperId.clear();
    engine.setCurrentLooper(kInvalidMidiSource);
    for (LooperEntry& entry : looperList) {
        resolveLooper(entry);
        if (!entry.inputProblem.empty())
            report.warnings.push_back("looper '" + entry.setup.name + "': " + entry.inputProblem +
                                      "; it records nothing from it");
    }
    for (SequenceEntry& entry : sequenceList)
        for (const std::string& problem : resolveTriggers(entry))
            report.warnings.push_back("sequence '" + entry.sequence.id + "': a MIDI trigger won't act: " + problem);
    const Rack& rack = p.source;
    transportSetup   = rack.transport;
    metronomeSetup   = rack.metronome;
    olderClickOutput = metronomeSetup.clickOutput;   // the rig's now (adoptClickOutput())
    metronomeSetup.clickOutput.clear();
    adoptClickOutput();
    applyMetronome();
    for (const std::string& problem : resolveTransport())
        report.warnings.push_back("transport: a MIDI control won't act: " + problem);
    songLinks = rack.controls;
    resolveControlLinks();
    for (const std::string& problem : songLinkSources.problems)
        if (!problem.empty()) report.warnings.push_back("a control link won't act: " + problem);
    for (Slot& slot : p.slots) {
        if (!slot.plugin) continue;
        resolveSource(slot);
        if (!slot.sourceProblem.empty())   // no fallback to "all"
            report.warnings.push_back("slot '" + slot.saved.id + "': " + slot.sourceProblem +
                                      "; this slot will hear nothing from it");
    }

    // The rack being replaced rings out (or is cut); one still draining fades out now.
    auto mute = [](SlotRuntime& runtime) {
        runtime.targetGain.store(0.0f, std::memory_order_relaxed);
        runtime.muted.store(true, std::memory_order_relaxed);
    };
    for (SlotConfig& earlier : draining) mute(*earlier.runtime);
    for (const Slot& slot : loaded) {
        if (!slot.plugin) continue;
        SlotConfig config = configOf(slot);
        config.sequenceSources.clear();   // its sequences end with the switch
        config.draining = true;
        if (how.oldRack == OldRack::Cut) mute(*config.runtime);
        draining.push_back(std::move(config));
    }
    loaded     = std::move(p.slots);
    name       = rack.name;
    tempo      = std::clamp(rack.tempoBpm, Engine::kMinTempo, Engine::kMaxTempo);   // the engine's at the switch
    const bool powerOfTwo = rack.timeSigDenominator > 0 && (rack.timeSigDenominator & (rack.timeSigDenominator - 1)) == 0;
    const bool validSig   = rack.timeSigNumerator >= 1 && rack.timeSigNumerator <= 32 && powerOfTwo &&
                          rack.timeSigDenominator <= 32;
    sigNumerator   = validSig ? rack.timeSigNumerator : 4;
    sigDenominator = validSig ? rack.timeSigDenominator : 4;
    sampleRate = p.rate;
    dirty      = false;
    Engine::SwitchPlan plan;
    plan.atNextBar     = how.atNextBar;
    plan.stopTransport = how.stopTransport;
    plan.tempoBpm      = tempo;
    plan.numerator     = sigNumerator;
    plan.denominator   = sigDenominator;
    engine.commitSwitch(buildGraph(), buildSequences(), plan);   // the one commit: the new slots and the rig's buses
    graphDirty = sequencesDirty = false;
    return std::any_of(loaded.begin(), loaded.end(),
                       [](const Slot& s) { return s.plugin != nullptr; });
}

void PreparedRack::idle() {
    for (const Session::Slot& slot : slots) {
        if (slot.plugin) slot.plugin->idle();
        for (const Session::Slot::Effect& effect : slot.midiEffects)
            if (effect.plugin) effect.plugin->idle();
        for (const Session::Slot::Effect& effect : slot.audioEffects)
            if (effect.plugin) effect.plugin->idle();
    }
}

Rack Session::capture() const {
    Rack rack;
    rack.name               = name;
    rack.tempoBpm           = tempo;
    rack.timeSigNumerator   = sigNumerator;
    rack.timeSigDenominator = sigDenominator;
    for (const SequenceEntry& entry : sequenceList) rack.sequences.push_back(entry.sequence);
    for (const LooperEntry& entry : looperList) rack.loopers.push_back(entry.setup);   // the container, not its notes
    rack.transport = transportSetup;
    rack.metronome = metronomeSetup;
    rack.controls  = songLinks;
    for (const Slot& slot : loaded) {
        RackSlot saved = slot.saved;
        if (slot.plugin) {
            std::vector<std::byte> state;
            if (slot.plugin->saveState(state)) saved.state = std::move(state);
        }
        for (std::size_t e = 0; e < slot.midiEffects.size() && e < saved.midiEffects.size(); ++e)
            if (const auto& plugin = slot.midiEffects[e].plugin) {
                std::vector<std::byte> state;
                if (plugin->saveState(state)) saved.midiEffects[e].state = std::move(state);
            }
        for (std::size_t e = 0; e < slot.audioEffects.size() && e < saved.audioEffects.size(); ++e)
            if (const auto& plugin = slot.audioEffects[e].plugin) {
                std::vector<std::byte> state;
                if (plugin->saveState(state)) saved.audioEffects[e].state = std::move(state);
            }
        rack.slots.push_back(std::move(saved));
    }
    return rack;
}

const Session::Slot* Session::slot(const std::string& id) const noexcept {
    for (const Slot& s : loaded)
        if (s.saved.id == id) return &s;
    return nullptr;
}

Session::Slot* Session::find(const std::string& id) noexcept {
    return const_cast<Slot*>(std::as_const(*this).slot(id));
}

// --- live edits --------------------------------------------------------------------

float Session::targetGainOf(const RackSlot& saved) noexcept {
    return saved.muted ? 0.0f : dbToGain(saved.gainDb);
}

bool Session::setGainDb(const std::string& id, float db) {
    Slot* s = find(id);
    if (s == nullptr) return false;
    s->saved.gainDb = db;
    if (s->runtime) s->runtime->targetGain.store(targetGainOf(s->saved), std::memory_order_relaxed);
    dirty = true;
    return true;
}

bool Session::setSlotName(const std::string& id, std::string name) {
    Slot* s = find(id);
    if (s == nullptr) return false;
    if (s->saved.name == name) return true;   // nothing to save
    s->saved.name = std::move(name);
    dirty         = true;
    return true;
}

bool Session::setMuted(const std::string& id, bool muted) {
    Slot* s = find(id);
    if (s == nullptr) return false;
    s->saved.muted = muted;
    if (s->runtime) {
        s->runtime->targetGain.store(targetGainOf(s->saved), std::memory_order_relaxed);
        s->runtime->muted.store(muted, std::memory_order_relaxed);
    }
    dirty = true;
    return true;
}

bool Session::setSendDb(const std::string& id, std::size_t bus, std::optional<float> db) {
    Slot* s = find(id);
    if (s == nullptr || bus >= kRigBuses) return false;
    s->saved.sendDb[bus] = db;
    if (s->runtime) applySends(*s);
    dirty = true;
    return true;
}

void Session::applySends(const Slot& slot) {
    for (std::size_t b = 0; b < kRigBuses; ++b) {
        const std::optional<float>& db = slot.saved.sendDb[b];
        slot.runtime->targetSend[b].store(db ? dbToGain(*db) : 0.0f, std::memory_order_relaxed);
    }
}

// --- the rig (docs/rig.md) -------------------------------------------------------------

std::shared_ptr<HostedPlugin> Session::createEffect(const RigEffect& effect, double rate, std::string& problem) {
    std::vector<PluginDescriptor> scanned;
    bool                          haveScan = false;
    std::shared_ptr<HostedPlugin> plugin   = createPlugin(effect.plugin, problem, scanned, haveScan);
    if (!plugin) return nullptr;
    if (!effect.state.empty() && !plugin->loadState(effect.state.data(), effect.state.size()))
        problem = "it rejected its saved state; it starts from its defaults";   // still usable
    if (!plugin->activate(rate, kMaxPluginBlockFrames)) {
        problem = "plugin '" + effect.plugin.id + "' failed to activate";
        return nullptr;
    }
    return plugin;
}

void Session::loadRig(const Rig& rig, double rate, LoadReport& report) {
    LoadedRig next;
    next.saved = rig;
    for (std::size_t b = 0; b < kRigBuses; ++b) {
        for (std::size_t e = 0; e < RigBus::kEffects; ++e) {
            const std::optional<RigEffect>& effect = rig.buses[b].effects[e];
            if (!effect) continue;
            std::string problem;
            next.effects[b][e].plugin = createEffect(*effect, rate, problem);
            if (!problem.empty()) {
                next.effects[b][e].problem = problem;
                report.warnings.push_back(std::string("rig bus ") + static_cast<char>('A' + b) + ", effect " +
                                          std::to_string(e + 1) + ": " + problem +
                                          (next.effects[b][e].plugin ? "" : "; its slot passes audio on"));
            }
        }
        next.returns[b] = std::make_shared<SlotRuntime>(0.0f);
    }
    rigState  = std::move(next);   // the old effects live on in the old graph until it's collected
    setLooperSwitch(rigState.saved.looperSwitch);   // resolved; sent with the sequences
    setPanicControl(rigState.saved.panic);
    resolveControlLinks();
    adoptClickOutput();
    rigLoaded = true;
    rigRate   = rate;
    rigDirty  = false;
    for (std::size_t b = 0; b < kRigBuses; ++b) applyReturn(b);
    engine.setMasterGain(dbToGain(rigState.saved.masterDb));
    commitGraph();
}

Rig Session::captureRig() const {
    Rig rig = rigState.saved;
    for (std::size_t b = 0; b < kRigBuses; ++b)
        for (std::size_t e = 0; e < RigBus::kEffects; ++e)
            if (const auto& plugin = rigState.effects[b][e].plugin; plugin && rig.buses[b].effects[e]) {
                std::vector<std::byte> state;
                if (plugin->saveState(state)) rig.buses[b].effects[e]->state = std::move(state);
            }
    return rig;
}

void Session::applyReturn(std::size_t bus) {
    const RigBus& b = rigState.saved.buses[bus];
    if (rigState.returns[bus])
        rigState.returns[bus]->targetGain.store(b.muted ? 0.0f : dbToGain(b.returnDb), std::memory_order_relaxed);
}

bool Session::setReturnDb(std::size_t bus, float db) {
    if (!rigLoaded || bus >= kRigBuses) return false;
    rigState.saved.buses[bus].returnDb = db;
    applyReturn(bus);
    rigDirty = true;
    return true;
}

bool Session::setBusMuted(std::size_t bus, bool muted) {
    if (!rigLoaded || bus >= kRigBuses) return false;
    rigState.saved.buses[bus].muted = muted;
    applyReturn(bus);
    rigDirty = true;
    return true;
}

void Session::setMasterDb(float db) {
    rigState.saved.masterDb = db;
    engine.setMasterGain(dbToGain(db));
    rigDirty = true;
}

bool Session::setBusEffect(std::size_t bus, std::size_t slot, const PluginDescriptor* plugin, std::string& problem) {
    if (!rigLoaded || bus >= kRigBuses || slot >= RigBus::kEffects) return false;
    LoadedRig::Effect        loaded;
    std::optional<RigEffect> saved;
    if (plugin != nullptr) {
        RigEffect effect;
        effect.plugin = *plugin;
        loaded.plugin = createEffect(effect, rigRate > 0.0 ? rigRate : sampleRate, problem);
        if (!loaded.plugin) return false;
        problem.clear();
        saved = std::move(effect);
    }
    rigState.effects[bus][slot]             = std::move(loaded);   // the old one lives on until its graph is collected
    rigState.saved.buses[bus].effects[slot] = std::move(saved);
    graphDirty = rigDirty = true;
    return true;
}

bool Session::setBusPreFader(std::size_t bus, bool preFader) {
    if (!rigLoaded || bus >= kRigBuses) return false;
    if (rigState.saved.buses[bus].preFader == preFader) return true;
    rigState.saved.buses[bus].preFader = preFader;
    graphDirty = rigDirty = true;   // the rows' sends ramp to the new tap
    return true;
}

bool Session::setBusOutput(std::size_t bus, std::uint32_t firstOutput) {
    if (!rigLoaded || bus >= kRigBuses) return false;
    rigState.saved.buses[bus].firstOutput = firstOutput;
    graphDirty = rigDirty = true;
    return true;
}

void Session::setTempo(double bpm) {
    tempo = std::clamp(bpm, Engine::kMinTempo, Engine::kMaxTempo);
    engine.setTempo(tempo);
    dirty = true;
}

bool Session::setTimeSignature(int numerator, int denominator) {
    const bool powerOfTwo = denominator > 0 && (denominator & (denominator - 1)) == 0;
    if (numerator < 1 || numerator > 32 || !powerOfTwo || denominator > 32) return false;
    sigNumerator   = numerator;
    sigDenominator = denominator;
    engine.setTimeSignature(numerator, denominator);
    sequencesDirty = dirty = true;   // their rates count the meter's beat (Core/Meter.h)
    return true;
}

// --- structural edits --------------------------------------------------------------

bool Session::setFilter(const std::string& id, const MidiFilter& filter) {
    Slot* s = find(id);
    if (s == nullptr) return false;
    s->saved.filter = filter;
    graphDirty = dirty = true;
    return true;
}

bool Session::setFirstOutput(const std::string& id, std::uint32_t firstOutput) {
    Slot* s = find(id);
    if (s == nullptr) return false;
    s->saved.firstOutput = firstOutput;
    graphDirty = dirty = true;
    return true;
}

bool Session::setSource(const std::string& id, const MidiSourceRef& source, std::string& problem) {
    Slot* s = find(id);
    if (s == nullptr) return false;
    s->saved.source = source;
    resolveSource(*s);
    problem    = s->sourceProblem;
    graphDirty = dirty = true;
    return true;
}

std::string Session::addSlot(const PluginDescriptor& plugin, std::size_t index, std::string& problem) {
    if (sampleRate <= 0.0) {
        problem = "no rack is loaded (load one, even an empty one, first)";
        return {};
    }
    std::unique_ptr<HostedPlugin> created = factory.create(plugin, host);
    if (!created) {
        problem = "plugin '" + plugin.id + "' failed to load";
        return {};
    }
    if (!created->activate(sampleRate, kMaxPluginBlockFrames)) {
        problem = "plugin '" + plugin.id + "' failed to activate";
        return {};
    }

    Slot slot;
    slot.saved.name   = plugin.name.empty() ? plugin.id : plugin.name;
    slot.saved.plugin = plugin;
    const std::string base = slotIdFrom(slot.saved.name);
    slot.saved.id          = base;
    for (int n = 2; find(slot.saved.id) != nullptr; ++n) slot.saved.id = base + "-" + std::to_string(n);
    slot.plugin  = std::move(created);
    slot.runtime = std::make_shared<SlotRuntime>(targetGainOf(slot.saved), slot.saved.muted);
    applySends(slot);
    resolveSource(slot);   // "all": nothing to open

    const std::string id = slot.saved.id;
    loaded.insert(loaded.begin() + static_cast<std::ptrdiff_t>(std::min(index, loaded.size())), std::move(slot));
    graphDirty = dirty = true;
    return id;
}

bool Session::replacePlugin(const std::string& id, const PluginDescriptor& plugin, std::string& problem) {
    Slot* slot = find(id);
    if (slot == nullptr) {
        problem = "no row '" + id + "'";
        return false;
    }
    if (sampleRate <= 0.0) {
        problem = "no rack is loaded";
        return false;
    }
    std::shared_ptr<HostedPlugin> created = factory.create(plugin, host);
    if (!created) {
        problem = "plugin '" + plugin.id + "' failed to load";
        return false;
    }
    if (!created->activate(sampleRate, kMaxPluginBlockFrames)) {
        problem = "plugin '" + plugin.id + "' failed to activate";
        return false;
    }

    // The old plugin fades out and goes once quiet, as a muted one does,
    // without the row's MIDI effects (they stay with the row).
    if (slot->plugin) {
        SlotConfig old = configOf(*slot);
        old.sequenceSources.clear();
        old.midiEffects.clear();
        old.midiEffectBypassed.clear();
        old.audioEffects.clear();   // they stay with the row, after the new plugin
        old.audioEffectBypassed.clear();
        old.draining = true;
        old.runtime->targetGain.store(0.0f, std::memory_order_relaxed);
        old.runtime->muted.store(true, std::memory_order_relaxed);
        draining.push_back(std::move(old));
    }

    // Still named for its plugin: named for the new one. (A file names a row
    // but not its plugin, so the loaded plugin's own name is the one to match.)
    const PluginDescriptor& was     = slot->plugin ? slot->plugin->descriptor() : slot->saved.plugin;
    const std::string       oldName = was.name.empty() ? was.id : was.name;
    if (slot->saved.name == oldName || slot->saved.name.empty())
        slot->saved.name = plugin.name.empty() ? plugin.id : plugin.name;
    slot->saved.plugin = plugin;
    slot->saved.state.clear();   // its defaults
    if (slot->saved.notePort >= created->portLayout().noteInputs.size()) slot->saved.notePort = 0;
    slot->plugin = std::move(created);
    slot->loadProblem.clear();
    slot->runtime = std::make_shared<SlotRuntime>(targetGainOf(slot->saved), slot->saved.muted);
    applySends(*slot);
    resolveSource(*slot);

    // A placeholder's effects weren't loaded with it: they can be now.
    std::vector<PluginDescriptor> scanned;
    bool                          haveScan = false;
    auto loadMissing = [&](std::vector<RackEffect>& saved, std::vector<Slot::Effect>& effects) {
        for (std::size_t e = 0; e < effects.size() && e < saved.size(); ++e) {
            if (effects[e].plugin) continue;
            bool rejected = false;   // it starts from its defaults: nothing more to say
            effects[e] = createMidiEffect(saved[e], sampleRate, scanned, haveScan, rejected);
            if (effects[e].plugin) saved[e].plugin.path = effects[e].plugin->descriptor().path;
        }
    };
    loadMissing(slot->saved.midiEffects, slot->midiEffects);
    loadMissing(slot->saved.audioEffects, slot->audioEffects);

    std::vector<ControlLinkSetup> links = songLinks;   // the old plugin's parameters are gone
    for (ControlLinkSetup& link : links)
        std::erase_if(link.targets, [&](const ControlLinkTarget& t) {
            return t.kind == ControlLinkTarget::Kind::Parameter && t.row == id;
        });
    std::erase_if(links, [](const ControlLinkSetup& link) { return link.targets.empty(); });
    if (links != songLinks) setControlLinks(ControlScope::Song, std::move(links));
    graphDirty = dirty = true;
    return true;
}

namespace {

std::vector<RackEffect>& savedEffects(Session::Slot& slot, Session::EffectSide side) {
    return side == Session::EffectSide::Midi ? slot.saved.midiEffects : slot.saved.audioEffects;
}
std::vector<Session::Slot::Effect>& loadedEffects(Session::Slot& slot, Session::EffectSide side) {
    return side == Session::EffectSide::Midi ? slot.midiEffects : slot.audioEffects;
}

// The index of `effect` among `slot`'s effects on `side`, or -1.
int effectIndex(Session::Slot& slot, Session::EffectSide side, const std::string& effect) {
    const std::vector<RackEffect>& list = savedEffects(slot, side);
    for (std::size_t e = 0; e < list.size(); ++e)
        if (list[e].id == effect) return static_cast<int>(e);
    return -1;
}

} // namespace

std::string Session::addEffect(EffectSide side, const std::string& id, const PluginDescriptor& plugin,
                               std::size_t index, std::string& problem) {
    Slot* slot = find(id);
    if (slot == nullptr) {
        problem = "no row '" + id + "'";
        return {};
    }
    if (!slot->plugin) {
        problem = "the row's plugin isn't loaded";
        return {};
    }
    std::unique_ptr<HostedPlugin> created = factory.create(plugin, host);
    if (!created) {
        problem = "plugin '" + plugin.id + "' failed to load";
        return {};
    }
    const PortLayout  layout = created->portLayout();
    const std::string shown  = plugin.name.empty() ? plugin.id : plugin.name;
    if (side == EffectSide::Midi && (layout.noteInputs.empty() || layout.noteOutputs.empty())) {
        problem = "'" + shown + "' has no note input and output";
        return {};
    }
    if (side == EffectSide::Audio && (layout.audioInputs.empty() || layout.audioOutputs.empty())) {
        problem = "'" + shown + "' has no audio input and output";
        return {};
    }
    if (!created->activate(sampleRate, kMaxPluginBlockFrames)) {
        problem = "plugin '" + plugin.id + "' failed to activate";
        return {};
    }

    RackEffect saved;
    saved.name   = shown;
    saved.plugin = plugin;
    const std::string base = slotIdFrom(saved.name);
    auto taken = [&](const std::string& candidate) {   // across both lists: each names a state file
        auto has = [&](const std::vector<RackEffect>& list) {
            return std::any_of(list.begin(), list.end(), [&](const RackEffect& e) { return e.id == candidate; });
        };
        return has(slot->saved.midiEffects) || has(slot->saved.audioEffects);
    };
    saved.id = base;
    for (int n = 2; taken(saved.id); ++n) saved.id = base + "-" + std::to_string(n);
    const std::string effectId = saved.id;

    std::vector<RackEffect>&   savedList = savedEffects(*slot, side);
    std::vector<Slot::Effect>& list      = loadedEffects(*slot, side);
    const std::size_t          at        = std::min(index, list.size());
    savedList.insert(savedList.begin() + static_cast<std::ptrdiff_t>(at), std::move(saved));
    list.insert(list.begin() + static_cast<std::ptrdiff_t>(at), Slot::Effect{std::move(created), {}});
    graphDirty = dirty = true;
    return effectId;
}

bool Session::removeEffect(EffectSide side, const std::string& id, const std::string& effect) {
    Slot* slot = find(id);
    const int e = slot != nullptr ? effectIndex(*slot, side, effect) : -1;
    if (e < 0) return false;
    savedEffects(*slot, side).erase(savedEffects(*slot, side).begin() + e);
    loadedEffects(*slot, side).erase(loadedEffects(*slot, side).begin() + e);   // the running graph holds it until flush()
    graphDirty = dirty = true;
    return true;
}

bool Session::moveEffect(EffectSide side, const std::string& id, const std::string& effect, int by) {
    Slot* slot = find(id);
    const int from = slot != nullptr ? effectIndex(*slot, side, effect) : -1;
    if (from < 0) return false;
    const int to = std::clamp(from + by, 0, static_cast<int>(loadedEffects(*slot, side).size()) - 1);
    if (to == from) return true;
    auto move = [&](auto& list) {
        auto item = std::move(list[static_cast<std::size_t>(from)]);
        list.erase(list.begin() + from);
        list.insert(list.begin() + to, std::move(item));
    };
    move(savedEffects(*slot, side));
    move(loadedEffects(*slot, side));
    graphDirty = dirty = true;
    return true;
}

bool Session::setEffectBypassed(EffectSide side, const std::string& id, const std::string& effect, bool bypassed) {
    Slot* slot = find(id);
    const int e = slot != nullptr ? effectIndex(*slot, side, effect) : -1;
    if (e < 0) return false;
    savedEffects(*slot, side)[static_cast<std::size_t>(e)].bypassed = bypassed;
    graphDirty = dirty = true;
    return true;
}

Session::Slot::MidiEffect Session::createMidiEffect(const RackMidiEffect& saved, double rate,
                                                    std::vector<PluginDescriptor>& scanned, bool& haveScan,
                                                    bool& rejectedState) {
    Slot::MidiEffect effect;
    std::shared_ptr<HostedPlugin> plugin = createPlugin(saved.plugin, effect.loadProblem, scanned, haveScan);
    if (plugin && !saved.state.empty() && !plugin->loadState(saved.state.data(), saved.state.size()))
        rejectedState = true;   // it starts from its defaults
    if (plugin && !plugin->activate(rate, kMaxPluginBlockFrames)) {
        effect.loadProblem = "the plugin failed to activate";
        plugin.reset();
    }
    effect.plugin = std::move(plugin);
    return effect;
}

bool Session::removeSlot(const std::string& id) {
    const auto it = std::find_if(loaded.begin(), loaded.end(), [&](const Slot& s) { return s.saved.id == id; });
    if (it == loaded.end()) return false;
    loaded.erase(it);   // the running graph still holds the plugin until flush() replaces it
    for (SequenceEntry& entry : sequenceList) {   // no sequence plays into it any more
        auto& targets = entry.sequence.targets;
        targets.erase(std::remove(targets.begin(), targets.end(), id), targets.end());
    }
    for (LooperEntry& entry : looperList) {   // nor any looper
        auto& targets = entry.setup.targets;
        targets.erase(std::remove(targets.begin(), targets.end(), id), targets.end());
    }
    std::vector<ControlLinkSetup> links = songLinks;   // nor any of this song's control links
    for (ControlLinkSetup& link : links)
        std::erase_if(link.targets, [&](const ControlLinkTarget& t) { return t.row == id; });
    std::erase_if(links, [](const ControlLinkSetup& link) { return link.targets.empty(); });
    if (links != songLinks) setControlLinks(ControlScope::Song, std::move(links));
    graphDirty = dirty = true;
    return true;
}

void Session::flush() {
    const auto done = std::remove_if(draining.begin(), draining.end(), [](const SlotConfig& c) {
        return c.runtime->drained.load(std::memory_order_relaxed);
    });
    if (done != draining.end()) {
        draining.erase(done, draining.end());   // the plugin goes when the graph that held it is collected
        graphDirty = true;
    }
    // Control links name plugins and rows: a new graph needs them compiled anew.
    if (graphDirty && (!songLinks.empty() || !rigState.saved.controls.empty())) sequencesDirty = true;
    if (sequencesDirty) commitSequences();
    if (graphDirty) commitGraph();
}

void Session::unload() {
    engine.switchNow();   // a switch waiting for its bar line can't hold this up
    engine.commitSequences(nullptr);   // releases any sounding sequence notes
    engine.commit(nullptr);
    draining.clear();
    graphDirty = sequencesDirty = false;
}

// --- sequences ---------------------------------------------------------------------

const Session::SequenceEntry* Session::sequence(const std::string& id) const noexcept {
    for (const SequenceEntry& entry : sequenceList)
        if (entry.sequence.id == id) return &entry;
    return nullptr;
}

Session::SequenceEntry* Session::findSequence(const std::string& id) noexcept {
    return const_cast<SequenceEntry*>(std::as_const(*this).sequence(id));
}

std::string Session::addSequence(MidiProtocol protocol) {
    Sequence seq;
    seq.id = "seq";
    for (int n = 2; findSequence(seq.id) != nullptr; ++n) seq.id = "seq-" + std::to_string(n);
    seq.name     = "Sequence " + std::to_string(sequenceList.size() + 1);
    seq.protocol = protocol;
    sequenceList.push_back(SequenceEntry{seq, nextSequenceSource++, std::make_shared<SequenceRuntime>(), {}});
    sequencesDirty = dirty = true;
    return seq.id;
}

bool Session::setSequence(const Sequence& updated, std::string& problem) {
    SequenceEntry* entry = findSequence(updated.id);
    if (entry == nullptr) {
        problem = "there's no sequence '" + updated.id + "'";
        return false;
    }
    if (updated.protocol != entry->sequence.protocol && !entry->sequence.notes.empty()) {
        problem = "a sequence's MIDI protocol can change only while it has no notes";
        return false;
    }
    const bool newTriggers = updated.triggers != entry->sequence.triggers;
    const bool newTargets  = updated.targets != entry->sequence.targets;
    entry->sequence        = updated;
    if (newTriggers) resolveTriggers(*entry);
    if (newTargets) {   // only rows that exist; each once
        std::vector<std::string> kept;
        for (const std::string& id : entry->sequence.targets)
            if (find(id) != nullptr && std::find(kept.begin(), kept.end(), id) == kept.end()) kept.push_back(id);
        entry->sequence.targets = std::move(kept);
        graphDirty              = true;   // which rows hear it is part of the graph
    }
    sequencesDirty = dirty = true;
    return true;
}

bool Session::removeSequence(const std::string& id) {
    const auto it = std::find_if(sequenceList.begin(), sequenceList.end(),
                                 [&](const SequenceEntry& e) { return e.sequence.id == id; });
    if (it == sequenceList.end()) return false;
    sequenceList.erase(it);   // the engine releases its notes when it adopts the new set
    graphDirty = sequencesDirty = dirty = true;   // its rows stop hearing it
    return true;
}

bool Session::startSequence(const std::string& id) {
    const SequenceEntry* entry = sequence(id);
    if (entry == nullptr) return false;
    flush();   // a sequence added or edited this tick must be in the engine first
    return engine.sendSequenceCommand(entry->source, SequenceCommand::Start);
}

bool Session::stopSequence(const std::string& id) {
    const SequenceEntry* entry = sequence(id);
    return entry != nullptr && engine.sendSequenceCommand(entry->source, SequenceCommand::Stop);
}

bool Session::endAuditions(const std::string& id, bool allNotesOff) {
    const SequenceEntry* entry = sequence(id);
    if (entry == nullptr) return false;
    if (!allNotesOff) return engine.endAuditions(entry->source);
    const Sequence&     seq  = entry->sequence;
    const std::uint32_t head = (std::uint32_t(seq.group & 0x0F) << 24) | ((0xB0u | (seq.channel & 0x0F)) << 16) |
                               (123u << 8);   // controller 123, value 0
    MidiMessage cc;
    if (seq.protocol == MidiProtocol::Midi1) {
        cc.words[0]  = 0x20000000u | head;
        cc.wordCount = 1;
    } else {
        cc.words[0]  = 0x40000000u | head;
        cc.words[1]  = 0;
        cc.wordCount = 2;
    }
    return engine.endAuditions(entry->source, &cc);
}

bool Session::auditionNote(const std::string& id, const SequenceNote& note, bool hold) {
    const SequenceEntry* entry = sequence(id);
    if (entry == nullptr) return false;
    const Sequence&        seq          = entry->sequence;
    const double           unitsPerBeat = seq.rate.unitsPerBeat() > 0.0 ? seq.rate.unitsPerBeat() : 4.0;
    const double           seconds      = note.length / unitsPerBeat * 60.0 / std::max(1.0, tempo);
    const AuditionMessages m            = auditionMessages(seq, note);
    return engine.auditionNote(entry->source, m.on, m.off,
                               hold ? kHeldAudition : std::clamp(seconds, kMinAudition, kMaxAudition));
}

void Session::setTransportSettings(const TransportSettings& settings) {
    transportSetup = settings;
    resolveTransport();
    sequencesDirty = dirty = true;
}

void Session::setMetronome(const MetronomeSettings& settings) {
    metronomeSetup = settings;
    applyMetronome();
    dirty = true;
}

void Session::applyMetronome() {
    engine.setClick(metronomeSetup.click, metronomeSetup.everyNote, dbToGain(metronomeSetup.clickLevelDb));
    engine.setCountIn(metronomeSetup.countInBars);
}

void Session::startTransport() {
    flush();   // sequences added or edited this tick must be in the engine first
    engine.sendTransportCommand(Engine::TransportCommand::Start);
}

void Session::stopTransport() {
    engine.sendTransportCommand(Engine::TransportCommand::Stop);
}

bool Session::transportRunning() const noexcept {
    return engine.transport().running;
}

void Session::stopAllSequences() {
    engine.sendSequenceCommand(kInvalidMidiSource, SequenceCommand::StopNow);
}

SequenceState Session::sequenceState(const std::string& id) const noexcept {
    const SequenceEntry* entry = sequence(id);
    return entry != nullptr ? entry->runtime->state.load(std::memory_order_relaxed) : SequenceState::Stopped;
}

double Session::sequencePosition(const std::string& id) const noexcept {
    const SequenceEntry* entry = sequence(id);
    return entry != nullptr ? entry->runtime->position.load(std::memory_order_relaxed) : 0.0;
}

// The song's control links, then the rig's (but where the song has a link on
// the same control), with their targets found in what's running now.
void Session::compileControlLinks(std::vector<CompiledControlLink>& out) const {
    using Kind = ControlLinkTarget::Kind;
    std::map<const HostedPlugin*, std::vector<ParameterInfo>> parameters;   // asked once per plugin
    auto addParameter = [&](CompiledControlLink& c, const ControlLinkTarget& t, const HostedPlugin* plugin,
                            std::uint64_t origin) {
        auto known = parameters.find(plugin);
        if (known == parameters.end()) known = parameters.emplace(plugin, plugin->parameters()).first;
        const auto info = std::find_if(known->second.begin(), known->second.end(),
                                       [&](const ParameterInfo& p) { return p.id == t.param; });
        if (info == known->second.end()) return;   // not this plugin's (any more)
        CompiledControlLink::Target target;
        target.plugin  = plugin;
        target.param   = t.param;
        target.bottom  = std::clamp(t.bottom, info->minValue, info->maxValue);
        target.top     = std::clamp(t.top, info->minValue, info->maxValue);
        target.curve   = t.curve;
        target.stepped = info->isStepped;
        target.initial = plugin->paramValue(t.param);
        target.origin  = origin;
        c.targets.push_back(target);
    };
    auto add = [&](CompiledControlLink& c, const ControlLinkTarget& t, std::uint64_t origin) {
        CompiledControlLink::Target target;
        target.kind   = t.kind;
        target.origin = origin;
        target.bottom = t.bottom;
        target.top    = t.top;
        target.curve  = t.curve;
        switch (t.kind) {
            case Kind::Parameter:
                if (t.bus >= 0) {
                    if (rigLoaded && t.bus < static_cast<int>(kRigBuses) && t.effect >= 0 &&
                        t.effect < static_cast<int>(RigBus::kEffects))
                        if (const auto& effect = rigState.effects[t.bus][t.effect].plugin)
                            addParameter(c, t, effect.get(), origin);
                    return;
                }
                for (const Slot& s : loaded)   // the row, or (all songs) every row with the plugin
                    if (s.plugin && (t.row.empty() ? s.saved.plugin.id == t.plugin : s.saved.id == t.row))
                        addParameter(c, t, s.plugin.get(), origin);
                return;
            case Kind::Gain:
            case Kind::Send:
                if (const Slot* s = slot(t.row); s != nullptr && s->runtime) {
                    target.runtime = s->runtime.get();
                    target.param   = static_cast<std::uint32_t>(std::max(t.bus, 0));
                    c.targets.push_back(target);
                }
                return;
            case Kind::Return:
                if (rigLoaded && t.bus >= 0 && t.bus < static_cast<int>(kRigBuses) && rigState.returns[t.bus]) {
                    target.runtime = rigState.returns[t.bus].get();
                    c.targets.push_back(target);
                }
                return;
            case Kind::Master:
                c.targets.push_back(target);
                return;
        }
    };
    auto compile = [&](const std::vector<ControlLinkSetup>& links, const LinkSources& sources, bool rig) {
        for (std::size_t i = 0; i < links.size() && i < sources.handles.size(); ++i) {
            const ControlLinkSetup& link = links[i];
            if (sources.handles[i] == kInvalidMidiSource && link.source.kind != MidiSourceRef::Kind::All) continue;
            if (rig && std::any_of(songLinks.begin(), songLinks.end(),
                                   [&](const ControlLinkSetup& own) { return own.sameControl(link); }))
                continue;   // the song's own overrides it
            CompiledControlLink c;
            c.source  = sources.handles[i];
            c.group   = link.group;
            c.channel = link.channel;
            c.number  = link.number;
            c.pickUp  = link.pickUp;
            c.passOn  = link.passOn;
            for (std::size_t j = 0; j < link.targets.size(); ++j)
                add(c, link.targets[j], linkOrigin(rig ? ControlScope::AllSongs : ControlScope::Song, i, j));
            if (!c.targets.empty()) out.push_back(std::move(c));
        }
    };
    compile(songLinks, songLinkSources, false);
    if (rigLoaded) compile(rigState.saved.controls, rigLinkSources, true);
}

std::unique_ptr<SequenceSet> Session::buildSequences() const {
    std::vector<CompiledSequence> compiled;
    compiled.reserve(sequenceList.size());
    // A trigger whose input didn't resolve hears nothing.
    auto compileTriggers = [](const std::vector<SequenceTrigger>& triggers, const std::vector<MidiSourceHandle>& handles,
                              std::vector<CompiledSequence::Trigger>& out) {
        for (std::size_t i = 0; i < triggers.size() && i < handles.size(); ++i) {
            const SequenceTrigger& t = triggers[i];
            if (handles[i] == kInvalidMidiSource && t.source.kind != MidiSourceRef::Kind::All) continue;
            out.push_back(CompiledSequence::Trigger{handles[i], t.action, t.control, t.group, t.channel, t.number});
        }
    };
    for (const SequenceEntry& entry : sequenceList) {
        CompiledSequence c = CompiledSequence::compile(entry.sequence, entry.source, entry.runtime,
                                                       beatQuarters(sigNumerator, sigDenominator));
        compileTriggers(entry.sequence.triggers, entry.triggerSources, c.triggers);
        compiled.push_back(std::move(c));
    }
    TransportControl transport;
    compileTriggers(transportSetup.triggers, transportTriggerSources, transport.triggers);
    if (const auto& t = rigState.saved.looperSwitch;
        rigLoaded && t && (looperSwitchSource != kInvalidMidiSource || t->source.kind == MidiSourceRef::Kind::All)) {
        transport.hasLooperSwitch = true;
        transport.looperSwitch    = CompiledSequence::Trigger{looperSwitchSource, t->action, t->control, t->group,
                                                           t->channel, t->number};
    }
    if (const auto& t = rigState.saved.panic;
        rigLoaded && t && (panicSource != kInvalidMidiSource || t->source.kind == MidiSourceRef::Kind::All)) {
        transport.hasPanic = true;
        transport.panic    = CompiledSequence::Trigger{panicSource, t->action, t->control, t->group, t->channel,
                                                    t->number};
    }
    for (std::size_t i = 0; i < setlistControls.size() && i < setlistSources.size(); ++i) {
        const SetlistTrigger& t = setlistControls[i];
        if (setlistSources[i] == kInvalidMidiSource && t.source.kind != MidiSourceRef::Kind::All) continue;
        transport.setlist.push_back(CompiledSetlistTrigger{setlistSources[i], t.action, t.control, t.group, t.channel,
                                                           t.number});
    }
    compileControlLinks(transport.links);
    // An input that isn't connected: start on first note waits for nothing.
    transport.startOnNote       = transportSetup.startOnNote && startOnNoteProblem.empty();
    transport.startOnNoteSource = startOnNoteHandle;
    std::vector<CompiledLooper> loopers;
    for (const LooperEntry& entry : looperList) {
        CompiledLooper l;
        l.source      = entry.source;
        l.runtime     = entry.runtime;
        // An input that isn't connected: a handle no live input has, so it records nothing.
        l.input       = entry.setup.source.kind == MidiSourceRef::Kind::All ? kInvalidMidiSource
                        : entry.input != kInvalidMidiSource                 ? entry.input
                                                                            : kSequenceSourceBase;
        l.channelMask = entry.setup.channelMask;
        l.quantize    = entry.setup.quantize;
        l.atBar       = entry.setup.atBar;
        l.fixedLength = entry.setup.fixedLength;
        l.fixedInBars = entry.setup.fixedInBars;
        l.cleanup     = entry.setup.cleanup;
        loopers.push_back(std::move(l));
    }
    return std::make_unique<SequenceSet>(std::move(compiled), std::move(transport), std::move(loopers));
}

void Session::commitSequences() {
    engine.commitSequences(buildSequences());
    sequencesDirty = false;
}

std::vector<std::string> Session::setSetlistTriggers(const std::vector<SetlistTrigger>& triggers) {
    std::vector<std::string> problems;
    setlistControls = triggers;
    setlistSources.clear();
    for (const SetlistTrigger& t : triggers) {
        MidiSourceHandle handle = kInvalidMidiSource;   // All: any input
        if (t.source.kind != MidiSourceRef::Kind::All) {
            std::string problem;
            handle = resolve(t.source, problem);
            if (handle == kInvalidMidiSource) problems.push_back(problem);
        }
        setlistSources.push_back(handle);
    }
    sequencesDirty = true;
    return problems;
}

// --- loopers (docs/looper.md) ----------------------------------------------------------

const Session::LooperEntry* Session::looper(const std::string& id) const noexcept {
    for (const LooperEntry& entry : looperList)
        if (entry.setup.id == id) return &entry;
    return nullptr;
}

Session::LooperEntry* Session::findLooper(const std::string& id) noexcept {
    return const_cast<LooperEntry*>(std::as_const(*this).looper(id));
}

void Session::resolveLooper(LooperEntry& entry) {
    entry.input = kInvalidMidiSource;
    entry.inputProblem.clear();
    if (entry.setup.source.kind != MidiSourceRef::Kind::All) entry.input = resolve(entry.setup.source, entry.inputProblem);
}

std::string Session::addLooper(LooperSetup setup) {
    if (setup.name.empty()) {
        for (const LooperEntry& entry : looperList)   // one renamed "Loop 7" since counts too
            loopNumber = std::max(loopNumber, loopNumberOf(entry.setup.name));
        setup.name = "Loop " + std::to_string(++loopNumber);
    }
    const std::string base = slotIdFrom(setup.name);
    setup.id               = base;
    for (int n = 2; findLooper(setup.id) != nullptr; ++n) setup.id = base + "-" + std::to_string(n);
    std::erase_if(setup.targets, [this](const std::string& row) { return find(row) == nullptr; });
    LooperEntry entry{std::move(setup), nextSequenceSource++, std::make_shared<LooperRuntime>(), kInvalidMidiSource, {}};
    resolveLooper(entry);
    looperList.push_back(std::move(entry));
    graphDirty = sequencesDirty = dirty = true;
    return looperList.back().setup.id;
}

bool Session::setLooper(const LooperSetup& setup) {
    LooperEntry* entry = findLooper(setup.id);
    if (entry == nullptr) return false;
    const bool newInput   = setup.source != entry->setup.source;
    entry->setup          = setup;
    std::erase_if(entry->setup.targets, [this](const std::string& row) { return find(row) == nullptr; });
    if (newInput) resolveLooper(*entry);
    graphDirty = sequencesDirty = dirty = true;   // targets are part of the graph
    return true;
}

bool Session::removeLooper(const std::string& id) {
    const auto it = std::find_if(looperList.begin(), looperList.end(),
                                 [&](const LooperEntry& e) { return e.setup.id == id; });
    if (it == looperList.end()) return false;
    if (id == currentLooperId) setCurrentLooper({});
    looperList.erase(it);   // the engine ends its notes when it adopts the new set
    graphDirty = sequencesDirty = dirty = true;
    return true;
}

bool Session::looperCommand(const std::string& id, LooperCommand command) {
    const LooperEntry* entry = looper(id);
    if (entry == nullptr) return false;
    flush();   // a looper just added must be in the engine first
    return engine.sendLooperCommand(entry->source, command);
}

void Session::setCurrentLooper(const std::string& id) {
    const LooperEntry* entry = looper(id);
    currentLooperId          = entry != nullptr ? id : std::string{};
    engine.setCurrentLooper(entry != nullptr ? entry->source : kInvalidMidiSource);
}

void Session::setClickOutput(const std::string& device) {
    if (device != rigState.saved.clickOutput) rigDirty = true;
    rigState.saved.clickOutput = device;
}

void Session::setClockOutput(const std::string& destination) {
    if (destination != rigState.saved.clockOutput) rigDirty = true;
    rigState.saved.clockOutput = destination;
}

void Session::setClockPublished(bool on) {
    if (on != rigState.saved.clockPublished) rigDirty = true;
    rigState.saved.clockPublished = on;
}

void Session::setClockWhileStopped(bool on) {
    if (on != rigState.saved.clockWhileStopped) rigDirty = true;
    rigState.saved.clockWhileStopped = on;
}

void Session::adoptClickOutput() {
    if (!rigState.saved.clickOutput.empty() || olderClickOutput.empty()) return;
    rigState.saved.clickOutput = olderClickOutput;   // a rack from before the rig had it
    rigDirty                   = true;
}

void Session::setLooperSwitch(const std::optional<SequenceTrigger>& trigger) {
    if (trigger != rigState.saved.looperSwitch) rigDirty = true;
    rigState.saved.looperSwitch = trigger;
    looperSwitchSource          = kInvalidMidiSource;
    looperSwitchIssue.clear();
    if (trigger && trigger->source.kind != MidiSourceRef::Kind::All)
        looperSwitchSource = resolve(trigger->source, looperSwitchIssue);
    sequencesDirty = true;
}

void Session::setControlLinks(ControlScope scope, std::vector<ControlLinkSetup> links) {
    if (scope == ControlScope::Song) {
        if (links != songLinks) dirty = true;
        songLinks = std::move(links);
    } else {
        if (links != rigState.saved.controls) rigDirty = true;
        rigState.saved.controls = std::move(links);
    }
    resolveControlLinks();
    sequencesDirty = true;
}

const std::string& Session::controlLinkProblem(ControlScope scope, std::size_t index) const noexcept {
    static const std::string none;
    const LinkSources& sources = scope == ControlScope::Song ? songLinkSources : rigLinkSources;
    return index < sources.problems.size() ? sources.problems[index] : none;
}

void Session::resolveControlLinks() {
    auto resolveAll = [this](const std::vector<ControlLinkSetup>& links, LinkSources& out) {
        out = LinkSources{};
        for (const ControlLinkSetup& link : links) {
            std::string      problem;
            MidiSourceHandle handle = kInvalidMidiSource;   // All: any input
            if (link.source.kind != MidiSourceRef::Kind::All) handle = resolve(link.source, problem);
            out.handles.push_back(handle);
            out.problems.push_back(std::move(problem));
        }
    };
    resolveAll(songLinks, songLinkSources);
    resolveAll(rigState.saved.controls, rigLinkSources);
}

void Session::setPanicControl(const std::optional<SequenceTrigger>& trigger) {
    if (trigger != rigState.saved.panic) rigDirty = true;
    rigState.saved.panic = trigger;
    panicSource          = kInvalidMidiSource;
    panicIssue.clear();
    if (trigger && trigger->source.kind != MidiSourceRef::Kind::All) panicSource = resolve(trigger->source, panicIssue);
    sequencesDirty = true;
}

// --- helpers -----------------------------------------------------------------------

SlotConfig Session::configOf(const Slot& slot) const {
    SlotConfig config;
    config.plugin                = slot.plugin;
    config.runtime               = slot.runtime;
    config.midiFilter            = slot.saved.filter;
    config.midiFilter.allSources = slot.saved.source.kind == MidiSourceRef::Kind::All;
    config.midiFilter.source     = slot.source;   // invalid when unresolved or None: hears no live input
    for (const SequenceEntry& entry : sequenceList)   // the sequences that play into it
        if (std::find(entry.sequence.targets.begin(), entry.sequence.targets.end(), slot.saved.id) !=
            entry.sequence.targets.end())
            config.sequenceSources.push_back(entry.source);
    for (const LooperEntry& entry : looperList)   // and the loopers
        if (std::find(entry.setup.targets.begin(), entry.setup.targets.end(), slot.saved.id) != entry.setup.targets.end())
            config.sequenceSources.push_back(entry.source);
    config.notePort              = slot.saved.notePort;
    config.firstOutput           = slot.saved.firstOutput;
    for (std::size_t e = 0; e < slot.midiEffects.size() && e < slot.saved.midiEffects.size(); ++e)
        if (slot.midiEffects[e].plugin) {   // missing: passed by; bypassed: runs, and the MIDI goes around it
            config.midiEffects.push_back(slot.midiEffects[e].plugin);
            config.midiEffectBypassed.push_back(slot.saved.midiEffects[e].bypassed);
        }
    for (std::size_t e = 0; e < slot.audioEffects.size() && e < slot.saved.audioEffects.size(); ++e)
        if (slot.audioEffects[e].plugin) {   // missing: passed by; bypassed: runs, and the audio goes around it
            config.audioEffects.push_back(slot.audioEffects[e].plugin);
            config.audioEffectBypassed.push_back(slot.saved.audioEffects[e].bypassed);
        }
    return config;
}

std::unique_ptr<EngineGraph> Session::buildGraph() const {
    std::vector<SlotConfig> configs;
    for (const Slot& slot : loaded)
        if (slot.plugin) configs.push_back(configOf(slot));
    configs.insert(configs.end(), draining.begin(), draining.end());   // ringing out after them
    std::vector<BusConfig> buses;
    if (rigLoaded)
        for (std::size_t b = 0; b < kRigBuses; ++b) {
            BusConfig bus;
            for (std::size_t e = 0; e < RigBus::kEffects; ++e) bus.effects[e] = rigState.effects[b][e].plugin;
            bus.runtime     = rigState.returns[b];
            bus.firstOutput = rigState.saved.buses[b].firstOutput;
            bus.preFader    = rigState.saved.buses[b].preFader;
            buses.push_back(std::move(bus));
        }
    return std::make_unique<EngineGraph>(std::move(configs), std::move(buses));
}

void Session::commitGraph() {
    engine.commit(buildGraph());
    graphDirty = false;
}

void Session::resolveSource(Slot& slot) {
    slot.source = kInvalidMidiSource;
    slot.sourceProblem.clear();
    if (slot.saved.source.kind == MidiSourceRef::Kind::Sequence) {   // load() converts these; never kept
        slot.saved.source = MidiSourceRef{MidiSourceRef::Kind::None, {}};
        return;
    }
    if (slot.saved.source.kind != MidiSourceRef::Kind::All && slot.saved.source.kind != MidiSourceRef::Kind::None)
        slot.source = resolve(slot.saved.source, slot.sourceProblem);
}

std::shared_ptr<HostedPlugin> Session::createPlugin(const PluginDescriptor& wanted, std::string& problem,
                                                    std::vector<PluginDescriptor>& scanned, bool& haveScan) {
    if (!wanted.path.empty())
        if (std::unique_ptr<HostedPlugin> plugin = factory.create(wanted, host)) return plugin;

    if (!haveScan) {
        scanned  = factory.scan();
        haveScan = true;
    }
    for (const PluginDescriptor& found : scanned)
        if (found.format == wanted.format && found.id == wanted.id)
            if (std::unique_ptr<HostedPlugin> plugin = factory.create(found, host)) return plugin;

    problem = "plugin '" + wanted.id + "' isn't installed or failed to load";
    return nullptr;
}

std::vector<std::string> Session::resolveTriggers(SequenceEntry& entry) {
    return resolveTriggerList(entry.sequence.triggers, entry.triggerSources);
}

std::vector<std::string> Session::resolveTriggerList(const std::vector<SequenceTrigger>& triggers,
                                                     std::vector<MidiSourceHandle>&      handles) {
    std::vector<std::string> problems;
    handles.clear();
    for (const SequenceTrigger& t : triggers) {
        MidiSourceHandle handle = kInvalidMidiSource;   // All: any input
        if (t.source.kind == MidiSourceRef::Kind::Sequence) {
            problems.push_back("a sequence can't trigger one");
        } else if (t.source.kind != MidiSourceRef::Kind::All) {
            std::string problem;
            handle = resolve(t.source, problem);
            if (handle == kInvalidMidiSource) problems.push_back(problem);
        }
        handles.push_back(handle);
    }
    return problems;
}

// The transport's triggers and start-on-note input, resolved like a sequence's.
std::vector<std::string> Session::resolveTransport() {
    std::vector<std::string> problems = resolveTriggerList(transportSetup.triggers, transportTriggerSources);
    startOnNoteHandle                 = kInvalidMidiSource;   // any input
    startOnNoteProblem.clear();
    const MidiSourceRef& from = transportSetup.startOnNoteSource;
    if (transportSetup.startOnNote && from.kind != MidiSourceRef::Kind::All) {
        startOnNoteHandle = resolve(from, startOnNoteProblem);
        if (startOnNoteHandle == kInvalidMidiSource) problems.push_back("start on first note: " + startOnNoteProblem);
    }
    return problems;
}

std::vector<std::string> Session::sourceProblems(const Rack& rack) {
    std::vector<std::string> problems;
    auto check = [&](const MidiSourceRef& ref, const std::string& what, const std::string& after) {
        if (ref.kind != MidiSourceRef::Kind::Device && ref.kind != MidiSourceRef::Kind::Virtual) return;
        std::string problem;
        if (resolve(ref, problem) == kInvalidMidiSource) problems.push_back(what + problem + after);
    };
    for (const RackSlot& slot : rack.slots)
        check(slot.source, "slot '" + slot.id + "': ", "; this slot will hear nothing from it");
    for (const LooperSetup& looper : rack.loopers)
        check(looper.source, "looper '" + looper.name + "': ", "; it records nothing from it");
    for (const Sequence& seq : rack.sequences)
        for (const SequenceTrigger& t : seq.triggers)
            check(t.source, "sequence '" + seq.id + "': a MIDI trigger won't act: ", "");
    for (const SequenceTrigger& t : rack.transport.triggers)
        check(t.source, "transport: a MIDI control won't act: ", "");
    if (rack.transport.startOnNote)
        check(rack.transport.startOnNoteSource, "transport: a MIDI control won't act: start on first note: ", "");
    for (const ControlLinkSetup& link : rack.controls) check(link.source, "a control link won't act: ", "");
    return problems;
}

std::vector<std::string> Session::runningProblems() {
    std::vector<std::string> problems;
    Rack                     shape;   // the setup, without plugin states (no saveState() needed)
    for (const Slot& slot : loaded) {
        if (!slot.loadProblem.empty())
            problems.push_back("slot '" + slot.saved.id + "': " + slot.loadProblem + "; kept as a placeholder (not running)");
        else
            shape.slots.push_back(slot.saved);
        for (std::size_t e = 0; e < slot.midiEffects.size() && e < slot.saved.midiEffects.size(); ++e)
            if (!slot.midiEffects[e].loadProblem.empty())
                problems.push_back("slot '" + slot.saved.id + "', MIDI effect '" + slot.saved.midiEffects[e].id +
                                   "': " + slot.midiEffects[e].loadProblem + "; kept, and the row's MIDI passes it by");
        for (std::size_t e = 0; e < slot.audioEffects.size() && e < slot.saved.audioEffects.size(); ++e)
            if (!slot.audioEffects[e].loadProblem.empty())
                problems.push_back("slot '" + slot.saved.id + "', audio effect '" + slot.saved.audioEffects[e].id +
                                   "': " + slot.audioEffects[e].loadProblem + "; kept, and the row's audio passes it by");
    }
    for (const SequenceEntry& entry : sequenceList) shape.sequences.push_back(entry.sequence);
    for (const LooperEntry& entry : looperList) shape.loopers.push_back(entry.setup);
    shape.transport = transportSetup;
    shape.controls  = songLinks;
    for (std::string& problem : sourceProblems(shape)) problems.push_back(std::move(problem));
    return problems;
}

namespace {

// "<device>:<port>" at its first colon (ports may have colons; devices rarely do).
std::pair<std::string, std::string> splitDeviceId(const std::string& id) {
    const std::size_t colon = id.find(':');
    if (colon == std::string::npos) return {id, {}};
    return {id.substr(0, colon), id.substr(colon + 1)};
}

bool isAddress(const std::string& id) {   // "14:0": a client and port number, not names
    const auto [client, port] = splitDeviceId(id);
    auto digits = [](const std::string& s) {
        return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
    };
    return digits(client) && digits(port);
}

} // namespace

std::string findDeviceByName(const std::string& id, const std::vector<MidiSourceInfo>& listed) {
    if (id.empty() || isAddress(id)) return {};
    const auto [device, port] = splitDeviceId(id);
    const MidiSourceInfo* firstOfDevice = nullptr;
    for (const MidiSourceInfo& info : listed) {
        const auto [d, p] = splitDeviceId(info.id);
        if (d != device) continue;
        if (!port.empty() && p == port) return info.id;   // the same port of the same device
        if (firstOfDevice == nullptr) firstOfDevice = &info;
    }
    if (firstOfDevice != nullptr) return firstOfDevice->id;
    if (port.empty()) return {};
    const MidiSourceInfo* onlyPort = nullptr;
    for (const MidiSourceInfo& info : listed)
        if (splitDeviceId(info.id).second == port) {
            if (onlyPort != nullptr) return {};   // two devices have it: which one is a guess
            onlyPort = &info;
        }
    return onlyPort != nullptr ? onlyPort->id : std::string{};
}

MidiSourceHandle Session::resolve(const MidiSourceRef& ref, std::string& problem) {
    if (ref.kind == MidiSourceRef::Kind::Sequence) {
        if (const SequenceEntry* entry = sequence(ref.name)) return entry->source;
        problem = "there's no sequence '" + ref.name + "'";
        return kInvalidMidiSource;
    }
    const std::string key = keyOf(ref);
    if (const auto it = openSources.find(key); it != openSources.end()) {
        if (lostSources.count(key) == 0) return it->second;
        problem = "MIDI device '" + ref.name + "' isn't connected";   // it left (syncMidi())
        return kInvalidMidiSource;
    }
    if (ref.kind == MidiSourceRef::Kind::Device) {
        if (const MidiSourceHandle handle = midi.open(ref.name); handle != kInvalidMidiSource) {
            addOpenSource(ref, handle);
            return handle;
        }
        // Not there under its id: under another, by name? The rack keeps its id.
        if (const std::string other = findDeviceByName(ref.name, midi.enumerate()); !other.empty() && other != ref.name)
            return resolve(MidiSourceRef{MidiSourceRef::Kind::Device, other}, problem);
        problem = "MIDI device '" + ref.name + "' isn't connected";
    } else {
        problem = "there's no virtual input '" + ref.name + "'";
    }
    return kInvalidMidiSource;
}

} // namespace stagehand
