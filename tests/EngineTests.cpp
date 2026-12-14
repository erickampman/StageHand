// Engine tests with a fake plugin: sample-accurate MIDI placement (one period
// behind), block splitting, routing through filters and dialects, output mixing,
// and the commit / adopt / retire lifecycle. No JACK, ALSA or real plugins.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

#include "Check.h"
#include "uw/ump/Ump.h"
#include "Core/UwNames.h"
#include "Engine/Engine.h"
#include "FakePlugin.h"

using namespace stagehand;
using stagehand::test::FakeEffect;
using stagehand::test::FakeNoteEffect;
using stagehand::test::FakePlugin;

namespace {

// Output buffers plus a context pointing at them.
struct Block {
    Block(std::uint32_t frames, double rate, Nanoseconds start, std::uint32_t outputs = 2)
        : samples(outputs, std::vector<float>(frames, 9.0f)), pointers(outputs) {
        for (std::uint32_t c = 0; c < outputs; ++c) pointers[c] = samples[c].data();
        ctx.frameCount      = frames;
        ctx.blockStartTime  = start;
        ctx.time.sampleRate = rate;
        ctx.output          = AudioBuffer{pointers.data(), outputs, frames};
    }
    std::vector<std::vector<float>> samples;
    std::vector<float*>             pointers;
    AudioCallbackContext            ctx;
};

TimedMidiMessage note(Nanoseconds time, std::uint8_t noteNumber, std::uint8_t channel = 0) {
    TimedMidiMessage m;
    m.captureTime       = time;
    m.message.words[0]  = 0x20900064u | (std::uint32_t{channel} << 16) | (std::uint32_t{noteNumber} << 8);
    m.message.wordCount = 1;
    return m;
}

std::unique_ptr<EngineGraph> graphOf(std::vector<SlotConfig> slots) {
    return std::make_unique<EngineGraph>(std::move(slots));
}

SlotConfig slotFor(const std::shared_ptr<FakePlugin>& plugin) {
    SlotConfig slot;
    slot.plugin = plugin;
    return slot;
}

constexpr Nanoseconds T  = 1'000'000'000;   // an arbitrary block start
constexpr Nanoseconds ms = 1'000'000;

void testOnePeriodBehind() {
    auto engine = std::make_unique<Engine>();
    auto plugin = std::make_shared<FakePlugin>();
    engine->commit(graphOf({slotFor(plugin)}));

    // 48 kHz, 480 frames = 10 ms: MIDI captured in [T-10ms, T) plays in this block.
    engine->onMidi(1, note(T - 20 * ms, 59));    // older than the window: late, offset 0
    engine->onMidi(1, note(T - 10 * ms, 60));    // window start: offset 0
    engine->onMidi(1, note(T - 5 * ms, 61));     // mid-window: offset 240
    engine->onMidi(1, note(T - 1, 62));          // just before T: offset 479
    engine->onMidi(1, note(T + 1 * ms, 63));     // at/after T: next block

    Block first(480, 48000.0, T);
    engine->process(first.ctx);
    CHECK(plugin->calls.size() == 1);
    const std::vector<Event>& events = plugin->calls[0].events;
    CHECK(events.size() == 4);
    if (events.size() == 4) {
        CHECK(ump::noteNumber(events[0].midi) == 59 && events[0].sampleOffset == 0);
        CHECK(ump::noteNumber(events[1].midi) == 60 && events[1].sampleOffset == 0);
        CHECK(ump::noteNumber(events[2].midi) == 61 && events[2].sampleOffset == 240);
        CHECK(ump::noteNumber(events[3].midi) == 62 && events[3].sampleOffset == 479);
    }
    CHECK(engine->stats().lateMidi == 1);

    Block second(480, 48000.0, T + 10 * ms);   // window [T, T+10ms): +1 ms = offset 48
    engine->process(second.ctx);
    CHECK(plugin->calls.size() == 2);
    CHECK(plugin->calls[1].events.size() == 1);
    if (plugin->calls[1].events.size() == 1) {
        CHECK(ump::noteNumber(plugin->calls[1].events[0].midi) == 63);
        CHECK(plugin->calls[1].events[0].sampleOffset == 48);
    }
}

// The backend's side of the convention (AudioBackend.h, docs/macos.md
// decision 4): a block's time is when its period began, so MIDI captured
// during one period plays in the next block at the same offset in its
// period: a constant latency of one period, every block, nothing late and
// nothing lost. A backend passing the output's time instead (later by the
// buffer and the latency) would break this; so would one passing the end of
// the period.
void testCaptureToBlock() {
    auto engine = std::make_unique<Engine>();
    auto plugin = std::make_shared<FakePlugin>();
    engine->commit(graphOf({slotFor(plugin)}));

    constexpr std::uint32_t kFrames = 256;
    constexpr double        kRate   = 48000.0;
    const Nanoseconds       period  = std::llround(kFrames * 1e9 / kRate);   // 5.33 ms
    const std::uint32_t     offsets[] = {0, 1, 100, 255};
    std::uint8_t            noteNumber = 40;
    for (int k = 0; k < 6; ++k) {
        const Nanoseconds start = T + k * period;
        if (k > 0) {   // what this block plays was captured during the period before it
            Block block(kFrames, kRate, start);
            engine->process(block.ctx);
        }
        // Captured during period k, as the MIDI thread would stamp it.
        for (const std::uint32_t offset : offsets)
            engine->onMidi(1, note(start + std::llround(offset * 1e9 / kRate) + 1, noteNumber++));
    }
    CHECK(engine->stats().lateMidi == 0);
    CHECK(plugin->calls.size() == 5);
    std::uint8_t expected = 40;
    for (const auto& call : plugin->calls) {
        CHECK(call.events.size() == 4);
        for (std::size_t i = 0; i < call.events.size() && i < 4; ++i) {
            CHECK(ump::noteNumber(call.events[i].midi) == expected++);
            CHECK(call.events[i].sampleOffset == offsets[i]);
        }
    }
}

void testBlockSplitting() {
    auto engine = std::make_unique<Engine>();
    auto plugin = std::make_shared<FakePlugin>();
    engine->commit(graphOf({slotFor(plugin)}));

    // 1 MHz makes 1 frame = 1000 ns, so offsets are exact.
    const std::uint32_t frames      = kMaxPluginBlockFrames + 100;
    const Nanoseconds   windowStart = T - Nanoseconds{frames} * 1000;
    engine->onMidi(1, note(windowStart + 8200 * 1000 + 500, 64));   // offset 8200

    Block block(frames, 1'000'000.0, T);
    block.ctx.time.samplePosition = 5000;
    engine->process(block.ctx);
    CHECK(plugin->calls.size() == 2);
    if (plugin->calls.size() == 2) {
        CHECK(plugin->calls[0].frames == kMaxPluginBlockFrames && plugin->calls[0].events.empty());
        CHECK(plugin->calls[1].frames == 100);
        CHECK(plugin->calls[1].position == 5000 + kMaxPluginBlockFrames);
        CHECK(plugin->calls[1].events.size() == 1);
        if (!plugin->calls[1].events.empty())
            CHECK(plugin->calls[1].events[0].sampleOffset == 8200 - kMaxPluginBlockFrames);
    }
}

void testRoutingAndDialects() {
    auto engine = std::make_unique<Engine>();
    auto a = std::make_shared<FakePlugin>(2, NoteDialect::Midi | NoteDialect::Midi2);
    auto b = std::make_shared<FakePlugin>(2, NoteDialect::Midi);   // MIDI 1.0 only
    SlotConfig slotA = slotFor(a);
    slotA.midiFilter.channelMask = 0x0001;    // channel 1 only
    SlotConfig slotB = slotFor(b);
    slotB.midiFilter.noteLow = 60;            // split: 60 and up
    engine->commit(graphOf({slotA, slotB}));

    engine->onMidi(1, note(T - 9 * ms, 50, 0));   // ch1 note 50: A yes, B no (below split)
    engine->onMidi(1, note(T - 8 * ms, 70, 1));   // ch2 note 70: A no (channel), B yes
    TimedMidiMessage midi2;                        // MIDI 2.0 ch1 note 72
    midi2.captureTime       = T - 7 * ms;
    midi2.message.words[0]  = 0x40904800;
    midi2.message.words[1]  = 0x80000000;
    midi2.message.wordCount = 2;
    engine->onMidi(1, midi2);                     // A as-is; B downconverted (MIDI 1.0 only)

    Block block(480, 48000.0, T);
    engine->process(block.ctx);
    CHECK(a->calls.size() == 1 && a->calls[0].events.size() == 2);
    CHECK(b->calls.size() == 1 && b->calls[0].events.size() == 2);
    if (b->calls.size() == 1 && b->calls[0].events.size() == 2) {
        CHECK(ump::noteNumber(b->calls[0].events[0].midi) == 70);
        CHECK(b->calls[0].events[1].midi.words[0] == 0x20904840);   // note 72, vel 0x8000 -> 64
    }
    CHECK(engine->stats().unsupportedDialect == 0);
}

// Each slot gets each message in a form its note port takes.
void testTranslation() {
    auto engine = std::make_unique<Engine>();
    auto midi1  = std::make_shared<FakePlugin>(2, NoteDialect::Midi);
    auto midi2  = std::make_shared<FakePlugin>(2, NoteDialect::Midi2);
    engine->commit(graphOf({slotFor(midi1), slotFor(midi2)}));

    engine->onMidi(1, note(T - 9 * ms, 60));      // MIDI 1.0 note-on, vel 100
    TimedMidiMessage rpn;                          // MIDI 2.0 RPN 0:0 = 2 semitones
    rpn.captureTime       = T - 8 * ms;
    rpn.message.words[0]  = 0x40200000;
    rpn.message.words[1]  = 0x04000000;
    rpn.message.wordCount = 2;
    engine->onMidi(1, rpn);
    TimedMidiMessage cc101 = note(T - 7 * ms, 0);  // MIDI 1.0 CC 101 = 0
    cc101.message.words[0] = 0x20B06500;
    engine->onMidi(1, cc101);

    Block block(480, 48000.0, T);
    engine->process(block.ctx);

    // MIDI 1.0 plugin: note as-is, RPN expanded to CC 101/100/6/38, CC 101 as-is.
    CHECK(midi1->calls.size() == 1 && midi1->calls[0].events.size() == 6);
    if (midi1->calls.size() == 1 && midi1->calls[0].events.size() == 6) {
        const std::vector<Event>& e = midi1->calls[0].events;
        CHECK(e[0].midi.words[0] == 0x20903C64);
        CHECK(e[1].midi.words[0] == 0x20B06500 && e[4].midi.words[0] == 0x20B02600);
        CHECK(e[1].sampleOffset == e[4].sampleOffset);   // an expansion shares its offset
        CHECK(e[5].midi.words[0] == 0x20B06500);
    }
    // MIDI 2.0 plugin: note upconverted, RPN as-is, CC 101 absorbed (nothing).
    CHECK(midi2->calls.size() == 1 && midi2->calls[0].events.size() == 2);
    if (midi2->calls.size() == 1 && midi2->calls[0].events.size() == 2) {
        CHECK(midi2->calls[0].events[0].midi.words[0] == 0x40903C00);
        CHECK(midi2->calls[0].events[0].midi.words[1] == 0xC9240000);
        CHECK(midi2->calls[0].events[1].midi.words[0] == 0x40200000);
    }
    CHECK(engine->stats().unsupportedDialect == 0);
}

// A note-off goes wherever its note-on went, at the note each plugin got, even
// after the graph (filters, transposes) changed in between.
void testHeldNotes() {
    auto engine = std::make_unique<Engine>();
    auto low    = std::make_shared<FakePlugin>();
    auto high   = std::make_shared<FakePlugin>();
    SlotConfig lowSlot  = slotFor(low);
    lowSlot.midiFilter.noteHigh = 59;
    SlotConfig highSlot = slotFor(high);
    highSlot.midiFilter.noteLow   = 60;
    highSlot.midiFilter.transpose = 2;
    engine->commit(graphOf({lowSlot, highSlot}));

    engine->onMidi(1, note(T - 5 * ms, 60));      // plays `high`, as note 62
    Block first(480, 48000.0, T);
    engine->process(first.ctx);
    CHECK(high->calls.size() == 1 && high->calls[0].events.size() == 1);
    CHECK(low->calls.size() == 1 && low->calls[0].events.empty());

    // Move the split and change the transpose while the key is down.
    SlotConfig lowAll  = slotFor(low);             // now takes every note
    SlotConfig highNow = slotFor(high);
    highNow.midiFilter.channelMask = 0;            // now hears nothing
    highNow.midiFilter.transpose   = 5;
    engine->commit(graphOf({lowAll, highNow}));

    TimedMidiMessage off = note(T + 5 * ms, 60);   // MIDI 1.0 note-off (vel 0)
    off.message.words[0] = 0x20903C00;
    engine->onMidi(1, off);
    Block second(480, 48000.0, T + 10 * ms);
    engine->process(second.ctx);

    CHECK(high->calls.size() == 2 && high->calls[1].events.size() == 1);   // the note-off still arrives
    if (high->calls.size() == 2 && high->calls[1].events.size() == 1) {
        CHECK(ump::isNoteOff(high->calls[1].events[0].midi));
        CHECK(ump::noteNumber(high->calls[1].events[0].midi) == 62);      // the note it got, not 65
    }
    CHECK(low->calls.size() == 2 && low->calls[1].events.empty());         // and nowhere else
}

void testTransposeKeepsPitchAttribute() {
    auto engine = std::make_unique<Engine>();
    auto plugin = std::make_shared<FakePlugin>();
    SlotConfig slot = slotFor(plugin);
    slot.midiFilter.transpose = 2;
    engine->commit(graphOf({slot}));

    TimedMidiMessage m;   // MIDI 2.0 note 61 with pitch 7.9 = 61.5
    m.captureTime       = T - 5 * ms;
    m.message.words[0]  = 0x40903D03;
    m.message.words[1]  = 0x80007B00;
    m.message.wordCount = 2;
    engine->onMidi(1, m);

    Block block(480, 48000.0, T);
    engine->process(block.ctx);
    CHECK(plugin->calls.size() == 1 && plugin->calls[0].events.size() == 1);
    if (!plugin->calls.empty() && plugin->calls[0].events.size() == 1) {
        const MidiMessage& out = plugin->calls[0].events[0].midi;
        CHECK(ump::noteNumber(out) == 63);
        CHECK((out.words[1] & 0xFFFF) == ((63u << 9) | 256u));   // 63.5
    }
}

void testMixing() {
    auto engine = std::make_unique<Engine>();
    auto loud   = std::make_shared<FakePlugin>(2, NoteDialect::Midi, 1.0f);
    auto quiet  = std::make_shared<FakePlugin>(2, NoteDialect::Midi, 0.25f);
    auto mono   = std::make_shared<FakePlugin>(1, NoteDialect::Midi, 0.5f);
    SlotConfig a = slotFor(loud);
    a.runtime    = std::make_shared<SlotRuntime>(0.5f);
    SlotConfig b = slotFor(quiet);
    SlotConfig c = slotFor(mono);   // mono feeds outputs 1 and 2
    engine->commit(graphOf({a, b, c}));

    Block block(64, 48000.0, T);   // buffers start at 9.0: the engine must clear them
    engine->process(block.ctx);
    CHECK(block.samples[0][0] == 1.25f && block.samples[0][63] == 1.25f);   // 0.5 + 0.25 + 0.5
    CHECK(block.samples[1][0] == 1.25f);
    const LevelMeter::Reading master = engine->outputMeter().take();
    CHECK(master.peak[0] == 1.25f && master.peak[1] == 1.25f && master.clipped);
    CHECK(engine->outputMeter().take().peak[0] == 0.0f);   // reset by the first take()
}

// Feed `frames` more frames through the engine in blocks of 64; append output 1.
void run(Engine& engine, std::uint32_t frames, std::vector<float>& out) {
    for (std::uint32_t done = 0; done < frames; done += 64) {
        Block block(64, 48000.0, T);
        engine.process(block.ctx);
        CHECK(block.samples[0] == block.samples[1]);
        out.insert(out.end(), block.samples[0].begin(), block.samples[0].end());
    }
}

void testGainRamp() {
    auto engine  = std::make_unique<Engine>();
    auto plugin  = std::make_shared<FakePlugin>(2, NoteDialect::Midi, 1.0f);
    auto runtime = std::make_shared<SlotRuntime>(1.0f);
    SlotConfig slot = slotFor(plugin);
    slot.runtime    = runtime;
    engine->commit(graphOf({slot}));

    std::vector<float> out;
    run(*engine, 64, out);
    CHECK(out.front() == 1.0f && out.back() == 1.0f);   // steady: no ramp

    // 1 -> 0: 10 ms at 48 kHz = 480 samples, bounded steps, landing exactly on 0.
    constexpr float step = 1.0f / 480.0f;
    out.clear();
    runtime->targetGain.store(0.0f);
    run(*engine, 512, out);
    CHECK(out[0] < 1.0f && out[0] > 1.0f - 1.5f * step);
    bool bounded = true;
    for (std::size_t f = 1; f < out.size(); ++f)
        bounded = bounded && out[f] <= out[f - 1] && out[f - 1] - out[f] <= 1.5f * step;
    CHECK(bounded);
    CHECK(out[478] > 0.0f && out[479] == 0.0f && out.back() == 0.0f);

    // Retarget mid-ramp: 0 -> 1, then after half of it (at ~0.5) back to 0.25.
    // The new ramp starts where the gain is and still takes 480 samples.
    out.clear();
    runtime->targetGain.store(1.0f);
    run(*engine, 256, out);   // 256 of 480 samples: ~0.53
    const float reached = out.back();
    CHECK(reached > 0.5f && reached < 0.55f);
    runtime->targetGain.store(0.25f);
    out.clear();
    run(*engine, 512, out);
    CHECK(out[0] < reached && reached - out[0] < 1.5f * step);
    CHECK(out[478] != 0.25f && out[479] == 0.25f && out.back() == 0.25f);

    // The ramp survives a commit: a new graph with the same runtime picks up
    // mid-ramp instead of jumping.
    runtime->targetGain.store(1.0f);
    out.clear();
    run(*engine, 128, out);
    const float before = out.back();
    engine->commit(graphOf({slot}));
    out.clear();
    run(*engine, 64, out);
    CHECK(out[0] > before && out[0] - before < 1.5f * step);
    engine->collect();
}

// Mute: the plugin's held notes end at once, new note-ons don't reach it, and
// once it's quiet (or after kMaxMutedSeconds) it isn't run, except for a block
// that brings it events. Unmuting resumes it.
void testMute() {
    auto engine  = std::make_unique<Engine>();
    auto loud    = std::make_shared<FakePlugin>(2, NoteDialect::Midi, 1.0f);   // never quiet
    auto quiet   = std::make_shared<FakePlugin>(2, NoteDialect::Midi, 0.0f);
    SlotConfig a = slotFor(loud), b = slotFor(quiet);
    a.runtime    = std::make_shared<SlotRuntime>(1.0f);
    b.runtime    = std::make_shared<SlotRuntime>(1.0f);
    engine->commit(graphOf({a, b}));
    auto block = [&] {
        Block blk(64, 48000.0, T);
        engine->process(blk.ctx);
    };
    auto mute = [](SlotConfig& s, bool on) {
        s.runtime->targetGain.store(on ? 0.0f : 1.0f);
        s.runtime->muted.store(on);
    };

    engine->onMidi(1, note(T - 5 * ms, 60));
    block();
    CHECK(loud->calls.back().events.size() == 1);   // 60 is held

    // Muted: a note-off for 60 at the block's start, MIDI 1.0 as the port takes it.
    mute(a, true);
    mute(b, true);
    loud->calls.clear();
    block();
    CHECK(loud->calls.size() == 1 && loud->calls[0].events.size() == 1);
    if (!loud->calls.empty() && !loud->calls[0].events.empty()) {
        const MidiMessage& off = loud->calls[0].events[0].midi;
        CHECK(ump::isNoteOff(off) && ump::noteNumber(off) == 60 && loud->calls[0].events[0].sampleOffset == 0);
        CHECK(ump::messageType(off) == ump::MessageType::Midi1ChannelVoice);
    }
    CHECK(quiet->calls.back().events.size() == 1);   // it held 60 too

    // A note-on while muted reaches neither.
    loud->calls.clear();
    quiet->calls.clear();
    engine->onMidi(1, note(T - 5 * ms, 62));
    block();
    CHECK(loud->calls.size() == 1 && loud->calls[0].events.empty());
    CHECK(quiet->calls.size() == 1 && quiet->calls[0].events.empty());

    // The quiet one stops being run after 0.2 s (plus the 10 ms fade); the loud
    // one only after 5 s.
    for (int i = 0; i < 48000 * 3 / 10 / 64; ++i) block();   // 0.3 s
    quiet->calls.clear();
    block();
    CHECK(quiet->calls.empty() && quiet->stops == 1 && !quiet->processing);
    CHECK(loud->stops == 0);
    for (int i = 0; i < 48000 * 5 / 64; ++i) block();
    loud->calls.clear();
    block();
    CHECK(loud->calls.empty() && loud->stops == 1);

    // Suspended, it still runs for a block that brings it something (a sustain
    // pedal), then stops again.
    TimedMidiMessage pedal;
    pedal.captureTime       = T - 5 * ms;
    pedal.message.words[0]  = 0x20B04000u;   // CC 64, value 0
    pedal.message.wordCount = 1;
    engine->onMidi(1, pedal);
    block();
    CHECK(quiet->calls.size() == 1 && quiet->calls[0].events.size() == 1 && quiet->stops == 2);

    // Unmuted: run again, and notes reach it.
    mute(b, false);
    quiet->calls.clear();
    engine->onMidi(1, note(T - 5 * ms, 64));
    block();
    CHECK(quiet->calls.size() == 1 && quiet->calls[0].events.size() == 1 && quiet->processing);

    engine->commit(nullptr);
    block();
    engine->collect();
}

// Draining (docs/setlists.md, section 3): a slot of the rack switched away
// from hears no new note-ons, but a held key's note-off and the pedal still
// reach it; its gain stays; it's finished once quiet (0.2 s) or after 8 s. A
// slot new in a graph is sent the pedals held down (edge case 2).
void testDraining() {
    auto engine = std::make_unique<Engine>();
    auto loud   = std::make_shared<FakePlugin>(2, NoteDialect::Midi, 1.0f);    // never quiet
    auto quiet  = std::make_shared<FakePlugin>(2, NoteDialect::Midi, 0.0f);
    auto next   = std::make_shared<FakePlugin>(2, NoteDialect::Midi2, 0.5f);   // the next song: MIDI 2.0
    SlotConfig a = slotFor(loud), b = slotFor(quiet), c = slotFor(next);
    a.runtime    = std::make_shared<SlotRuntime>(1.0f);
    b.runtime    = std::make_shared<SlotRuntime>(1.0f);
    c.runtime    = std::make_shared<SlotRuntime>(1.0f);
    engine->commit(graphOf({a, b}));
    std::vector<float> last(2);
    auto block = [&] {
        Block blk(64, 48000.0, T);
        engine->process(blk.ctx);
        last = {blk.samples[0].back(), blk.samples[1].back()};
    };
    auto cc = [](std::uint8_t controller, std::uint8_t value) {
        TimedMidiMessage m;
        m.captureTime       = T - 5 * ms;
        m.message.words[0]  = 0x20B00000u | (std::uint32_t{controller} << 8) | value;
        m.message.wordCount = 1;
        return m;
    };

    engine->onMidi(1, note(T - 5 * ms, 60));   // held across the switch
    engine->onMidi(1, cc(64, 127));            // sustain down
    engine->onMidi(1, cc(1, 90));              // the mod wheel: not a pedal
    block();

    // The switch: one graph with the next song's slot and the old ones draining.
    a.draining = b.draining = true;
    engine->commit(graphOf({c, a, b}));
    loud->calls.clear();
    engine->onMidi(1, note(T - 5 * ms, 62));   // a new note: the next song's only
    block();
    CHECK(next->calls.size() == 1 && next->calls[0].events.size() == 2);
    if (next->calls.size() == 1 && next->calls[0].events.size() == 2) {
        const MidiMessage& pedal = next->calls[0].events[0].midi;   // first, at the block's start
        CHECK(ump::messageType(pedal) == ump::MessageType::Midi2ChannelVoice &&
              ump::status(pedal) == ump::Status::ControlChange && ((pedal.words[0] >> 8) & 0x7F) == 64);
        CHECK(next->calls[0].events[0].sampleOffset == 0 && ump::isNoteOn(next->calls[0].events[1].midi));
    }
    CHECK(loud->calls.size() == 1 && loud->calls[0].events.empty());
    CHECK(last[0] == 1.5f);   // its gain kept: the old slot rings at full level

    // The held key's note-off and the pedal-up reach the old patch; the
    // pedal-up reaches the new one too, which only learns of the pedal once.
    loud->calls.clear();
    next->calls.clear();
    TimedMidiMessage off = note(T - 5 * ms, 60);
    off.message.words[0] = 0x20803C00u;
    engine->onMidi(1, off);
    engine->onMidi(1, cc(64, 0));
    block();
    CHECK(loud->calls.size() == 1 && loud->calls[0].events.size() == 2);
    if (loud->calls.size() == 1 && loud->calls[0].events.size() == 2) {
        CHECK(ump::isNoteOff(loud->calls[0].events[0].midi) && ump::noteNumber(loud->calls[0].events[0].midi) == 60);
        CHECK(ump::status(loud->calls[0].events[1].midi) == ump::Status::ControlChange);
    }
    CHECK(next->calls.size() == 1 && next->calls[0].events.size() == 1);   // the pedal-up only

    // The quiet one finishes after 0.2 s; the loud one only at the 8 s cap.
    for (int i = 0; i < 48000 * 3 / 10 / 64; ++i) block();   // 0.3 s
    CHECK(b.runtime->drained.load() && quiet->stops == 1 && !quiet->processing);
    CHECK(!a.runtime->drained.load() && loud->stops == 0);
    for (int i = 0; i < 48000 * 8 / 64; ++i) block();
    CHECK(a.runtime->drained.load() && loud->stops == 1);
    loud->calls.clear();
    block();
    CHECK(loud->calls.empty());   // not run any more

    // A draining slot muted (a further switch) finishes through the mute path.
    auto other = std::make_shared<FakePlugin>(2, NoteDialect::Midi, 0.0f);
    SlotConfig d = slotFor(other);
    d.runtime    = std::make_shared<SlotRuntime>(1.0f);
    d.draining   = true;
    engine->commit(graphOf({c, d}));
    block();
    d.runtime->targetGain.store(0.0f);
    d.runtime->muted.store(true);
    for (int i = 0; i < 48000 * 3 / 10 / 64; ++i) block();
    CHECK(d.runtime->drained.load() && other->stops == 1);

    engine->commit(nullptr);
    block();
    engine->collect();
}

// The setlist's triggers (docs/setlists.md, section 4): matched before the
// rack's (a transport trigger on the same pedal doesn't act), passed to the
// main thread, and going nowhere else; Program Change carries its number.
void testSetlistTriggers() {
    auto engine = std::make_unique<Engine>();
    auto plugin = std::make_shared<FakePlugin>(2, NoteDialect::Midi);
    engine->commit(graphOf({slotFor(plugin)}));
    TransportControl control;
    control.triggers.push_back(CompiledSequence::Trigger{1, SequenceTrigger::Action::Start,
                                                         SequenceTrigger::Control::Controller, 0, 0, 80});
    control.setlist.push_back(CompiledSetlistTrigger{1, SetlistTrigger::Action::Next,
                                                     SequenceTrigger::Control::Controller, 0, 0, 80});
    control.setlist.push_back(CompiledSetlistTrigger{kInvalidMidiSource, SetlistTrigger::Action::Song,
                                                     SequenceTrigger::Control::Note, 0, 15, 0});
    engine->commitSequences(std::make_unique<SequenceSet>(std::vector<CompiledSequence>{}, control));
    auto send = [&](std::uint32_t word) {
        TimedMidiMessage m;
        m.captureTime       = T - 5 * ms;
        m.message.words[0]  = word;
        m.message.wordCount = 1;
        engine->onMidi(1, m);
        Block blk(64, 48000.0, T);
        engine->process(blk.ctx);
    };

    send(0x20B0507Fu);   // CC 80 pressed
    Engine::SetlistRequest request;
    CHECK(engine->takeSetlistRequest(request) && request.action == SetlistTrigger::Action::Next);
    CHECK(!engine->takeSetlistRequest(request));
    CHECK(!engine->transport().running);   // the rack's Start on the same pedal didn't act
    send(0x20B05000u);   // released: still the setlist's, nothing fires
    CHECK(!engine->takeSetlistRequest(request));
    send(0x20CF0400u);   // Program Change 4 (the fifth) on channel 16
    CHECK(engine->takeSetlistRequest(request) && request.action == SetlistTrigger::Action::Song && request.program == 4);
    send(0x20C00400u);   // on channel 1: not a trigger, so a slot hears it
    CHECK(!engine->takeSetlistRequest(request));
    std::size_t heard = 0;
    for (const FakePlugin::Call& call : plugin->calls) heard += call.events.size();
    CHECK(heard == 1);

    // Learning a Program Change ignores presses.
    engine->armLearn(true);
    send(0x20B0507Fu);
    Engine::Learned learned;
    CHECK(!engine->takeLearned(learned));
    send(0x20C10700u);
    CHECK(engine->takeLearned(learned) && ump::status(learned.message) == ump::Status::ProgramChange);

    engine->commit(nullptr);
    Block blk(64, 48000.0, T);
    engine->process(blk.ctx);
    engine->collect();
}

// A song switch (docs/setlists.md, section 5): the graph and sequences adopted
// together, with the new rack's tempo and signature; at once, or at the block
// holding the next bar line (while the transport runs), with later commits
// waiting too; the transport kept (the new At Start sequences from the next
// bar) or stopped; a tempo set while it waits applied at it.
void testSongSwitch() {
    auto engine  = std::make_unique<Engine>();
    auto oldSong = std::make_shared<FakePlugin>();
    auto newSong = std::make_shared<FakePlugin>();
    engine->commit(graphOf({slotFor(oldSong)}));
    engine->sendTransportCommand(Engine::TransportCommand::Start);   // 120 BPM, 4/4: a bar is 2 s, 96000 frames
    std::uint64_t frame = 0;
    auto block = [&] {
        Block blk(480, 48000.0, T);
        engine->process(blk.ctx);
        frame += 480;
    };
    auto atStartSet = [](std::shared_ptr<SequenceRuntime> runtime) {
        Sequence seq;
        seq.id      = "intro";
        seq.atStart = true;
        seq.notes   = {{0, 1, 60, 100}};
        std::vector<CompiledSequence> list{CompiledSequence::compile(seq, kSequenceSourceBase + 1, runtime)};
        return std::make_unique<SequenceSet>(std::move(list));
    };
    for (int i = 0; i < 50; ++i) block();   // 24000 frames: a quarter into bar 1

    // At the next bar: the old song plays on until the block holding the line.
    Engine::SwitchPlan plan;
    plan.atNextBar     = true;
    plan.tempoBpm      = 90.0;
    plan.numerator     = 3;
    plan.denominator   = 4;
    auto intro         = std::make_shared<SequenceRuntime>();
    engine->commitSwitch(graphOf({slotFor(newSong)}), atStartSet(intro), plan);
    block();
    engine->commit(graphOf({slotFor(newSong)}));   // an edit meanwhile: it waits too
    engine->setTempo(95.0);                        // the new song's tempo, edited: at the switch
    while (newSong->calls.empty() && frame < 200000) block();
    CHECK(frame == 96000 + 480);   // switched in the block starting on the line (frame 96000)
    const Engine::Transport t = engine->transport();
    CHECK(t.running && t.tempoBpm == 95.0 && t.numerator == 3 && t.barNumber == 1 && t.barStartBeats == 4.0);
    CHECK(oldSong->calls.size() == frame / 480 - 1);
    CHECK(intro->state.load() == SequenceState::Starting || intro->state.load() == SequenceState::Playing);
    CHECK(std::fabs(intro->anchorBeat - 4.0) < 1e-9);   // beat 4: the bar line
    for (int i = 0; i < 4; ++i) block();
    CHECK(engine->transport().barNumber == 1 && intro->state.load() == SequenceState::Playing);
    while (engine->transport().barNumber == 1 && frame < 400000) block();
    CHECK(std::fabs(engine->transport().barStartBeats - 7.0) < 1e-9);   // bars of three beats from the line

    // At once, keeping the transport: the next song's At Start waits for the next bar.
    auto other = std::make_shared<SequenceRuntime>();
    plan.atNextBar = false;
    plan.tempoBpm  = 120.0;
    engine->commitSwitch(graphOf({slotFor(oldSong)}), atStartSet(other), plan);
    oldSong->calls.clear();
    block();
    CHECK(oldSong->calls.size() == 1 && engine->transport().running);
    CHECK(other->state.load() == SequenceState::Starting && other->anchorBeat > engine->transport().beatPosition);

    // Stopping it: the switch stops the transport.
    plan.stopTransport = true;
    engine->commitSwitch(graphOf({slotFor(newSong)}), nullptr, plan);
    block();
    block();
    CHECK(!engine->transport().running);

    // Stopped, "at the next bar" is at once.
    plan.atNextBar     = true;
    plan.stopTransport = false;
    oldSong->calls.clear();
    engine->commitSwitch(graphOf({slotFor(oldSong)}), nullptr, plan);
    block();
    CHECK(oldSong->calls.size() == 1);

    engine->commit(nullptr);
    block();
    engine->collect();
}

// The rig's buses (docs/rig.md): post-fader sends, effects in series (an empty
// slot passes audio on), the return level and output pair, the master, and
// bus plugins kept across commits. A slot outputs a constant, so after the
// 10 ms ramps every sample is the same.
void testBuses() {
    // Run 2048 frames (past every ramp) in 64-frame blocks with `outputs`
    // outputs; the last block's samples.
    auto settle = [](Engine& engine, std::uint32_t outputs = 2) {
        std::vector<std::vector<float>> last;
        for (int i = 0; i < 32; ++i) {
            Block block(64, 48000.0, T, outputs);
            engine.process(block.ctx);
            last = block.samples;
        }
        return last;
    };
    auto bus = [](std::shared_ptr<HostedPlugin> first, std::shared_ptr<HostedPlugin> second, float level = 1.0f,
                  std::uint32_t firstOutput = 0) {
        BusConfig b;
        b.effects[0]  = std::move(first);
        b.effects[1]  = std::move(second);
        b.runtime     = std::make_shared<SlotRuntime>(level);
        b.firstOutput = firstOutput;
        return b;
    };

    auto engine  = std::make_unique<Engine>();
    auto synth   = std::make_shared<FakePlugin>(2, NoteDialect::Midi, 1.0f);   // outputs 1.0
    auto doubler = std::make_shared<FakeEffect>(2.0f);
    auto tripler = std::make_shared<FakeEffect>(3.0f);
    SlotConfig slot = slotFor(synth);
    slot.runtime    = std::make_shared<SlotRuntime>(1.0f);
    slot.runtime->targetSend[0].store(0.5f);
    engine->commit(std::make_unique<EngineGraph>(std::vector<SlotConfig>{slot},
                                                 std::vector<BusConfig>{bus(doubler, nullptr), bus(tripler, nullptr)}));

    // Dry 1.0, plus 0.5 sent to A and doubled: 2.0. B gets nothing (its send is off).
    auto out = settle(*engine);
    CHECK(std::fabs(out[0][63] - 2.0f) < 1e-5f && std::fabs(out[1][63] - 2.0f) < 1e-5f);
    CHECK(doubler->lastInputChannels == 2 && tripler->processed > 0);

    // After the fader: at gain 0.5, the dry half and the send half: 0.5 + 0.5 * 0.5 * 2.
    slot.runtime->targetGain.store(0.5f);
    out = settle(*engine);
    CHECK(std::fabs(out[0][63] - 1.0f) < 1e-5f);

    // Muted: nothing dry and nothing sent.
    slot.runtime->targetGain.store(0.0f);
    out = settle(*engine);
    CHECK(out[0][63] == 0.0f && out[1][63] == 0.0f);
    slot.runtime->targetGain.store(1.0f);

    // Both sends: 1 + 0.5 * 2 + 0.25 * 3.
    slot.runtime->targetSend[1].store(0.25f);
    out = settle(*engine);
    CHECK(std::fabs(out[0][63] - 2.75f) < 1e-5f);

    // The master scales it all.
    engine->setMasterGain(0.5f);
    out = settle(*engine);
    CHECK(std::fabs(out[0][63] - 1.375f) < 1e-5f);
    engine->setMasterGain(1.0f);

    // In series (2 then 3), an empty first slot passing audio on, a return at
    // half level, and a return on outputs 3-4. Same plugins: kept across the
    // commit, never stopped.
    slot.runtime->targetSend[1].store(0.0f);
    engine->commit(std::make_unique<EngineGraph>(
        std::vector<SlotConfig>{slot}, std::vector<BusConfig>{bus(doubler, tripler, 0.5f), bus(nullptr, nullptr)}));
    out = settle(*engine);
    CHECK(std::fabs(out[0][63] - (1.0f + 0.5f * 6.0f * 0.5f)) < 1e-5f);   // 2.5
    engine->collect();
    CHECK(doubler->stops == 0 && tripler->stops == 0);

    slot.runtime->targetSend[0].store(0.0f);
    slot.runtime->targetSend[1].store(1.0f);   // B is empty: what's sent comes back as is
    out = settle(*engine);
    CHECK(std::fabs(out[0][63] - 2.0f) < 1e-5f);

    engine->commit(std::make_unique<EngineGraph>(std::vector<SlotConfig>{slot},
                                                 std::vector<BusConfig>{bus(doubler, nullptr, 1.0f, 2), bus(nullptr, nullptr)}));
    slot.runtime->targetSend[0].store(1.0f);
    slot.runtime->targetSend[1].store(0.0f);
    out = settle(*engine, 4);
    CHECK(std::fabs(out[0][63] - 1.0f) < 1e-5f && std::fabs(out[2][63] - 2.0f) < 1e-5f &&
          std::fabs(out[3][63] - 2.0f) < 1e-5f);
    engine->collect();
    CHECK(tripler->stops == 1 && doubler->stops == 0);   // tripler left the rig

    // A mono effect input takes the left; a mono output feeds both sides.
    auto mono = std::make_shared<FakeEffect>(1.0f, 1, 1);
    engine->commit(std::make_unique<EngineGraph>(std::vector<SlotConfig>{slot}, std::vector<BusConfig>{bus(mono, nullptr)}));
    out = settle(*engine);
    CHECK(mono->lastInputChannels == 1 && std::fabs(out[0][63] - 2.0f) < 1e-5f && std::fabs(out[1][63] - 2.0f) < 1e-5f);

    // A pre-fader bus (docs/rig.md, "Pre-fader buses"): the send is taken
    // before the fader, still after mute.
    BusConfig pre = bus(doubler, nullptr);
    pre.preFader  = true;
    slot.runtime->targetSend[0].store(0.5f);
    slot.runtime->targetGain.store(0.0f);   // the fader down, not muted: 0 dry + 0.5 * 2
    engine->commit(std::make_unique<EngineGraph>(std::vector<SlotConfig>{slot}, std::vector<BusConfig>{pre}));
    out = settle(*engine);
    CHECK(std::fabs(out[0][63] - 1.0f) < 1e-5f && std::fabs(out[1][63] - 1.0f) < 1e-5f);
    slot.runtime->targetGain.store(0.25f);   // the fader moves the dry only: 0.25 + 1
    out = settle(*engine);
    CHECK(std::fabs(out[0][63] - 1.25f) < 1e-5f);
    slot.runtime->targetGain.store(0.0f);   // muted (as the Session mutes): nothing sent either
    slot.runtime->muted.store(true);
    out = settle(*engine);
    CHECK(out[0][63] == 0.0f && out[1][63] == 0.0f);
    slot.runtime->muted.store(false);
    slot.runtime->targetGain.store(0.25f);
    out = settle(*engine);
    CHECK(std::fabs(out[0][63] - 1.25f) < 1e-5f);

    // Back to post-fader: the send ramps to 0.25 * 0.5 * 2, without a step.
    engine->commit(std::make_unique<EngineGraph>(std::vector<SlotConfig>{slot},
                                                 std::vector<BusConfig>{bus(doubler, nullptr)}));
    float previous = out[0][63], biggestStep = 0.0f;
    for (int i = 0; i < 32; ++i) {
        Block block(64, 48000.0, T);
        engine->process(block.ctx);
        for (float sample : block.samples[0]) {
            biggestStep = std::max(biggestStep, std::fabs(sample - previous));
            previous    = sample;
        }
    }
    CHECK(biggestStep < 0.01f && std::fabs(previous - 0.5f) < 1e-5f);

    engine->commit(nullptr);
    settle(*engine);
    engine->collect();
}

// A row's audio effects (docs/rig.md, "Audio effects on a row"): in series
// after its plugin, before its gain, mute and sends.
void testAudioEffects() {
    auto settle = [](Engine& engine, int blocks = 32) {
        std::vector<std::vector<float>> last;
        for (int i = 0; i < blocks; ++i) {
            Block block(64, 48000.0, T);
            engine.process(block.ctx);
            last = block.samples;
        }
        return last;
    };
    auto engine  = std::make_unique<Engine>();
    auto synth   = std::make_shared<FakePlugin>(2, NoteDialect::Midi, 1.0f);
    auto doubler = std::make_shared<FakeEffect>(2.0f);
    auto tripler = std::make_shared<FakeEffect>(3.0f);
    SlotConfig slot   = slotFor(synth);
    slot.runtime      = std::make_shared<SlotRuntime>(1.0f);
    slot.audioEffects = {doubler, tripler};
    engine->commit(graphOf({slot}));

    // 1.0 doubled, then tripled; the meter reads after them.
    auto out = settle(*engine);
    CHECK(std::fabs(out[0][63] - 6.0f) < 1e-5f && std::fabs(out[1][63] - 6.0f) < 1e-5f);
    CHECK(doubler->lastInputChannels == 2 && tripler->lastInputChannels == 2);
    CHECK(slot.runtime->meter.take().peak[0] == 6.0f);

    // The gain is after them.
    slot.runtime->targetGain.store(0.5f);
    out = settle(*engine);
    CHECK(std::fabs(out[0][63] - 3.0f) < 1e-5f);
    slot.runtime->targetGain.store(1.0f);

    // Bypassed: the audio goes around it, but it still runs.
    slot.audioEffectBypassed = {true, false};
    engine->commit(graphOf({slot}));
    const int before = doubler->processed;
    out = settle(*engine);
    CHECK(std::fabs(out[0][63] - 3.0f) < 1e-5f && doubler->processed > before);
    engine->collect();
    CHECK(doubler->stops == 0 && tripler->stops == 0);   // kept across the commit

    // Sends hear them: 3 dry, plus 0.5 * 3 through an empty bus.
    BusConfig bus;
    bus.runtime = std::make_shared<SlotRuntime>(1.0f);
    slot.runtime->targetSend[0].store(0.5f);
    engine->commit(std::make_unique<EngineGraph>(std::vector<SlotConfig>{slot}, std::vector<BusConfig>{bus}));
    out = settle(*engine);
    CHECK(std::fabs(out[0][63] - 4.5f) < 1e-5f);
    slot.runtime->targetSend[0].store(0.0f);

    // An effect that leaves the row is stopped.
    slot.audioEffects        = {tripler};
    slot.audioEffectBypassed = {};
    engine->commit(graphOf({slot}));
    out = settle(*engine);
    engine->collect();
    CHECK(std::fabs(out[0][63] - 3.0f) < 1e-5f && doubler->stops == 1 && tripler->stops == 0);

    // A mono plugin into a stereo effect: both of its inputs, both outputs.
    auto mono = std::make_shared<FakePlugin>(1, NoteDialect::Midi, 1.0f);
    auto wide = std::make_shared<FakeEffect>(2.0f);
    SlotConfig monoSlot   = slotFor(mono);
    monoSlot.audioEffects = {wide};
    engine->commit(graphOf({monoSlot}));
    out = settle(*engine);
    CHECK(wide->lastInputChannels == 2 && std::fabs(out[0][63] - 2.0f) < 1e-5f && std::fabs(out[1][63] - 2.0f) < 1e-5f);

    // A parameter change reaches the effect.
    CHECK(engine->setParameter(wide.get(), 7, 0.25));
    settle(*engine, 1);
    CHECK(std::any_of(wide->received.begin(), wide->received.end(), [](const Event& e) {
        return e.type == EventType::ParamValue && e.param.id == 7 && e.value == 0.25;
    }));

    // A row ringing out (a song switch) waits for its effect's tail, not its
    // plugin's silence: the plugin stops at once, the tail lasts 0.5 s.
    auto ringing        = std::make_shared<FakeEffect>(1.0f);
    ringing->ringFrames = 24000;
    SlotConfig drain    = slotFor(synth);
    drain.runtime       = std::make_shared<SlotRuntime>(1.0f);
    drain.audioEffects  = {ringing};
    drain.draining      = true;
    engine->commit(graphOf({drain}));
    settle(*engine, 4);
    synth->level = 0.0f;
    out = settle(*engine, 225);   // 0.3 s: past kQuietSeconds, inside the tail
    CHECK(out[0][63] == 0.5f && !drain.runtime->drained.load());
    settle(*engine, 375);         // 0.8 s: the tail and kQuietSeconds over
    CHECK(drain.runtime->drained.load() && ringing->stops == 1);
    synth->level = 1.0f;

    engine->commit(nullptr);
    settle(*engine, 1);
    engine->collect();
}

void testSlotMeters() {
    auto engine = std::make_unique<Engine>();
    auto stereo = std::make_shared<FakePlugin>(2, NoteDialect::Midi, 1.0f);
    auto mono   = std::make_shared<FakePlugin>(1, NoteDialect::Midi, 0.5f);
    auto muted  = std::make_shared<FakePlugin>(2, NoteDialect::Midi, 1.0f);
    SlotConfig a = slotFor(stereo);
    SlotConfig b = slotFor(mono);
    SlotConfig c = slotFor(muted);
    a.runtime    = std::make_shared<SlotRuntime>(0.5f);
    b.runtime    = std::make_shared<SlotRuntime>(3.0f);   // 1.5 out: clips
    c.runtime    = std::make_shared<SlotRuntime>(0.0f);
    a.midiFilter.noteHigh = 59;                           // only b and c hear note 60
    engine->commit(graphOf({a, b, c}));

    engine->onMidi(1, note(T - 5 * ms, 60));
    Block block(64, 48000.0, T);
    engine->process(block.ctx);
    CHECK(block.samples[0][0] == 2.0f && block.samples[1][63] == 2.0f);   // 0.5 + 1.5 + 0

    LevelMeter::Reading ra = a.runtime->meter.take();
    LevelMeter::Reading rb = b.runtime->meter.take();
    LevelMeter::Reading rc = c.runtime->meter.take();
    CHECK(ra.peak[0] == 0.5f && ra.peak[1] == 0.5f && !ra.clipped);
    CHECK(rb.peak[0] == 1.5f && rb.peak[1] == 1.5f && rb.clipped);   // mono shows on both
    CHECK(rc.peak[0] == 0.0f && rc.peak[1] == 0.0f);                 // muted: silent
    CHECK(a.runtime->midiEvents.load() == 0);
    CHECK(b.runtime->midiEvents.load() == 1 && c.runtime->midiEvents.load() == 1);

    rb = b.runtime->meter.take();   // peaks reset; the clip stays latched...
    CHECK(rb.peak[0] == 0.0f && rb.clipped);
    b.runtime->meter.clearClip();   // ...until cleared
    CHECK(!b.runtime->meter.take().clipped);
}

// The beat clock: stopped until Start, then what plugins see, block by block
// and chunk by chunk, through tempo and time-signature changes; Stop returns
// to beat 0.
void testTransport() {
    auto engine = std::make_unique<Engine>();
    auto plugin = std::make_shared<FakePlugin>();
    engine->commit(graphOf({slotFor(plugin)}));

    // Stopped: beat 0, not playing, however long it runs.
    for (int i = 0; i < 2; ++i) {
        Block block(480, 48000.0, T);
        engine->process(block.ctx);
    }
    CHECK(!plugin->calls[1].time.playing && plugin->calls[1].time.beatPosition == 0.0);
    CHECK(!engine->transport().running && engine->transport().beatPosition == 0.0);
    plugin->calls.clear();

    // 120 BPM at 48 kHz: 2 beats a second, so 480 frames = 0.02 beats.
    CHECK(engine->sendTransportCommand(Engine::TransportCommand::Start));
    for (int i = 0; i < 3; ++i) {
        Block block(480, 48000.0, T);
        engine->process(block.ctx);
    }
    CHECK(plugin->calls.size() == 3);
    const TimeInfo& third = plugin->calls[2].time;
    CHECK(third.playing && third.tempoBpm == 120.0 && third.timeSigNumerator == 4);
    CHECK(std::fabs(third.beatPosition - 0.04) < 1e-9);
    CHECK(std::fabs(engine->transport().beatPosition - 0.06) < 1e-9);

    // A split block: each chunk starts where it starts. 48000 frames = 2 beats,
    // in chunks of 8192 frames (0.341333 beats each).
    plugin->calls.clear();
    Block big(48000, 48000.0, T);
    engine->process(big.ctx);
    CHECK(plugin->calls.size() == 6);
    if (plugin->calls.size() == 6) {
        CHECK(std::fabs(plugin->calls[0].time.beatPosition - 0.06) < 1e-9);
        CHECK(std::fabs(plugin->calls[1].time.beatPosition - (0.06 + 8192.0 / 24000.0)) < 1e-9);
        CHECK(plugin->calls[1].time.samplePosition == 8192);
    }
    CHECK(std::fabs(engine->transport().beatPosition - 2.06) < 1e-9);

    // 60 BPM from the next block: 48000 frames = 1 beat. Bars of 4 beats.
    engine->setTempo(60.0);
    plugin->calls.clear();
    for (int i = 0; i < 3; ++i) {   // to beat 5.06: bar 1, which started at 4
        Block block(48000, 48000.0, T);
        engine->process(block.ctx);
    }
    Engine::Transport now = engine->transport();
    CHECK(now.tempoBpm == 60.0 && std::fabs(now.beatPosition - 5.06) < 1e-9);
    CHECK(now.barNumber == 1 && now.barStartBeats == 4.0);

    // 3/4 from bar 1's start (beat 4): bar 2 begins at beat 7, not 8.
    engine->setTimeSignature(3, 4);
    for (int i = 0; i < 2; ++i) {   // to beat 7.06
        Block block(48000, 48000.0, T);
        engine->process(block.ctx);
    }
    now = engine->transport();
    CHECK(now.numerator == 3 && now.barNumber == 2 && std::fabs(now.barStartBeats - 7.0) < 1e-9);

    // 6/8: the tempo counts dotted quarters; the transport tells quarter notes
    // (1.5 a beat). Invalid signatures and tempos are refused or clamped.
    engine->setTimeSignature(6, 8);
    engine->setTimeSignature(5, 6);    // not a power of two: ignored
    engine->setTimeSignature(0, 4);    // ignored
    engine->setTempo(1000.0);          // clamped
    now = engine->transport();
    CHECK(now.numerator == 6 && now.denominator == 8 && now.tempoBpm == Engine::kMaxTempo * 1.5);

    // Stop: after that block, back to beat 0 and not playing; Toggle starts again.
    engine->sendTransportCommand(Engine::TransportCommand::Stop);
    plugin->calls.clear();
    for (int i = 0; i < 2; ++i) {
        Block block(480, 48000.0, T);
        engine->process(block.ctx);
    }
    CHECK(plugin->calls.size() == 2 && plugin->calls[0].time.playing && !plugin->calls[1].time.playing);
    CHECK(!engine->transport().running && engine->transport().beatPosition == 0.0 &&
          engine->transport().barNumber == 0);
    engine->sendTransportCommand(Engine::TransportCommand::Toggle);
    Block again(480, 48000.0, T);
    engine->process(again.ctx);
    CHECK(engine->transport().running && engine->transport().beatPosition > 0.0);
    engine->collect();
}

// The click: on the aux outputs only, at each pulse from the transport's start,
// higher on the downbeat; the pulse follows the count (6/8: dotted quarters, or
// every eighth). Off, or stopped: silence.
void testClick() {
    auto engine = std::make_unique<Engine>();
    engine->commit(graphOf({}));
    std::vector<float> aux[2] = {std::vector<float>(96000), std::vector<float>(96000)};
    auto run = [&](std::uint32_t frames) {   // one block, aux included
        Block  block(frames, 48000.0, T);
        float* channels[2] = {aux[0].data(), aux[1].data()};
        block.ctx.aux      = AudioBuffer{channels, 2, frames};
        engine->process(block.ctx);
    };
    auto onsets = [&](std::uint32_t frames) {   // frames where a blip begins
        std::vector<std::uint32_t> at;
        for (std::uint32_t f = 0; f < frames; ++f)
            if (aux[0][f] != 0.0f && (f == 0 || aux[0][f - 1] == 0.0f)) at.push_back(f);
        return at;
    };
    auto crossings = [&](std::uint32_t from) {   // over 10 ms: about 2 per cycle
        int n = 0;
        for (std::uint32_t f = from + 1; f < from + 480; ++f) n += (aux[0][f - 1] < 0.0f) != (aux[0][f] < 0.0f);
        return n;
    };

    engine->setClick(true, false, 0.5f);
    run(48000);   // stopped: silent
    CHECK(onsets(48000).empty());

    // 4/4 at 120 BPM: a beat is 24000 frames. (The blip's first sample is
    // sin(0) = 0, so it shows from the next frame.)
    engine->sendTransportCommand(Engine::TransportCommand::Start);
    run(96000);
    CHECK((onsets(96000) == std::vector<std::uint32_t>{1, 24001, 48001, 72001}));
    CHECK(aux[1] == aux[0]);                                      // both sides alike
    CHECK(crossings(0) > crossings(24000) + 8);                   // the downbeat is higher
    CHECK(std::fabs(*std::max_element(aux[0].begin(), aux[0].end())) <= 0.5f);

    // 6/8 at 120: the tempo counts dotted quarters (24000 frames); every note:
    // an eighth (8000).
    engine->sendTransportCommand(Engine::TransportCommand::Stop);
    run(480);
    engine->setTimeSignature(6, 8);
    engine->sendTransportCommand(Engine::TransportCommand::Start);
    run(96000);
    CHECK((onsets(96000) == std::vector<std::uint32_t>{1, 24001, 48001, 72001}));
    engine->sendTransportCommand(Engine::TransportCommand::Stop);
    run(480);
    engine->setClick(true, true, 0.5f);
    engine->sendTransportCommand(Engine::TransportCommand::Start);
    run(48000);
    CHECK((onsets(48000) == std::vector<std::uint32_t>{1, 8001, 16001, 24001, 32001, 40001}));

    // Off: silence, running or not.
    engine->setClick(false, false, 0.5f);
    run(4800);   // a blip's tail may end in this block
    run(48000);
    CHECK(onsets(48000).empty());

    // The test blip: at once, with the click off and the transport stopped.
    engine->sendTransportCommand(Engine::TransportCommand::Stop);
    run(4800);
    engine->testClick();
    run(4800);
    CHECK(onsets(4800) == std::vector<std::uint32_t>{1});
    run(4800);
    CHECK(onsets(4800).empty());   // just the one
    engine->collect();
}

// The count-in (docs/perform.md): its pulses click before bar 1 whether the
// click is on or not, the downbeats where they'd be in the bars before bar
// 1, and bar 1 lands right after them; plugins see the transport stopped
// until then. Half a bar is half the pulses (4/4: "3, 4"; 6/8: one). Start
// again during it does nothing; Stop cancels it.
void testCountIn() {
    auto engine = std::make_unique<Engine>();
    auto plugin = std::make_shared<FakePlugin>();
    engine->commit(graphOf({slotFor(plugin)}));
    std::vector<float> aux[2] = {std::vector<float>(144000), std::vector<float>(144000)};
    auto run = [&](std::uint32_t frames) {
        Block  block(frames, 48000.0, T);
        float* channels[2] = {aux[0].data(), aux[1].data()};
        block.ctx.aux      = AudioBuffer{channels, 2, frames};
        engine->process(block.ctx);
    };
    auto onsets = [&](std::uint32_t frames) {
        std::vector<std::uint32_t> at;
        for (std::uint32_t f = 0; f < frames; ++f)
            if (aux[0][f] != 0.0f && (f == 0 || aux[0][f - 1] == 0.0f)) at.push_back(f);
        return at;
    };
    auto crossings = [&](std::uint32_t from) {   // the downbeat is higher: more crossings
        int n = 0;
        for (std::uint32_t f = from + 1; f < from + 480; ++f) n += (aux[0][f - 1] < 0.0f) != (aux[0][f] < 0.0f);
        return n;
    };

    // One bar of 4/4 at 120 BPM (a beat: 24000 frames), the click off: four
    // count-in clicks, then nothing (the song's click is off), bar 1 at 96000.
    engine->setClick(false, false, 0.5f);
    engine->setCountIn(1.0);
    engine->sendTransportCommand(Engine::TransportCommand::Start);
    run(48000);
    CHECK(engine->transport().countIn == 2 && !engine->transport().running);
    run(48000);   // ends at 96000, the next block's first frame: bar 1 starts there
    CHECK(engine->transport().countIn == 1 && !engine->transport().running);
    CHECK(!plugin->calls.empty() && !plugin->calls.back().time.playing);   // stopped as it counted
    run(480);
    CHECK(engine->transport().countIn == 0 && engine->transport().running && plugin->calls.back().time.playing);
    // The two blocks together, as one buffer: re-run into one 96000-frame view.
    engine->sendTransportCommand(Engine::TransportCommand::Stop);
    run(480);
    engine->sendTransportCommand(Engine::TransportCommand::Start);
    run(144000);   // the count-in and half of bar 1
    CHECK((onsets(144000) == std::vector<std::uint32_t>{1, 24001, 48001, 72001}));
    CHECK(crossings(0) > crossings(24000) + 8);   // the count-in's first pulse is a downbeat
    CHECK(engine->transport().running && std::fabs(engine->transport().beatPosition - 2.0) < 1e-9);   // bar 1 at 96000

    // With the click on, it carries on from bar 1 with the song's own clicks.
    engine->sendTransportCommand(Engine::TransportCommand::Stop);
    run(480);
    engine->setClick(true, false, 0.5f);
    engine->sendTransportCommand(Engine::TransportCommand::Start);
    run(144000);
    CHECK((onsets(144000) == std::vector<std::uint32_t>{1, 24001, 48001, 72001, 96001, 120001}));
    CHECK(crossings(96000) > crossings(72000) + 8);   // bar 1's downbeat

    // Half a bar of 4/4: two pulses, "3, 4" (neither a downbeat), bar 1 at 48000.
    engine->sendTransportCommand(Engine::TransportCommand::Stop);
    run(480);
    engine->setClick(false, false, 0.5f);
    engine->setCountIn(0.5);
    engine->sendTransportCommand(Engine::TransportCommand::Start);
    run(96000);
    CHECK((onsets(96000) == std::vector<std::uint32_t>{1, 24001}));
    CHECK(std::abs(crossings(0) - crossings(24000)) <= 2);
    CHECK(engine->transport().running && std::fabs(engine->transport().beatPosition - 2.0) < 1e-9);

    // 6/8 counts its dotted beats: half a bar is one pulse (24000 frames at 120).
    engine->sendTransportCommand(Engine::TransportCommand::Stop);
    run(480);
    engine->setTimeSignature(6, 8);
    engine->sendTransportCommand(Engine::TransportCommand::Start);
    run(48000);
    CHECK(onsets(48000) == std::vector<std::uint32_t>{1});
    CHECK(engine->transport().running && std::fabs(engine->transport().beatPosition - 1.5) < 1e-9);   // bar 1 at 24000

    // Start during the count-in: nothing; Stop: cancelled, stopped at bar 1.
    engine->sendTransportCommand(Engine::TransportCommand::Stop);
    run(480);
    engine->setTimeSignature(4, 4);
    engine->setCountIn(2.0);
    engine->sendTransportCommand(Engine::TransportCommand::Start);
    run(24000);   // the pulse in progress, counted down: the second of eight
    CHECK(engine->transport().countIn == 7);
    engine->sendTransportCommand(Engine::TransportCommand::Start);
    run(24000);
    CHECK(engine->transport().countIn == 6 && !engine->transport().running);
    engine->sendTransportCommand(Engine::TransportCommand::Toggle);   // a Stop, while counting
    run(48000);
    CHECK(engine->transport().countIn == 0 && !engine->transport().running);
    CHECK(onsets(48000).empty());
    run(144000);
    CHECK(!engine->transport().running);   // nothing started later
    engine->collect();
}

// A row's MIDI effects run before its plugin, in order, in the same block:
// what the row hears goes to the first, each one's output to the next, and the
// last one's to the plugin, at the same offsets, translated for each port.
void testMidiEffects() {
    {   // Two in a row: +12 then +7. A note-off follows its note-on through them.
        auto engine = std::make_unique<Engine>();
        auto first  = std::make_shared<FakeNoteEffect>(12);
        auto second = std::make_shared<FakeNoteEffect>(7);
        auto synth  = std::make_shared<FakePlugin>();
        SlotConfig slot = slotFor(synth);
        slot.midiEffects = {first, second};
        engine->commit(graphOf({slot}));

        engine->onMidi(1, note(T - 9 * ms, 60));            // offset 48 (one period behind: 480 at 48 kHz)
        TimedMidiMessage off = note(T - 5 * ms, 60);
        off.message.words[0] = 0x20803C00;                  // note-off, offset 240
        engine->onMidi(1, off);
        Block block(480, 48000.0, T);
        engine->process(block.ctx);

        CHECK(first->received.size() == 2 && second->received.size() == 2);
        if (second->received.size() == 2) CHECK(ump::noteNumber(second->received[0].midi) == 72);
        CHECK(synth->calls.size() == 1 && synth->calls[0].events.size() == 2);
        if (synth->calls.size() == 1 && synth->calls[0].events.size() == 2) {
            const std::vector<Event>& e = synth->calls[0].events;
            CHECK(e[0].midi.words[0] == 0x20904F64 && e[0].sampleOffset == 48);   // 60 + 19, MIDI 1.0 kept
            CHECK(e[1].midi.words[0] == 0x20804F00 && e[1].sampleOffset == 240);
        }
        CHECK(first->lastAudioChannels == 0);                // no audio ports: none given
        CHECK(block.samples[0][0] == 1.0f);                  // the plugin is heard; the effects aren't
        CHECK(engine->stats().unsupportedDialect == 0);
    }
    {   // Translation at each port: a MIDI-2.0-only effect, a MIDI-1.0-only plugin.
        auto engine = std::make_unique<Engine>();
        auto effect = std::make_shared<FakeNoteEffect>(0, NoteDialect::Midi2);
        effect->pitch79 = 256;                               // half a semitone up
        auto midi1  = std::make_shared<FakePlugin>(2, NoteDialect::Midi);
        SlotConfig slot = slotFor(midi1);
        slot.midiEffects = {effect};
        engine->commit(graphOf({slot}));
        engine->onMidi(1, note(T - 9 * ms, 60));             // MIDI 1.0 note-on, vel 100
        Block block(480, 48000.0, T);
        engine->process(block.ctx);
        CHECK(effect->received.size() == 1);
        if (effect->received.size() == 1) {                  // upconverted for the effect
            CHECK(effect->received[0].midi.words[0] == 0x40903C00);
            CHECK(effect->received[0].portIndex == 0);
        }
        CHECK(midi1->calls.size() == 1 && midi1->calls[0].events.size() == 1);
        if (midi1->calls.size() == 1 && midi1->calls[0].events.size() == 1)   // and down again: 60.5 plays 60
            CHECK(midi1->calls[0].events[0].midi.words[0] == 0x20903C64);
    }
    {   // A MIDI 2.0 plugin gets the effect's pitch attribute.
        auto engine = std::make_unique<Engine>();
        auto effect = std::make_shared<FakeNoteEffect>(0);
        effect->pitch79 = 198;                               // one step of 31-EDO
        auto midi2  = std::make_shared<FakePlugin>(2, NoteDialect::Midi2);
        SlotConfig slot = slotFor(midi2);
        slot.midiEffects = {effect};
        engine->commit(graphOf({slot}));
        TimedMidiMessage on;
        on.captureTime       = T - 9 * ms;
        on.message.words[0]  = 0x40903C00;
        on.message.words[1]  = 0x80000000;
        on.message.wordCount = 2;
        engine->onMidi(1, on);
        Block block(480, 48000.0, T);
        engine->process(block.ctx);
        CHECK(midi2->calls.size() == 1 && midi2->calls[0].events.size() == 1);
        if (midi2->calls.size() == 1 && midi2->calls[0].events.size() == 1)
            CHECK(ump::notePitch79(midi2->calls[0].events[0].midi) == 60 * 512 + 198);
    }
    {   // Output out of time order is sorted, and past the block clamped into it.
        auto engine = std::make_unique<Engine>();
        auto effect = std::make_shared<FakeNoteEffect>(0);
        effect->emitLate = 10;
        auto synth  = std::make_shared<FakePlugin>();
        SlotConfig slot = slotFor(synth);
        slot.midiEffects = {effect};
        engine->commit(graphOf({slot}));
        engine->onMidi(1, note(T - 5 * ms, 60));             // offset 240
        Block block(480, 48000.0, T);
        engine->process(block.ctx);
        CHECK(synth->calls.size() == 1 && synth->calls[0].events.size() == 2);
        if (synth->calls.size() == 1 && synth->calls[0].events.size() == 2) {
            CHECK(synth->calls[0].events[0].sampleOffset == 10 && ump::noteNumber(synth->calls[0].events[0].midi) == 127);
            CHECK(synth->calls[0].events[1].sampleOffset == 240);
        }
        effect->emitLate = 5000;                             // no events in: it still runs, and still emits
        engine->process(block.ctx);
        CHECK(synth->calls.size() == 2 && synth->calls[1].events.size() == 1);
        if (synth->calls.size() == 2 && synth->calls[1].events.size() == 1)
            CHECK(synth->calls[1].events[0].sampleOffset == 479);
    }
    {   // Split blocks: each chunk's output is the plugin's input for that chunk.
        auto engine = std::make_unique<Engine>();
        auto effect = std::make_shared<FakeNoteEffect>(1);
        auto synth  = std::make_shared<FakePlugin>();
        SlotConfig slot = slotFor(synth);
        slot.midiEffects = {effect};
        engine->commit(graphOf({slot}));
        const std::uint32_t frames      = kMaxPluginBlockFrames + 100;
        const Nanoseconds   windowStart = T - Nanoseconds{frames} * 1000;
        engine->onMidi(1, note(windowStart + 8200 * 1000 + 500, 64));   // offset 8200
        Block block(frames, 1'000'000.0, T);
        engine->process(block.ctx);
        CHECK(effect->processed == 2 && synth->calls.size() == 2);
        if (synth->calls.size() == 2) {
            CHECK(synth->calls[0].events.empty() && synth->calls[1].events.size() == 1);
            if (synth->calls[1].events.size() == 1) {
                CHECK(synth->calls[1].events[0].sampleOffset == 8200 - kMaxPluginBlockFrames);
                CHECK(ump::noteNumber(synth->calls[1].events[0].midi) == 65);
            }
        }
    }
    {   // Parameter changes go to their own plugin: the row's past its effects
        // (a control link's, the generic editor's), an effect's to it alone.
        auto engine = std::make_unique<Engine>();
        auto first  = std::make_shared<FakeNoteEffect>(0);
        auto second = std::make_shared<FakeNoteEffect>(0);
        auto synth  = std::make_shared<FakePlugin>();
        SlotConfig slot = slotFor(synth);
        slot.midiEffects = {first, second};
        engine->commit(graphOf({slot}));
        engine->onMidi(1, note(T - 5 * ms, 60));             // offset 240
        CHECK(engine->setParameter(synth.get(), 7, 0.25));
        CHECK(engine->setParameter(second.get(), 3, 12.0));
        CHECK(engine->setParameter(nullptr, 1, 1.0));       // nowhere: dropped
        Block block(480, 48000.0, T);
        engine->process(block.ctx);
        auto params = [](const std::vector<Event>& events) {
            return std::count_if(events.begin(), events.end(), [](const Event& e) { return e.type == EventType::ParamValue; });
        };
        CHECK(params(first->received) == 0 && first->received.size() == 1);
        CHECK(params(second->received) == 1 && second->received.size() == 2);
        if (second->received.size() == 2)   // its own, at the start, before the note
            CHECK(second->received[0].param.id == 3 && second->received[0].value == 12.0 &&
                  second->received[0].sampleOffset == 0 && second->received[1].type == EventType::Midi);
        CHECK(synth->calls.size() == 1 && synth->calls[0].events.size() == 2);
        if (synth->calls.size() == 1 && synth->calls[0].events.size() == 2) {
            CHECK(synth->calls[0].events[0].type == EventType::ParamValue && synth->calls[0].events[0].param.id == 7);
            CHECK(synth->calls[0].events[1].type == EventType::Midi && synth->calls[0].events[1].sampleOffset == 240);
        }
    }
    {   // A bypassed effect runs for its own parameter changes; the MIDI goes
        // around it, translated for the stage after it.
        auto engine = std::make_unique<Engine>();
        auto first  = std::make_shared<FakeNoteEffect>(12);
        auto off    = std::make_shared<FakeNoteEffect>(5, NoteDialect::Midi2);   // MIDI 2.0 only, bypassed
        auto midi1  = std::make_shared<FakePlugin>(2, NoteDialect::Midi);
        SlotConfig slot = slotFor(midi1);
        slot.midiEffects        = {first, off};
        slot.midiEffectBypassed = {false, true};
        engine->commit(graphOf({slot}));
        engine->onMidi(1, note(T - 5 * ms, 60));
        CHECK(engine->setParameter(off.get(), 2, 1.0));
        Block block(480, 48000.0, T);
        engine->process(block.ctx);
        CHECK(off->processed == 1 && off->received.size() == 1 && off->received[0].type == EventType::ParamValue);
        CHECK(midi1->calls.size() == 1 && midi1->calls[0].events.size() == 1);
        if (midi1->calls.size() == 1 && midi1->calls[0].events.size() == 1)
            CHECK(midi1->calls[0].events[0].midi.words[0] == 0x20904864);   // 60 + 12, MIDI 1.0 kept

        slot.midiEffectBypassed = {true, true};   // all bypassed: the row's MIDI as it came
        engine->commit(graphOf({slot}));
        engine->onMidi(1, note(T + 5 * ms, 62));
        Block next(480, 48000.0, T + 10 * ms);
        engine->process(next.ctx);
        CHECK(midi1->calls.size() == 2 && midi1->calls[1].events.size() == 1);
        if (midi1->calls.size() == 2 && midi1->calls[1].events.size() == 1)
            CHECK(midi1->calls[1].events[0].midi.words[0] == 0x20903E64);
        engine->collect();
    }
    {   // A Panic's note-offs go through the effects; a second resets them too.
        // An effect that leaves the graph stops processing.
        auto engine = std::make_unique<Engine>();
        auto effect = std::make_shared<FakeNoteEffect>(12);
        auto synth  = std::make_shared<FakePlugin>(2, NoteDialect::Midi);
        SlotConfig slot = slotFor(synth);
        slot.midiEffects = {effect};
        engine->commit(graphOf({slot}));
        engine->onMidi(1, note(T - 9 * ms, 60));
        Block block(480, 48000.0, T);
        engine->process(block.ctx);
        engine->panic();
        Block next(480, 48000.0, T + 10 * ms);
        engine->process(next.ctx);
        CHECK(synth->calls.size() == 2);
        if (synth->calls.size() == 2) {
            const std::vector<Event>& e = synth->calls[1].events;
            CHECK(!e.empty() && e[0].midi.words[0] == 0x20804800);   // note 72 off, through the effect
        }
        engine->panic();
        Block third(480, 48000.0, T + 20 * ms);
        engine->process(third.ctx);
        CHECK(effect->resets == 1 && synth->resets == 1);

        CHECK(effect->processing);
        engine->commit(graphOf({slotFor(synth)}));           // the row without its effect
        engine->process(third.ctx);
        CHECK(effect->stops == 1 && !effect->processing && synth->stops == 0);
        engine->collect();
    }
}

void testGraphLifecycle() {
    auto engine = std::make_unique<Engine>();
    auto first  = std::make_shared<FakePlugin>();
    auto second = std::make_shared<FakePlugin>();

    engine->commit(graphOf({slotFor(first)}));
    CHECK(!engine->committedGraphAdopted());
    Block block(64, 48000.0, T);
    engine->process(block.ctx);
    CHECK(engine->committedGraphAdopted());
    CHECK(first->processing);

    // Swap: `first` leaves, so the audio thread stops it before retiring the graph.
    engine->commit(graphOf({slotFor(second)}));
    CHECK(!engine->committedGraphAdopted());
    engine->process(block.ctx);
    CHECK(engine->committedGraphAdopted());
    CHECK(first->stops == 1 && !first->processing);
    CHECK(second->processing);
    CHECK(first.use_count() == 2);        // the retired graph still holds it...
    CHECK(engine->collect() == 1);
    CHECK(first.use_count() == 1);        // ...until the main thread collects it

    // A plugin present in both graphs keeps processing.
    engine->commit(graphOf({slotFor(second)}));
    engine->process(block.ctx);
    CHECK(second->stops == 0);

    // Shutdown: run nothing.
    engine->commit(nullptr);
    engine->process(block.ctx);
    CHECK(engine->committedGraphAdopted());
    CHECK(second->stops == 1);
    CHECK(engine->collect() == 2);

    // Two commits before the audio thread runs: the first never runs.
    auto skipped = std::make_shared<FakePlugin>();
    engine->commit(graphOf({slotFor(skipped)}));
    engine->commit(nullptr);
    CHECK(skipped.use_count() == 1);      // destroyed at the second commit
    engine->process(block.ctx);
    CHECK(skipped->calls.empty());
}

} // namespace

// Panic (docs/panic.md): a note-off for every sounding note, at the note
// each plugin got; the pedals up and All Notes Off on 16 channels to every row
// (a muted one too), in its port's protocol; the held pedals forgotten; the
// transport and sequences running on. A second Panic within 2 s also sends All
// Sound Off and resets every row and bus effect. The learned control does the
// same at its own frame, and goes nowhere else.
void testPanic() {
    auto engine = std::make_unique<Engine>();
    auto midi1  = std::make_shared<FakePlugin>(2, NoteDialect::Midi);    // a MIDI 1.0 port
    auto midi2  = std::make_shared<FakePlugin>(2, NoteDialect::Midi2);   // MIDI 2.0 only
    auto muted  = std::make_shared<FakePlugin>(2, NoteDialect::Midi);
    auto reverb = std::make_shared<FakeEffect>();
    const MidiSourceHandle riffSource = kSequenceSourceBase + 1;
    SlotConfig a                      = slotFor(midi1);
    a.midiFilter.transpose            = 2;
    a.sequenceSources                 = {riffSource};
    SlotConfig b                      = slotFor(midi2);
    SlotConfig c                      = slotFor(muted);
    c.runtime                         = std::make_shared<SlotRuntime>(1.0f);
    c.runtime->targetGain.store(0.0f);
    c.runtime->muted.store(true);
    BusConfig bus;
    bus.effects[0] = reverb;
    bus.runtime    = std::make_shared<SlotRuntime>(1.0f);
    auto graph     = [&](std::vector<SlotConfig> slots) {
        return std::make_unique<EngineGraph>(std::move(slots), std::vector<BusConfig>{bus});
    };
    engine->commit(graph({a, b, c}));

    // A riff of two half-bar notes (MIDI 1.0: pitch is the note number), from the start.
    Sequence riff;
    riff.id       = "riff";
    riff.protocol = MidiProtocol::Midi1;
    riff.atStart  = true;
    riff.notes    = {{0, 8, 60, 100}, {8, 8, 64, 100}};
    TransportControl control;
    control.hasPanic = true;
    control.panic    = CompiledSequence::Trigger{kInvalidMidiSource, SequenceTrigger::Action::Toggle,
                                                 SequenceTrigger::Control::Controller, 0, 0, 90};
    std::vector<CompiledSequence> list{CompiledSequence::compile(riff, riffSource, std::make_shared<SequenceRuntime>())};
    engine->commitSequences(std::make_unique<SequenceSet>(std::move(list), control));

    Nanoseconds now   = T;
    auto        block = [&] {
        Block blk(480, 48000.0, now);
        engine->process(blk.ctx);
        now += 10 * ms;
    };
    auto send = [&](std::uint32_t word) {   // MIDI 1.0 from input 1, in the coming block
        TimedMidiMessage m;
        m.captureTime       = now - 5 * ms;
        m.message.words[0]  = word;
        m.message.wordCount = 1;
        engine->onMidi(1, m);
    };
    auto events = [](const FakePlugin& p) {
        std::vector<Event> all;
        for (const FakePlugin::Call& call : p.calls) all.insert(all.end(), call.events.begin(), call.events.end());
        return all;
    };
    auto isCc = [](const MidiMessage& m, std::uint8_t number) {
        return ump::isChannelVoice(m) && ump::status(m) == ump::Status::ControlChange &&
               ((m.words[0] >> 8) & 0x7F) == number;
    };
    auto count = [&](const FakePlugin& p, auto&& match) {
        std::size_t n = 0;
        for (const Event& e : events(p)) n += match(e.midi) ? 1 : 0;
        return n;
    };
    auto clear = [&] {
        midi1->calls.clear();
        midi2->calls.clear();
        muted->calls.clear();
    };

    // Playing: the riff's 60 (62 after the transpose), a live 50 (52) and the sustain pedal down.
    engine->sendTransportCommand(Engine::TransportCommand::Start);
    send(0x20903264u);   // note 50 on
    send(0x20B0407Fu);   // sustain down
    block();
    block();
    CHECK(count(*midi1, [](const MidiMessage& m) { return ump::isNoteOn(m) && ump::noteNumber(m) == 62; }) == 1);
    CHECK(count(*midi1, [](const MidiMessage& m) { return ump::isNoteOn(m) && ump::noteNumber(m) == 52; }) == 1);
    CHECK(count(*midi2, [](const MidiMessage& m) { return ump::isNoteOn(m) && ump::noteNumber(m) == 50; }) == 1);

    // The button: at the next block's start, note-offs at the notes each got, then the CCs.
    clear();
    engine->panic();
    block();
    std::vector<Event> got = events(*midi1);
    CHECK(got.size() == 2 + 16 * 4);
    if (got.size() == 2 + 16 * 4) {
        CHECK(ump::isNoteOff(got[0].midi) && ump::isNoteOff(got[1].midi));
        CHECK(ump::noteNumber(got[0].midi) + ump::noteNumber(got[1].midi) == 52 + 62);
        const std::uint8_t order[] = {64, 66, 67, 123};
        for (std::size_t i = 0; i < 64; ++i) {
            const MidiMessage& m = got[2 + i].midi;
            CHECK(isCc(m, order[i % 4]) && (m.words[0] & 0x7F) == 0 && ump::channel(m) == i / 4);
            CHECK(ump::messageType(m) == ump::MessageType::Midi1ChannelVoice && got[2 + i].sampleOffset == 0);
        }
    }
    got = events(*midi2);   // the same in MIDI 2.0
    CHECK(got.size() == 1 + 16 * 4);
    for (const Event& e : got) CHECK(ump::messageType(e.midi) == ump::MessageType::Midi2ChannelVoice);
    if (!got.empty()) CHECK(ump::isNoteOff(got[0].midi) && ump::noteNumber(got[0].midi) == 50);
    CHECK(events(*muted).size() == 16 * 4);   // muted: no notes held, but the CCs
    CHECK(count(*midi1, [&](const MidiMessage& m) { return isCc(m, 120); }) == 0);
    CHECK(midi1->resets == 0 && reverb->resets == 0);
    CHECK(engine->panics().count == 1 && !engine->panics().cut);
    CHECK(engine->transport().running);

    // The learned control, 0.03 s later: it cuts the sound, at its own frame,
    // and goes nowhere else.
    clear();
    send(0x20B05A7Fu);   // CC 90 up
    block();
    CHECK(engine->panics().count == 2 && engine->panics().cut);
    got = events(*midi1);
    CHECK(got.size() == 16 * 5);
    if (!got.empty()) CHECK(isCc(got[0].midi, 120) && got[0].sampleOffset == 240);
    CHECK(count(*midi1, [&](const MidiMessage& m) { return isCc(m, 120); }) == 16);
    CHECK(count(*midi2, [&](const MidiMessage& m) { return isCc(m, 120); }) == 16);
    CHECK(count(*midi1, [&](const MidiMessage& m) { return isCc(m, 90); }) == 0);
    CHECK(midi1->resets == 1 && midi2->resets == 1 && muted->resets == 1 && reverb->resets == 1);
    send(0x20B05A00u);   // released: nothing
    block();
    CHECK(engine->panics().count == 2);

    // The pedal was forgotten: a new row isn't sent it.
    auto fresh = std::make_shared<FakePlugin>(2, NoteDialect::Midi);
    engine->commit(graph({a, b, c, slotFor(fresh)}));
    block();
    CHECK(!fresh->calls.empty() && count(*fresh, [&](const MidiMessage& m) { return isCc(m, 64); }) == 0);

    // The riff plays on: its next note (64, so 66) sounds, with no stray note-off for 62 first.
    clear();
    for (int i = 0; i < 200 && count(*midi1, [](const MidiMessage& m) { return ump::isNoteOn(m); }) == 0; ++i)
        block();
    CHECK(count(*midi1, [](const MidiMessage& m) { return ump::isNoteOn(m) && ump::noteNumber(m) == 66; }) == 1);
    CHECK(count(*midi1, [](const MidiMessage& m) { return ump::isNoteOff(m); }) == 0);
    CHECK(engine->transport().running);

    // More than 2 s after the last: notes off only.
    for (int i = 0; i < 210; ++i) block();
    clear();
    engine->panic();
    block();
    CHECK(engine->panics().count == 3 && !engine->panics().cut);
    CHECK(count(*midi1, [&](const MidiMessage& m) { return isCc(m, 120); }) == 0 && midi1->resets == 1);
    CHECK(count(*midi1, [](const MidiMessage& m) { return ump::isNoteOff(m) && ump::noteNumber(m) == 66; }) == 1);

    // With no graph, it still counts.
    engine->commit(nullptr);
    block();
    engine->panic();
    block();
    CHECK(engine->panics().count == 4);
    engine->collect();
}

// The DSP load (docs/panic.md, section 6): each block's time over its
// period, as an average and the worst block since the last take; each row's
// own share in its runtime.
// Panic and retuned keys (ReleaseUMP R2-23): a key sent a Pitch 7.25 gets a
// Per-Note Management reset (D and S) after its note-off, at the note the
// plugin got; a key reset since, or a MIDI 1.0 plugin, gets none; more than a
// chunk's worth carry on into the next block.
void testPanicRetunedKeys() {
    auto engine = std::make_unique<Engine>();
    auto midi2  = std::make_shared<FakePlugin>(2, NoteDialect::Midi2);
    auto midi1  = std::make_shared<FakePlugin>(2, NoteDialect::Midi);
    SlotConfig a           = slotFor(midi2);
    a.midiFilter.transpose = 2;
    SlotConfig b           = slotFor(midi1);
    engine->commit(std::make_unique<EngineGraph>(std::vector<SlotConfig>{a, b}, std::vector<BusConfig>{}));

    Nanoseconds now   = T;
    auto        block = [&] {
        Block blk(480, 48000.0, now);
        engine->process(blk.ctx);
        now += 10 * ms;
    };
    auto send2 = [&](std::uint32_t word0, std::uint32_t word1) {   // MIDI 2.0 from input 1
        TimedMidiMessage m;
        m.captureTime       = now - 5 * ms;
        m.message.words[0]  = word0;
        m.message.words[1]  = word1;
        m.message.wordCount = 2;
        engine->onMidi(1, m);
    };
    auto noteOn  = [&](std::uint32_t ch, std::uint32_t note) { send2(0x40900000u | (ch << 16) | (note << 8), 0x80000000u); };
    auto pitch   = [&](std::uint32_t ch, std::uint32_t note) { send2(0x40000003u | (ch << 16) | (note << 8), note << 25); };
    auto resetOf = [&](std::uint32_t ch, std::uint32_t note) { send2(0x40F00001u | (ch << 16) | (note << 8), 0); };
    auto events  = [](const FakePlugin& p) {
        std::vector<Event> all;
        for (const FakePlugin::Call& call : p.calls) all.insert(all.end(), call.events.begin(), call.events.end());
        return all;
    };
    auto isManagement = [](const MidiMessage& m) {
        return ump::messageType(m) == ump::MessageType::Midi2ChannelVoice &&
               ump::status(m) == ump::Status::PerNoteManagement;
    };
    auto resets = [&](const FakePlugin& p) {
        std::vector<MidiMessage> got;
        for (const Event& e : events(p))
            if (isManagement(e.midi)) got.push_back(e.midi);
        return got;
    };
    auto clear = [&] {
        midi2->calls.clear();
        midi1->calls.clear();
    };

    // 60 held and retuned, 64 retuned (not held), 67 retuned and then reset by the player.
    noteOn(0, 60);
    pitch(0, 60);
    pitch(0, 64);
    pitch(0, 67);
    resetOf(0, 67);
    block();
    clear();

    engine->panic();
    block();
    std::vector<Event> got = events(*midi2);
    std::vector<MidiMessage> sent = resets(*midi2);
    CHECK(sent.size() == 2);
    if (sent.size() == 2) {   // at the notes the plugin got (transposed by 2), D and S set
        CHECK(ump::noteNumber(sent[0]) == 62 && ump::noteNumber(sent[1]) == 66);
        CHECK((sent[0].words[0] & 0xFFu) == 0x03u && (sent[1].words[0] & 0xFFu) == 0x03u);
        CHECK(ump::group(sent[0]) == 0 && ump::channel(sent[0]) == 0);
    }
    std::size_t noteOff = got.size(), firstReset = got.size();   // the note-off comes first
    for (std::size_t i = 0; i < got.size(); ++i) {
        if (ump::isNoteOff(got[i].midi) && noteOff == got.size()) noteOff = i;
        if (isManagement(got[i].midi) && firstReset == got.size()) firstReset = i;
    }
    CHECK(noteOff < firstReset && firstReset < got.size());
    CHECK(resets(*midi1).empty());   // MIDI 1.0 can't be retuned this way

    // Sent once: the next Panic (past the 2 s that would cut the sound) has none.
    for (int i = 0; i < 250; ++i) block();
    clear();
    engine->panic();
    block();
    CHECK(resets(*midi2).empty());

    // 200 keys (on channels 1 to 2): the first 128 in this block, the rest in the next.
    for (std::uint32_t k = 0; k < 200; ++k) pitch(k / 100, k % 100);
    block();
    clear();
    engine->panic();
    block();
    CHECK(resets(*midi2).size() == EngineGraph::kMaxRetuneResets);
    block();
    sent = resets(*midi2);
    CHECK(sent.size() == 200);
    std::vector<int> seen(16 * 128, 0);
    for (const MidiMessage& m : sent) ++seen[ump::channel(m) * 128 + ump::noteNumber(m)];
    bool each = true;
    for (std::uint32_t k = 0; k < 200; ++k) each = each && seen[(k / 100) * 128 + k % 100 + 2] == 1;
    CHECK(each);
    block();
    CHECK(resets(*midi2).size() == 200);   // and no more
}

void testDspLoad() {
    auto engine = std::make_unique<Engine>();
    auto heavy  = std::make_shared<FakePlugin>();
    heavy->busy = std::chrono::milliseconds(3);   // of a 10 ms period
    SlotConfig slot = slotFor(heavy);
    slot.runtime    = std::make_shared<SlotRuntime>(1.0f);
    engine->commit(graphOf({slot}));
    for (int i = 0; i < 5; ++i) {
        Block blk(480, 48000.0, T);
        engine->process(blk.ctx);
    }
    const Engine::DspLoad load = engine->takeDspLoad();
    const float           row  = slot.runtime->load.take();
    CHECK(row >= 0.3f && load.peak >= row);
    CHECK(load.average > 0.0f && load.average <= load.peak);   // five blocks of a second's average: rising
    CHECK(engine->takeDspLoad().peak == 0.0f && slot.runtime->load.take() == 0.0f);   // taken

    engine->commit(nullptr);
    Block blk(480, 48000.0, T);
    engine->process(blk.ctx);
    engine->collect();
}

// Control links (docs/controls.md, milestone 1): a controller drives plugin
// parameters (a row's, a bus effect's) as ParamValue events at its frame,
// and levels after the faders; range, reverse, curve, steps; jump and
// pick-up (crossed from either side, re-armed by the plugin's own change, by
// another link moving the target, and by a song switch, not by an edit);
// consumed, or passed on.
void testControlLinks() {
    using Target = CompiledControlLink::Target;
    auto engine = std::make_unique<Engine>();
    auto synth  = std::make_shared<FakePlugin>(2, NoteDialect::Midi);   // outputs 1.0
    auto reverb = std::make_shared<FakeEffect>();
    SlotConfig slot = slotFor(synth);
    slot.runtime    = std::make_shared<SlotRuntime>(1.0f);
    BusConfig bus;
    bus.effects[0] = reverb;
    bus.runtime    = std::make_shared<SlotRuntime>(1.0f);
    auto graph = [&] { return std::make_unique<EngineGraph>(std::vector<SlotConfig>{slot}, std::vector<BusConfig>{bus}); };
    engine->commit(graph());

    auto param = [&](std::uint32_t id, double bottom, double top, double initial) {
        Target t;
        t.plugin  = synth.get();
        t.param   = id;
        t.bottom  = bottom;
        t.top     = top;
        t.initial = initial;
        return t;
    };
    auto link = [](std::uint8_t cc, bool pickUp, std::vector<Target> targets, bool passOn = false) {
        CompiledControlLink l;
        l.number  = cc;
        l.pickUp  = pickUp;
        l.passOn  = passOn;
        l.targets = std::move(targets);
        return l;
    };
    Target cutoffish = param(9, 1.0, 0.0, 0.5);   // reversed, fast start
    cutoffish.curve  = ControlCurve::FastStart;
    Target steps     = param(3, 0.0, 4.0, 0.0);   // the reverb's, stepped
    steps.plugin     = reverb.get();
    steps.stepped    = true;
    Target gain;
    gain.kind    = Target::Kind::Gain;
    gain.runtime = slot.runtime.get();
    gain.bottom  = -60.0;
    gain.top     = 0.0;
    Target master = gain;
    master.kind   = Target::Kind::Master;
    TransportControl control;
    control.links = {link(74, true, {param(7, 0.2, 0.8, 0.5)}),   // pick-up, from 0.5
                     link(11, false, {cutoffish, steps, gain}),     // jump: a macro
                     link(12, true, {param(9, 0.0, 1.0, 0.5)}),     // pick-up, on 11's parameter 9
                     link(1, false, {master}, true)};               // passed on
    control.links[0].targets[0].origin = 42;   // for linkStates()
    control.links[1].targets[2].origin = 7;
    auto stateOf = [&](std::uint64_t origin) {
        for (const Engine::LinkState& s : engine->linkStates())
            if (s.origin == origin) return s;
        return Engine::LinkState{~std::uint64_t{0}};
    };
    auto sequences = [&] { return std::make_unique<SequenceSet>(std::vector<CompiledSequence>{}, control); };
    engine->commitSequences(sequences());

    auto block = [&] {
        Block blk(480, 48000.0, T);
        engine->process(blk.ctx);
        return blk.samples[0][479];
    };
    auto cc = [&](std::uint8_t number, std::uint8_t value) {   // MIDI 1.0, at frame 240 of the next block
        TimedMidiMessage m;
        m.captureTime       = T - 5 * ms;
        m.message.words[0]  = 0x20B00000u | (std::uint32_t{number} << 8) | value;
        m.message.wordCount = 1;
        engine->onMidi(1, m);
        block();
    };
    // The values parameter `id` was sent since the last call, and any MIDI.
    auto sent = [](auto& calls, std::uint32_t id, std::size_t* midi = nullptr) {
        std::vector<double> values;
        for (const auto& call : calls)
            for (const Event& e : call.events) {
                if (e.type == EventType::ParamValue && e.param.id == id) values.push_back(e.value);
                if (e.type == EventType::Midi && midi != nullptr) ++*midi;
            }
        calls.clear();
        return values;
    };
    auto near = [](const std::vector<double>& v, double x) { return v.size() == 1 && std::fabs(v[0] - x) < 1e-6; };
    block();

    // Jump, a macro: reversed with a fast start, stepped, and the row's level.
    std::size_t midi = 0;
    cc(11, 32);
    CHECK(near(sent(synth->calls, 9, &midi), 1.0 - std::sqrt(32.0 / 127.0)) && midi == 0);   // consumed
    CHECK(reverb->received.size() == 1 && reverb->received[0].value == 1.0 && reverb->received[0].param.id == 3 &&
          reverb->received[0].sampleOffset == 240);
    for (int i = 0; i < 3; ++i) block();
    cc(11, 0);   // the level at -60 dB: silence, after the ramp
    float out = 0.0f;
    for (int i = 0; i < 3; ++i) out = block();
    CHECK(out == 0.0f);
    cc(11, 127);
    for (int i = 0; i < 3; ++i) out = block();
    CHECK(std::fabs(out - 1.0f) < 1e-5f);
    synth->calls.clear();

    // Pick-up from 0.5: nothing until the control reaches it, from below.
    cc(74, 0);    // 0.2
    cc(74, 40);   // 0.389
    CHECK(sent(synth->calls, 7).empty());
    cc(74, 80);   // 0.578: crossed 0.5
    CHECK(near(sent(synth->calls, 7), 0.2 + 0.6 * 80.0 / 127.0));
    cc(74, 0);
    CHECK(near(sent(synth->calls, 7), 0.2));

    // The plugin's own change (its GUI) re-arms it; its echo of a link's value doesn't.
    Event own;
    own.type     = EventType::ParamValue;
    own.param.id = 7;
    own.value    = 0.7;
    synth->emit.push_back(own);
    block();
    cc(74, 10);    // 0.247
    CHECK(sent(synth->calls, 7).empty());
    cc(74, 127);   // 0.8: crossed 0.7, from below
    CHECK(near(sent(synth->calls, 7), 0.8));
    own.value = 0.8;   // an echo
    synth->emit.push_back(own);
    block();
    cc(74, 64);
    CHECK(sent(synth->calls, 7).size() == 1);

    // Another link moving the target re-arms it: 11 sent parameter 9 to 0;
    // 12 picks up from there, from above too.
    cc(11, 127);
    cc(12, 100);
    CHECK(sent(synth->calls, 9).size() == 1);   // 11's
    cc(12, 1);    // 0.008: within 2% of 0
    CHECK(near(sent(synth->calls, 9), 1.0 / 127.0));

    // Passed on: the master's level, and the row hears CC 1 too.
    midi = 0;
    cc(1, 0);
    sent(synth->calls, 0, &midi);
    CHECK(midi == 1);
    for (int i = 0; i < 3; ++i) out = block();
    CHECK(out == 0.0f);
    cc(1, 127);

    // An edit keeps pick-up: 74 has picked up.
    engine->commitSequences(sequences());
    block();
    synth->calls.clear();
    cc(74, 127);
    CHECK(near(sent(synth->calls, 7), 0.8));
    // A song switch re-arms it, from the value compiled (0.5).
    engine->commitSwitch(graph(), sequences(), Engine::SwitchPlan{});
    block();
    synth->calls.clear();
    CHECK(stateOf(42).origin == 42 && stateOf(42).travel < 0.0 && !stateOf(42).waiting);   // not moved yet
    cc(74, 127);
    CHECK(sent(synth->calls, 7).empty());
    // Shown: waiting for pick-up, the control at the top, the parameter at 0.5.
    Engine::LinkState shown = stateOf(42);
    CHECK(shown.waiting && shown.travel == 1.0 && std::fabs(shown.value - 0.5) < 1e-9);
    cc(74, 30);   // 0.342: crossed from above
    CHECK(near(sent(synth->calls, 7), 0.2 + 0.6 * 30.0 / 127.0));
    shown = stateOf(42);
    CHECK(!shown.waiting && std::fabs(shown.value - (0.2 + 0.6 * 30.0 / 127.0)) < 1e-9);
    cc(11, 0);   // a level shows its dB
    CHECK(stateOf(7).value == -60.0 && engine->linkStates().size() == 6);

    engine->commit(nullptr);
    block();
    engine->collect();
}

int main() {
    testClick();
    testCountIn();
    testOnePeriodBehind();
    testCaptureToBlock();
    testBlockSplitting();
    testRoutingAndDialects();
    testTranslation();
    testHeldNotes();
    testTransposeKeepsPitchAttribute();
    testMixing();
    testGainRamp();
    testSlotMeters();
    testMute();
    testDraining();
    testSetlistTriggers();
    testSongSwitch();
    testBuses();
    testAudioEffects();
    testTransport();
    testPanic();
    testPanicRetunedKeys();
    testDspLoad();
    testControlLinks();
    testMidiEffects();
    testGraphLifecycle();
    return test::finish("Engine");
}
