#include "App/MidiClock.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iterator>
#include <utility>

#include "uw/base/Clock.h"

#ifdef __APPLE__
#include <pthread.h>
#endif

namespace stagehand {

MidiMessage clockMessage(std::uint8_t status) noexcept {
    MidiMessage m;
    m.words[0]  = (0x1u << 28) | (static_cast<std::uint32_t>(status) << 16);
    m.wordCount = 1;
    return m;
}

MidiMessage songPositionMessage(int sixteenths) noexcept {
    const auto  p = static_cast<std::uint32_t>(std::clamp(sixteenths, 0, 16383));
    MidiMessage m = clockMessage(kSongPosition);
    m.words[0] |= ((p & 0x7F) << 8) | (p >> 7);
    return m;
}

std::uint8_t clockStatus(const MidiMessage& message) noexcept {
    return static_cast<std::uint8_t>((message.words[0] >> 16) & 0xFF);
}

namespace {
constexpr Nanoseconds kPoll = 1'000'000;   // a start or stop is seen within a millisecond
}

MidiClockPlan::Due MidiClockPlan::step(const Engine::Transport& t, Nanoseconds now, Nanoseconds latency) {
    Due          d;
    const double tempo   = t.tempoBpm > 0.0 ? t.tempoBpm : 120.0;
    const double nsBeat  = 60e9 / tempo;
    const bool   joining = std::exchange(fresh, false) && t.running;

    if (t.running) {
        idling = false;
        // When beat `beat` is heard, from the latest published position.
        auto heardAt = [&](double beat) {
            return t.at + latency + static_cast<Nanoseconds>(std::llround((beat - t.beatPosition) * nsBeat));
        };
        const double heardNow = t.beatPosition + static_cast<double>(now - t.at - latency) / nsBeat;
        // Stopped and started again between two looks: the beat heard went
        // back. (Not the published position: it stands still if the audio
        // stops, while the beat heard goes on.)
        if (running && heardNow < heard - 0.5) {
            d.messages.push_back(clockMessage(kClockStop));
            running = false;
        }
        heard = heardNow;
        if (!running) {
            running = true;
            started = false;
            tick    = 0;
            if (joining && heardNow > 0.0) {
                // Under way already: join at the next sixteenth (6 clocks) heard.
                const auto sixteenth = static_cast<std::int64_t>(std::ceil(heardNow * 4.0 - 1e-9));
                if (sixteenth <= 16383) {
                    tick = sixteenth * 6;
                    d.messages.push_back(songPositionMessage(static_cast<int>(sixteenth)));
                    d.messages.push_back(clockMessage(kClockContinue));
                    started = true;
                } else {   // past what Song Position reaches: start at the next beat
                    tick = static_cast<std::int64_t>(std::ceil(heardNow - 1e-9)) * kClocksPerQuarter;
                }
            }
        }
        Nanoseconds at = heardAt(static_cast<double>(tick) / kClocksPerQuarter);
        while (at <= now) {
            if (static_cast<double>(now - at) > nsBeat) {
                // Far behind (the thread slept): skip to now, not a burst. Before
                // Start, to a beat, so the receiver's beats are StageHand's.
                const double ahead = started ? std::ceil(heardNow * kClocksPerQuarter - 1e-9)
                                             : std::ceil(heardNow - 1e-9) * kClocksPerQuarter;
                tick = std::max(tick, static_cast<std::int64_t>(ahead));
                at   = heardAt(static_cast<double>(tick) / kClocksPerQuarter);
                if (at <= now) at = now;   // rounding: send it now
                continue;
            }
            if (!started) {
                d.messages.push_back(clockMessage(kClockStart));
                started = true;
            }
            d.messages.push_back(clockMessage(kTimingClock));
            ++tick;
            at = heardAt(static_cast<double>(tick) / kClocksPerQuarter);
        }
        d.next = std::min(at, now + kPoll);
        return d;
    }

    // Stopped: Stop, then silence until the next start; or, while stopped
    // too, clocks on at the tempo, each a clock's length after the last.
    if (running) {
        d.messages.push_back(clockMessage(kClockStop));
        running = false;
        started = false;
        if (whileStopped) {   // the first a clock's length after Stop
            idling    = true;
            idleFrom  = now;
            idleNext  = 1;
            idleTempo = tempo;
        }
    }
    d.next = now + kPoll;
    if (!whileStopped) return d;
    const double nsClock = nsBeat / kClocksPerQuarter;
    auto clockAt = [&](std::int64_t k) { return idleFrom + static_cast<Nanoseconds>(std::llround(k * nsClock)); };
    if (!idling) {   // just turned on, or nothing seen yet: one now
        idling    = true;
        idleFrom  = now;
        idleNext  = 0;
        idleTempo = tempo;
    } else if (tempo != idleTempo) {   // count on from the last clock, at the new tempo
        idleFrom  = clockAt(idleNext - 1);
        idleNext  = 1;
        idleTempo = tempo;
    }
    Nanoseconds at = clockAt(idleNext);
    if (static_cast<double>(now - at) > nsBeat) {   // far behind (the thread slept): not a burst
        idleFrom = now;
        idleNext = 0;
        at       = now;
    }
    while (at <= now) {
        d.messages.push_back(clockMessage(kTimingClock));
        at = clockAt(++idleNext);
    }
    d.next = std::min(at, d.next);
    return d;
}

// --- MidiClockSender ---------------------------------------------------------------
// uw::MidiOutput is for one thread at a time: here every call on it, from the
// main thread or the clock's, holds `lock`.

MidiClockSender::MidiClockSender(const Engine& e, uw::MidiOutput& out, double latencySeconds)
    : engine(e), output(out), latency(static_cast<Nanoseconds>(std::llround(latencySeconds * 1e9))) {
    changesSeen = output.changes();
    thread      = std::thread([this] { run(); });
}

MidiClockSender::~MidiClockSender() {
    {
        std::lock_guard l(lock);
        quitting = true;
    }
    wake.notify_all();
    thread.join();
    if (destination != kInvalidMidiDestination) output.close(destination);
    if (published != kInvalidMidiDestination) output.close(published);
}

std::vector<std::string> MidiClockSender::destinations() {
    std::lock_guard          l(lock);
    std::vector<std::string> names;
    for (const MidiDestinationInfo& d : output.enumerate()) names.push_back(d.name);
    return names;
}

bool MidiClockSender::setDestination(const std::string& name) {
    std::lock_guard l(lock);
    if (name == destinationName && destination != kInvalidMidiDestination) return output.sync(destination);
    const bool was = sending();
    if (destination != kInvalidMidiDestination) output.close(destination);
    destination     = kInvalidMidiDestination;
    destinationName = name;
    if (name.empty()) return true;
    for (const MidiDestinationInfo& d : output.enumerate())
        if (d.name == name) {
            destination = output.open(d.id);
            break;
        }
    if (!was && sending()) plan.reset();
    wake.notify_all();
    return destination != kInvalidMidiDestination;
}

bool MidiClockSender::setPublished(bool on) {
    std::lock_guard l(lock);
    if (on == (published != kInvalidMidiDestination)) return true;
    const bool was = sending();
    if (on) {
        published = output.openVirtual(kPublishedName, MidiProtocol::Midi1);
    } else {
        output.close(published);
        published = kInvalidMidiDestination;
    }
    if (!was && sending()) plan.reset();
    wake.notify_all();
    return !on || published != kInvalidMidiDestination;
}

void MidiClockSender::setWhileStopped(bool on) {
    std::lock_guard l(lock);
    if (on == plan.clocksWhileStopped()) return;
    plan.setWhileStopped(on);
    wake.notify_all();
}

bool MidiClockSender::takeChanged() {
    std::lock_guard     l(lock);
    const std::uint64_t now = output.changes();
    return std::exchange(changesSeen, now) != now;
}

Engine::Transport MidiClockSender::transportNow() const {
    Engine::Transport t = engine.transport();
    for (int i = 0; i < 4; ++i) {   // the engine publishes field by field: read until two agree
        const Engine::Transport again = engine.transport();
        if (again.at == t.at && again.beatPosition == t.beatPosition && again.running == t.running &&
            again.tempoBpm == t.tempoBpm)
            return again;
        t = again;
    }
    return t;
}

void MidiClockSender::run() {
#ifdef __APPLE__
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
    std::unique_lock l(lock);
    MidiMessage      batch[64];
    while (!quitting) {
        if (!sending()) {
            wake.wait(l);
            continue;
        }
        const Nanoseconds        now = nowNanoseconds();
        const MidiClockPlan::Due due = plan.step(transportNow(), now, latency);
        for (std::size_t i = 0; i < due.messages.size();) {
            const std::size_t n = std::min(due.messages.size() - i, std::size(batch));
            std::copy_n(due.messages.begin() + static_cast<std::ptrdiff_t>(i), n, batch);
            if (destination != kInvalidMidiDestination) output.send(destination, batch, n);
            if (published != kInvalidMidiDestination) output.send(published, batch, n);
            i += n;
        }
        wake.wait_for(l, std::chrono::nanoseconds(std::max<Nanoseconds>(due.next - nowNanoseconds(), 0)));
    }
}

} // namespace stagehand
