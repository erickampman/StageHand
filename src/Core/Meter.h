#pragma once

#include "uw/base/TimeInfo.h"

namespace stagehand {

// The rack's beat: what its tempo counts, the beat lights and the click count,
// and a sequence's rate is per (docs/sequences.md, section 1). A compound
// meter's dotted beat (6/8, 9/8, 12/8), else the meter's own note (4/4 a
// quarter, 7/8 an eighth, 2/2 a half). The engine's clock and CLAP's timeline
// stay in quarter notes; these convert.

// One beat's length, in quarter notes: 4/4 1, 6/8 1.5, 7/8 0.5.
constexpr double beatQuarters(int numerator, int denominator) noexcept {
    return uw::metronomePulse(numerator, denominator, false).beats;
}

// Beats in a bar: 4/4 4, 6/8 2, 7/8 7.
constexpr int beatsPerBar(int numerator, int denominator) noexcept {
    return uw::metronomePulse(numerator, denominator, false).perBar;
}

// The rack's tempo (beats a minute) as quarter notes a minute.
constexpr double quarterBpm(double bpm, int numerator, int denominator) noexcept {
    return bpm * beatQuarters(numerator, denominator);
}

} // namespace stagehand
