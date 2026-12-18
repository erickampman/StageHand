#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "uw/midi/MidiOutput.h"
#include "Core/UwNames.h"
#include "Engine/Engine.h"

namespace stagehand {

// MIDI clock out (docs/sequences.md, section 8): 24 Timing Clocks a quarter
// note at the transport's tempo, with Start and Stop as it starts and stops,
// so a drum machine, an arpeggiator or another app keeps time with StageHand.

// System real-time messages, as MIDI 1.0 status bytes.
inline constexpr std::uint8_t kTimingClock  = 0xF8;
inline constexpr std::uint8_t kClockStart   = 0xFA;
inline constexpr std::uint8_t kClockContinue = 0xFB;
inline constexpr std::uint8_t kClockStop    = 0xFC;
inline constexpr std::uint8_t kSongPosition = 0xF2;
inline constexpr int          kClocksPerQuarter = 24;

// A system message as a UMP (MT 0x1, group 1): protocol-neutral, so it goes to
// MIDI 1.0 and MIDI 2.0 receivers alike. Song Position counts sixteenths
// (6 clocks), 0..16383.
MidiMessage clockMessage(std::uint8_t status) noexcept;
MidiMessage songPositionMessage(int sixteenths) noexcept;
std::uint8_t clockStatus(const MidiMessage& message) noexcept;   // its status byte

// When each message is due, from the transport as the engine publishes it. No
// timer or MIDI of its own: the caller says what time it is and sends what
// step() returns, so the tests step time by hand.
//
// - Running: clock k is due when beat k/24 is heard (Engine::Transport::at,
//   plus the output latency), from the latest position and tempo, so a tempo
//   change bends the clock with the sound. A start puts Start just before
//   clock 0, at beat 0 as heard: a receiver counts its first beat from the
//   first clock after Start. A count-in is the transport stopped; Start comes
//   at bar 1, with the plugins'. Sending begun while it runs (a destination
//   chosen mid-song) joins at the next sixteenth: Song Position, Continue.
// - Stopped: Stop as the transport stops, then nothing until it starts (as
//   most DAWs do: gear that ignores Start and Stop stops too). Or, with
//   setWhileStopped(true), Stop and then clocks on at the tempo, a clock's
//   length after the last (the latest tempo), so a receiver that keeps its own
//   grid (an arpeggiator started by hand) keeps StageHand's tempo; a start
//   still sends Start just before clock 0.
// - Late (a thread that slept too long): clocks more than a beat behind are
//   skipped, not sent in a burst.
class MidiClockPlan {
public:
    struct Due {
        std::vector<MidiMessage> messages;   // to send now, in order
        Nanoseconds               next = 0;   // when the next one is due
    };
    // `latency`: the output latency, in nanoseconds.
    Due step(const Engine::Transport& transport, Nanoseconds now, Nanoseconds latency);
    // Forget the transport: sending begins again (it had stopped). The
    // while-stopped choice stays.
    void reset() noexcept {
        MidiClockPlan fresh;
        fresh.whileStopped = whileStopped;
        *this              = fresh;
    }
    // Clocks while stopped too (Rig::clockWhileStopped). Off at first.
    void setWhileStopped(bool on) noexcept {
        whileStopped = on;
        idling       = false;
    }
    bool clocksWhileStopped() const noexcept { return whileStopped; }

private:
    bool         whileStopped = false;
    bool         fresh    = true;    // nothing seen yet: a run under way is joined, not started
    bool         running  = false;   // as last seen
    bool         started  = false;   // Start (or Continue) sent for this run
    std::int64_t tick     = 0;       // running: the next clock, from beat 0
    double       heard    = 0.0;     // running: the beat heard at the last look
    // Stopped, clocking: the clocks counted from `idleFrom` at `idleTempo`
    // (counted afresh from the last when the tempo changes, so no drift).
    bool         idling    = false;
    Nanoseconds  idleFrom  = 0;
    std::int64_t idleNext  = 0;       // the next clock due, counted from idleFrom (clock 0)
    double       idleTempo = 0.0;
};

// Where the clock goes: a destination, by name, and/or a source StageHand
// publishes for other apps. Implemented by MidiClockSender; the tests use a
// fake. Main thread.
class ClockOutput {
public:
    virtual ~ClockOutput() = default;
    virtual std::vector<std::string> destinations() = 0;   // to choose from
    // Send to `name` ("" = no destination). False if it isn't there (it's
    // opened when it appears: sync()).
    virtual bool setDestination(const std::string& name) = 0;
    // Publish a source named "StageHand Clock". False if the platform refused.
    virtual bool setPublished(bool on) = 0;
    // Clocks while the transport is stopped too (MidiClockPlan::setWhileStopped).
    virtual void setWhileStopped(bool on) = 0;
    // True once after destinations came or went: then setDestination() again.
    virtual bool takeChanged() = 0;
};

// The clock's thread and its MIDI output: wakes at each clock (and every
// millisecond, to see a start or stop), and sends what MidiClockPlan says.
class MidiClockSender final : public ClockOutput {
public:
    // `latencySeconds`: the audio output's, so the clock is heard with the sound.
    MidiClockSender(const Engine& engine, uw::MidiOutput& output, double latencySeconds);
    ~MidiClockSender() override;

    std::vector<std::string> destinations() override;
    bool                     setDestination(const std::string& name) override;
    bool                     setPublished(bool on) override;
    void                     setWhileStopped(bool on) override;
    bool                     takeChanged() override;

    static constexpr const char* kPublishedName = "StageHand Clock";

private:
    void run();
    bool sending() const { return destination != kInvalidMidiDestination || published != kInvalidMidiDestination; }
    Engine::Transport transportNow() const;   // two reads that agree: not torn between blocks

    const Engine&             engine;
    uw::MidiOutput&           output;
    const Nanoseconds         latency;
    std::mutex                lock;            // output, the handles and the plan
    std::condition_variable   wake;
    MidiClockPlan             plan;
    std::string               destinationName;
    MidiDestinationHandle     destination = kInvalidMidiDestination;
    MidiDestinationHandle     published   = kInvalidMidiDestination;
    std::uint64_t             changesSeen = 0;
    bool                      quitting    = false;
    std::thread               thread;
};

} // namespace stagehand
