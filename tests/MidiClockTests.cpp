// MIDI clock out (App/MidiClock.h, docs/sequences.md section 8): when each
// Timing Clock, Start, Stop and Song Position is due, from the transport as
// the engine publishes it; and the sender, on a fake MIDI output.

#include <atomic>
#include <chrono>
#include <cmath>
#include <map>
#include <mutex>
#include <thread>

#include "App/MidiClock.h"
#include "uw/base/Clock.h"
#include "Check.h"

using namespace stagehand;

namespace {

constexpr Nanoseconds kMs     = 1'000'000;
constexpr Nanoseconds kSecond = 1000 * kMs;
constexpr double      kClock  = 500.0 / 24.0;   // ms between clocks at 120 BPM

std::vector<std::uint8_t> statuses(const MidiClockPlan::Due& d) {
    std::vector<std::uint8_t> s;
    for (const MidiMessage& m : d.messages) s.push_back(clockStatus(m));
    return s;
}

int clocks(const MidiClockPlan::Due& d) {
    int n = 0;
    for (const MidiMessage& m : d.messages) n += clockStatus(m) == kTimingClock ? 1 : 0;
    return n;
}

Nanoseconds ms(double v) { return static_cast<Nanoseconds>(std::llround(v * 1e6)); }

Engine::Transport stopped() {
    Engine::Transport t;   // 120 BPM
    t.at = 10 * kSecond;
    return t;
}

Engine::Transport running(double beat, Nanoseconds at) {
    Engine::Transport t;
    t.running      = true;
    t.beatPosition = beat;
    t.at           = at;
    return t;
}

void testMessages() {
    const MidiMessage clock = clockMessage(kTimingClock);
    CHECK(clock.wordCount == 1 && clock.words[0] == 0x10F80000u);   // MT 0x1, group 1
    CHECK(songPositionMessage(9).words[0] == 0x10F20900u);
    CHECK(songPositionMessage(300).words[0] == 0x10F22C02u);        // 300 = 2 * 128 + 44
    CHECK(songPositionMessage(99999).words[0] == 0x10F27F7Fu);      // 16383 at most
    CHECK(clockStatus(songPositionMessage(5)) == kSongPosition);
}

// Stopped: silent, looking again within a millisecond for a start.
void testStoppedSilent() {
    MidiClockPlan plan;
    const Nanoseconds t0 = 10 * kSecond;
    auto d = plan.step(stopped(), t0, 0);
    CHECK(d.messages.empty() && d.next == t0 + kMs);
    d = plan.step(stopped(), t0 + 100 * kMs, 0);
    CHECK(d.messages.empty());
    // A count-in is the transport stopped: nothing, no Start.
    Engine::Transport counting = stopped();
    counting.countIn = 4;
    d = plan.step(counting, t0 + 110 * kMs, 0);
    CHECK(d.messages.empty());
}

// Start: Start then clock 0 when beat 0 is heard (published position plus the
// latency), then a clock every 1/24 beat.
void testStart() {
    MidiClockPlan     plan;
    const Nanoseconds t0      = 10 * kSecond;
    const Nanoseconds latency = 5 * kMs;
    plan.step(stopped(), t0 - 30 * kMs, latency);
    const Engine::Transport t = running(0.0, t0);   // beat 0 at 10 s, heard at 10.005 s
    auto d = plan.step(t, t0, latency);
    CHECK(d.messages.empty() && d.next == t0 + kMs);   // nothing before it's heard
    d = plan.step(t, t0 + latency, latency);
    CHECK((statuses(d) == std::vector<std::uint8_t>{kClockStart, kTimingClock}));
    CHECK(d.next == t0 + latency + kMs);
    d = plan.step(t, t0 + latency + ms(kClock), latency);
    CHECK(statuses(d) == std::vector<std::uint8_t>{kTimingClock});
    // Half a second on: beat 1 heard, clocks 2..24 sent, 25 due next.
    d = plan.step(t, t0 + latency + 500 * kMs, latency);
    CHECK(clocks(d) == 23 && d.messages.size() == 23);
    // Started late (the look came 3 ms after beat 0 was heard): sent at once.
    MidiClockPlan late;
    late.step(stopped(), t0 - 30 * kMs, latency);
    d = late.step(t, t0 + latency + 3 * kMs, latency);
    CHECK((statuses(d) == std::vector<std::uint8_t>{kClockStart, kTimingClock}));
}

// A tempo change bends the clock: the next clock comes from the new tempo.
void testTempoChange() {
    MidiClockPlan     plan;
    const Nanoseconds t0 = 10 * kSecond;
    plan.step(stopped(), t0 - 30 * kMs, 0);
    plan.step(running(0.0, t0), t0 + 500 * kMs, 0);   // clocks 0..24 sent (beat 1)
    Engine::Transport fast = running(1.0, t0 + 500 * kMs);
    fast.tempoBpm          = 240.0;   // clocks 250/24 ms apart now
    auto d = plan.step(fast, t0 + 500 * kMs, 0);
    CHECK(d.messages.empty());
    d = plan.step(fast, t0 + 500 * kMs + ms(250.0 / 24.0), 0);
    CHECK(clocks(d) == 1);
    d = plan.step(fast, t0 + 750 * kMs, 0);   // beat 2 at 240: clocks 26..48
    CHECK(clocks(d) == 23);
}

void testStopAndRestart() {
    MidiClockPlan     plan;
    const Nanoseconds t0 = 10 * kSecond;
    plan.step(stopped(), t0 - 30 * kMs, 0);
    plan.step(running(0.0, t0), t0 + 2000 * kMs, 0);   // 4 beats in
    auto d = plan.step(stopped(), t0 + 2010 * kMs, 0);
    CHECK(statuses(d) == std::vector<std::uint8_t>{kClockStop});
    d = plan.step(stopped(), t0 + 2040 * kMs, 0);   // stopped: silent
    CHECK(d.messages.empty());
    // Stopped and started again between two looks: the position went back.
    plan.step(running(0.0, t0 + 3000 * kMs), t0 + 5000 * kMs, 0);
    d = plan.step(running(0.0, t0 + 5002 * kMs), t0 + 5002 * kMs, 0);
    CHECK((statuses(d) == std::vector<std::uint8_t>{kClockStop, kClockStart, kTimingClock}));
}

// Sending begun mid-song: Song Position at the next sixteenth heard, then
// Continue, then the clocks from there.
void testJoin() {
    MidiClockPlan     plan;
    const Nanoseconds t0 = 10 * kSecond;
    auto d = plan.step(running(2.1, t0), t0, 0);   // 2.1 beats: sixteenth 8.4, so 9
    CHECK((statuses(d) == std::vector<std::uint8_t>{kSongPosition, kClockContinue}));
    CHECK(d.messages[0].words[0] == songPositionMessage(9).words[0]);
    d = plan.step(running(2.1, t0), t0 + 74 * kMs, 0);   // beat 2.25 is at 75 ms
    CHECK(d.messages.empty());
    d = plan.step(running(2.1, t0), t0 + 75 * kMs, 0);
    CHECK(statuses(d) == std::vector<std::uint8_t>{kTimingClock});
    // Joined at beat 0 exactly (just started): an ordinary Start.
    MidiClockPlan fresh;
    d = fresh.step(running(0.0, t0), t0, 0);
    CHECK((statuses(d) == std::vector<std::uint8_t>{kClockStart, kTimingClock}));
}

// A thread that slept three beats: no burst of 72 clocks.
void testLate() {
    MidiClockPlan     plan;
    const Nanoseconds t0 = 10 * kSecond;
    plan.step(stopped(), t0 - 30 * kMs, 0);
    plan.step(running(0.0, t0), t0, 0);
    auto d = plan.step(running(0.0, t0), t0 + 1500 * kMs, 0);
    CHECK(clocks(d) <= 2);
    d = plan.step(running(0.0, t0), t0 + 1500 * kMs + ms(kClock), 0);   // and on from there
    CHECK(clocks(d) == 1);
}

// Clocking while stopped (setWhileStopped): Stop once, then clocks at the
// tempo, each a clock's length after the last; a start sends Start just
// before clock 0, as without it.
void testWhileStopped() {
    const Nanoseconds t0 = 10 * kSecond;
    const Nanoseconds c  = ms(kClock);   // 20.833 ms at 120 BPM
    {   // stopped from the first look: a clock at once, then at the tempo
        MidiClockPlan plan;
        plan.setWhileStopped(true);
        auto d = plan.step(stopped(), t0, 0);
        CHECK(statuses(d) == std::vector<std::uint8_t>{kTimingClock});
        CHECK(d.next == t0 + kMs);
        d = plan.step(stopped(), t0 + c - kMs / 10, 0);
        CHECK(d.messages.empty() && d.next == t0 + c);
        d = plan.step(stopped(), t0 + c, 0);
        CHECK(statuses(d) == std::vector<std::uint8_t>{kTimingClock});
        d = plan.step(stopped(), t0 + 500 * kMs, 0);   // a beat on: clocks 2..24
        CHECK(clocks(d) == 23 && d.messages.size() == 23);
        // A count-in is the transport stopped: clocks on, no Start.
        Engine::Transport counting = stopped();
        counting.countIn = 4;
        d = plan.step(counting, t0 + 500 * kMs + c, 0);
        CHECK(statuses(d) == std::vector<std::uint8_t>{kTimingClock});
    }
    {   // Stop once as it stops, then a clock a clock's length after it
        MidiClockPlan plan;
        plan.setWhileStopped(true);
        plan.step(stopped(), t0 - 30 * kMs, 0);
        plan.step(running(0.0, t0), t0 + 2000 * kMs, 0);   // 4 beats in
        auto d = plan.step(stopped(), t0 + 2010 * kMs, 0);
        CHECK(statuses(d) == std::vector<std::uint8_t>{kClockStop});
        CHECK(d.next == t0 + 2010 * kMs + kMs);
        d = plan.step(stopped(), t0 + 2010 * kMs + c, 0);
        CHECK(statuses(d) == std::vector<std::uint8_t>{kTimingClock});
        d = plan.step(stopped(), t0 + 2510 * kMs + c, 0);   // a beat later: 24 clocks, no second Stop
        CHECK(clocks(d) == 24 && d.messages.size() == 24);
        // A start: Start then clock 0 when beat 0 is heard, as without it.
        const Nanoseconds s0 = t0 + 3000 * kMs;
        d = plan.step(running(0.0, s0), s0 - 2 * kMs, 0);
        CHECK(d.messages.empty());
        d = plan.step(running(0.0, s0), s0, 0);
        CHECK((statuses(d) == std::vector<std::uint8_t>{kClockStart, kTimingClock}));
        d = plan.step(running(0.0, s0), s0 + c, 0);
        CHECK(statuses(d) == std::vector<std::uint8_t>{kTimingClock});
    }
    {   // a tempo change while stopped: the next clock is the new tempo's
        MidiClockPlan plan;
        plan.setWhileStopped(true);
        plan.step(stopped(), t0, 0);
        Engine::Transport fast = stopped();
        fast.tempoBpm          = 240.0;
        const Nanoseconds cFast = ms(250.0 / 24.0);
        auto d = plan.step(fast, t0 + cFast - kMs / 10, 0);
        CHECK(d.messages.empty() && d.next == t0 + cFast);
        d = plan.step(fast, t0 + cFast, 0);
        CHECK(clocks(d) == 1);
        d = plan.step(fast, t0 + cFast + 250 * kMs, 0);   // a beat at 240: 24 more
        CHECK(clocks(d) == 24);
    }
    {   // late (the thread slept): no burst; turned off: silent, no Stop
        MidiClockPlan plan;
        plan.setWhileStopped(true);
        plan.step(stopped(), t0, 0);
        auto d = plan.step(stopped(), t0 + 1500 * kMs, 0);
        CHECK(clocks(d) == 1);
        plan.setWhileStopped(false);
        d = plan.step(stopped(), t0 + 1600 * kMs, 0);
        CHECK(d.messages.empty() && d.next == t0 + 1600 * kMs + kMs);
        plan.setWhileStopped(true);   // on again: a clock at once
        d = plan.step(stopped(), t0 + 1700 * kMs, 0);
        CHECK(statuses(d) == std::vector<std::uint8_t>{kTimingClock});
        plan.reset();   // the choice stays
        CHECK(plan.clocksWhileStopped());
    }
}

// --- the sender, on a fake output ----------------------------------------------

struct FakeOutput final : uw::MidiOutput {
    std::mutex                 m;
    std::vector<std::string>   names{"IAC Bus 1", "Volca Beats"};
    std::map<MidiDestinationHandle, std::vector<std::uint8_t>> sent;
    std::map<MidiDestinationHandle, std::string>               opened;
    MidiDestinationHandle      next = 1;

    std::vector<MidiDestinationInfo> enumerate() override {
        std::vector<MidiDestinationInfo> list;
        for (const std::string& n : names) list.push_back(MidiDestinationInfo{"id:" + n, n});
        return list;
    }
    MidiDestinationHandle open(const std::string& id) override {
        opened[next] = id;
        return next++;
    }
    MidiDestinationHandle openVirtual(const std::string& name, MidiProtocol, std::int32_t) override {
        opened[next] = "virtual:" + name;
        return next++;
    }
    void         close(MidiDestinationHandle h) override { opened.erase(h); }
    MidiProtocol protocol(MidiDestinationHandle) const override { return MidiProtocol::Midi1; }
    bool send(MidiDestinationHandle h, const MidiMessage* messages, std::size_t count) override {
        std::lock_guard l(m);
        for (std::size_t i = 0; i < count; ++i) sent[h].push_back(clockStatus(messages[i]));
        return opened.count(h) != 0;
    }
    const char* name() const override { return "fake"; }
    std::vector<std::uint8_t> copy(MidiDestinationHandle h) {
        std::lock_guard l(m);
        return sent[h];
    }
    std::size_t count(MidiDestinationHandle h) {
        std::lock_guard l(m);
        return sent[h].size();
    }
};

// An audio thread for the engine: 256-frame blocks in real time.
struct FakeAudio {
    Engine&           engine;
    std::atomic<bool> quit{false};
    std::thread       thread;
    explicit FakeAudio(Engine& e) : engine(e) {
        thread = std::thread([this] {
            std::vector<float> l(256), r(256);
            float*             ch[2] = {l.data(), r.data()};
            auto               next  = std::chrono::steady_clock::now();
            while (!quit) {
                AudioCallbackContext ctx;
                ctx.frameCount      = 256;
                ctx.blockStartTime  = nowNanoseconds();
                ctx.time.sampleRate = 48000.0;
                ctx.output          = AudioBuffer{ch, 2, 256};
                engine.process(ctx);
                next += std::chrono::nanoseconds(5'333'333);
                std::this_thread::sleep_until(next);
            }
        });
    }
    ~FakeAudio() {
        quit = true;
        thread.join();
    }
};

void testSender() {
    const auto engine = std::make_unique<Engine>();   // 120 BPM
    FakeAudio  audio(*engine);
    FakeOutput out;
    {
        MidiClockSender sender(*engine, out, 0.0);
        CHECK(sender.destinations() == out.names);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        CHECK(out.sent.empty());   // nowhere to send: silent
        CHECK(!sender.setDestination("Nowhere"));
        CHECK(sender.setDestination("Volca Beats") && out.opened.size() == 1);
        CHECK(sender.setPublished(true) && out.opened.size() == 2);
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        CHECK(out.count(1) == 0);   // stopped: silent
        engine->sendTransportCommand(Engine::TransportCommand::Start);
        std::this_thread::sleep_for(std::chrono::milliseconds(120));
        CHECK(out.count(1) >= 4 && out.count(2) >= 4);   // Start, a clock every 20.8 ms, to both
        CHECK(out.copy(1).front() == kClockStart);
        engine->sendTransportCommand(Engine::TransportCommand::Stop);
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        const std::size_t stoppedAt = out.count(1);
        CHECK(out.copy(1).back() == kClockStop);
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        CHECK(out.count(1) == stoppedAt);   // silent again
        engine->sendTransportCommand(Engine::TransportCommand::Start);
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        engine->sendTransportCommand(Engine::TransportCommand::Stop);
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        sender.setWhileStopped(true);   // clocks on while stopped
        const std::size_t idleFrom = out.count(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(110));
        CHECK(out.count(1) >= idleFrom + 3);
        CHECK(out.copy(1).back() == kTimingClock);
        sender.setWhileStopped(false);
        CHECK(sender.setDestination("") && out.opened.size() == 1);
        CHECK(sender.setPublished(false) && out.opened.empty());
        const std::size_t after = out.count(2);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        CHECK(out.count(2) == after);
    }
    CHECK(out.opened.empty());
}

} // namespace

int main() {
    testMessages();
    testStoppedSilent();
    testStart();
    testTempoChange();
    testStopAndRestart();
    testJoin();
    testLate();
    testWhileStopped();
    testSender();
    return test::finish("MidiClock");
}
