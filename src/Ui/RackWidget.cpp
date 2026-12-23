#include "Ui/RackWidget.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <sstream>
#include <fstream>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

#include "uw/help/AboutPage.h"
#include "uw/base/Clock.h"
#include "uw/ump/Ump.h"
#include "Core/Meter.h"
#include "Core/UwNames.h"
#include "Session/RackFile.h"
#include "Session/SetFile.h"
#include "Session/SetlistFile.h"

extern const unsigned char kBrandLogo[];   // the Unlikelyware logo (PNG), in BrandLogo.cpp
extern const unsigned int  kBrandLogoSize;

namespace stagehand {

namespace dgl = DGL_NAMESPACE;
using namespace ui;

namespace {

// --- look --------------------------------------------------------------------------
// Logical pixels, multiplied by the window's scale factor when drawn. Stage-first:
// dark, high contrast, big enough to hit.

constexpr float kToolbarH   = 44.0f;
constexpr float kSetlistH   = 40.0f;   // the setlist row, above the toolbar while a setlist is open
constexpr float kRowH       = 64.0f;
constexpr float kStatusH    = 30.0f;
constexpr float kInputW     = 330.0f;
constexpr float kTransportX = kInputW;   // the toolbar's transport, at the input column's edge
constexpr float kPluginW    = 270.0f;
constexpr float kMinOutputW = 330.0f;
constexpr float kRemoveSize = 26.0f;   // the red X at each row's right end
constexpr float kMidiW      = 34.0f;
constexpr float kPanicW     = 58.0f;
constexpr float kStripeW    = 5.0f;    // a row's colour, at its left edge
// renamingId while a row's name is being typed: no sequence id can look like it.
const std::string kRowRename = "\x01row:";
// The beat display (docs/perform.md): a pulse is lit (and the edge flashes)
// for this long, fading; and drawn this far ahead, for the time a frame takes
// to reach the screen.
constexpr double kPulseLitSeconds = 0.18;
constexpr double kDisplayLagSeconds = 1.0 / 60.0;
constexpr float  kEdgeFlashW = 14.0f;
constexpr float kTintLeft   = 0.22f;   // how much of it the background takes: by the stripe,
constexpr float kTintRight  = 0.04f;   // fading across the row

// The rows' colours, in order (then again): distinct hues, alike in
// brightness, so none shouts on a dark stage.
constexpr UiColor kRowColors[] = {{92, 140, 230}, {64, 178, 170}, {120, 190, 90}, {214, 178, 70},
                                  {226, 128, 72}, {220, 92, 118}, {164, 112, 222}, {200, 104, 184}};
constexpr std::size_t kRowColorCount = sizeof kRowColors / sizeof kRowColors[0];

UiColor mix(UiColor base, UiColor tint, float amount) {
    auto channel = [amount](int a, int b) { return static_cast<int>(std::lround(a + (b - a) * amount)); };
    return UiColor{channel(base.r, tint.r), channel(base.g, tint.g), channel(base.b, tint.b)};
}   // a MIDI control button (the DIN plug)
constexpr float kMinDb      = -60.0f;   // one scale for fader and meters, so they line up
constexpr float kMaxDb      = 6.0f;
constexpr float kKeyBarX    = kPad + 16.0f;   // 128 keys at 1 logical pixel each
constexpr float kDockHeadH  = 28.0f;   // the sources dock: header, inputs row, sequence rows
constexpr float kInputsH    = 34.0f;
constexpr float kSeqRowH    = 44.0f;
constexpr float kBusH       = 48.0f;   // a rig bus strip (docs/rig.md), between the rows and the dock
constexpr float kSendW      = 46.0f;   // a row's send box (A, B), left of its fader

float dbToPos(float db) {
    return std::clamp((db - kMinDb) / (kMaxDb - kMinDb), 0.0f, 1.0f);
}

std::string dbText(float db) {
    char text[32];
    std::snprintf(text, sizeof text, "%+.1f dB", static_cast<double>(db));
    return text;
}

std::string noteName(int note) {   // MIDI 60 = C4
    static const char* const names[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    return names[note % 12] + std::to_string(note / 12 - 1);
}

std::string maskText(const char* what, std::uint16_t mask) {
    if (mask == 0xFFFF) return std::string(what) + " all";
    std::string text  = what;
    int         shown = 0;
    for (int i = 0; i < 16; ++i) {
        if (((mask >> i) & 1u) == 0) continue;
        if (shown == 3) return text + ",...";
        text += (shown++ ? "," : " ") + std::to_string(i + 1);
    }
    return text;
}

// Toggle one channel or group. From "all", a click selects just that one; the
// last one can't be switched off (a row hearing nothing is a stage hazard).
std::uint16_t toggleBit(std::uint16_t mask, int bit) {
    const auto b = static_cast<std::uint16_t>(1u << bit);
    if (mask == 0xFFFF) return b;
    const auto next = static_cast<std::uint16_t>(mask ^ b);
    return next == 0 ? mask : next;
}

int velocity7(std::uint16_t v16) {
    return static_cast<int>(ump::scaleDown(v16, 16, 7));
}

std::uint16_t velocity16(int v7) {
    return static_cast<std::uint16_t>(ump::scaleUp(static_cast<std::uint32_t>(v7), 7, 16));
}

bool sameSource(const MidiSourceRef& a, const MidiSourceRef& b) {
    return a.kind == b.kind && (a.kind == MidiSourceRef::Kind::All || a.name == b.name);
}

const char* protocolText(SourceProtocol p) {
    return p == SourceProtocol::Midi2 ? "2.0" : p == SourceProtocol::Midi1 ? "1.0" : "mix";
}

} // namespace

RackWidget::RackWidget(dgl::Window& window, RackController& rackController)
    : UiWidget(window), controller(rackController) {}

void RackWidget::showNotice(const std::string& text, double now) {
    notice      = text;
    noticeUntil = now + 4.0;
}

// The same phases the drawing uses: the MIDI and Play/Stop blinks (0.5 s) and
// the text caret (1 s).
std::uint32_t RackWidget::timedLook(double now) const {
    const RackViewModel& v = controller.view();
    bool blinking          = v.transport.learning || v.setlist.learning || v.looperSwitchLearning ||
                             v.transport.panicLearning || v.controlLinkLearning;
    for (const LooperRowModel& looper : v.loopers) blinking = blinking || looper.waiting;
    for (const SequenceRowModel& seq : v.sequences)
        blinking = blinking || seq.learning || seq.state == SequenceState::Starting ||
                   seq.state == SequenceState::Stopping;
    std::uint32_t look = 0;
    if (blinking && std::fmod(now, 0.5) < 0.25) look |= 1u;
    if (editingText() && std::fmod(now, 1.0) < 0.6) look |= 2u;
    if (!notice.empty() && now < noticeUntil) look |= 4u;
    return look;
}

// --- geometry ------------------------------------------------------------------------

float RackWidget::outputX() const {
    return kInputW + kPluginW;
}
float RackWidget::outputW() {
    return std::max(kMinOutputW, width() - outputX());
}
// The setlist row (when open), then the toolbar, then the rows.
float RackWidget::toolbarY() const {
    return controller.view().setlist.open ? kSetlistH : 0.0f;
}
float RackWidget::topH() const {
    return toolbarY() + kToolbarH;
}
float RackWidget::rowsHeight() {   // the rows' area (and the buses', when they scroll)
    return busesScroll() ? dockTop() - topH() : dockTop() - rigHeight() - topH();
}
bool RackWidget::busesScroll() {
    const float rows = static_cast<float>(controller.view().rows.size()) * kRowH;
    return rigHeight() > 0.0f && rows + rigHeight() > dockTop() - topH() + 0.5f;
}
float RackWidget::rigHeight() const {
    return controller.view().rig.loaded ? kBusH * kRigBuses : 0.0f;
}
float RackWidget::rigTop() {
    if (busesScroll()) return topH() + static_cast<float>(controller.view().rows.size()) * kRowH - scrollY;
    return dockTop() - rigHeight();
}
// The dock grows with its sequences, up to a little over half the space; past
// that its sequence rows scroll.
float RackWidget::dockHeight() {
    // At least one row's height: an empty dock shows how to add one. Loopers
    // are rows under the sequences.
    const float rows = static_cast<float>(
        std::max<std::size_t>(controller.view().sequences.size() + controller.view().loopers.size(), 1));
    const float want = kDockHeadH + kInputsH + rows * kSeqRowH;
    const float most = std::max(kDockHeadH + kInputsH + kSeqRowH, (height() - topH() - kStatusH) * 0.55f);
    return std::min(want, most);
}
float RackWidget::wantedHeight() const {
    const RackViewModel& v    = controller.view();
    const auto           rows = static_cast<float>(std::clamp<std::size_t>(v.rows.size(), 3, 10));
    const auto sources = static_cast<float>(std::clamp<std::size_t>(v.sequences.size() + v.loopers.size(), 1, 4));
    return topH() + rows * kRowH + rigHeight() + kDockHeadH + kInputsH + sources * kSeqRowH + kStatusH;
}
float RackWidget::dockTop() {
    return height() - kStatusH - dockHeight();
}
float RackWidget::dockMaxScroll() {
    const float content =
        static_cast<float>(controller.view().sequences.size() + controller.view().loopers.size()) * kSeqRowH;
    return std::max(0.0f, content - (dockHeight() - kDockHeadH - kInputsH));
}
float RackWidget::rowY(std::size_t row) const {
    return topH() + static_cast<float>(row) * kRowH - scrollY;
}
float RackWidget::faderX0() const {   // after M, and the send boxes when there's a rig
    return outputX() + kPad + 30.0f + 14.0f + (controller.view().rig.loaded ? kSendW + 8.0f : 0.0f);
}
float RackWidget::faderX1() {   // the gain and output text, then the red X, to its right
    return outputX() + outputW() - kPad - 76.0f - 22.0f - kRemoveSize - 8.0f;
}
float RackWidget::maxScroll() {
    const float content = static_cast<float>(controller.view().rows.size()) * kRowH + (busesScroll() ? rigHeight() : 0.0f);
    return std::max(0.0f, content - rowsHeight());
}

// --- drawing helpers -----------------------------------------------------------------

// Two thin bars (L, R) on the fader's scale, with a peak-hold tick each.
void RackWidget::meterBars(float x0, float x1, float y, const float db[2], const float hold[2]) {
    const float w = x1 - x0;
    for (int c = 0; c < 2; ++c) {
        const float by = y + static_cast<float>(c) * 7.0f;
        box(x0, by, w, 5.0f, kBarBg);
        const float level = dbToPos(db[c]);
        if (db[c] > kMinDb) {
            const float greenEnd = dbToPos(-6.0f), amberEnd = dbToPos(0.0f);
            box(x0, by, w * std::min(level, greenEnd), 5.0f, kGreen);
            if (level > greenEnd) box(x0 + w * greenEnd, by, w * (std::min(level, amberEnd) - greenEnd), 5.0f, kAmber);
            if (level > amberEnd) box(x0 + w * amberEnd, by, w * (level - amberEnd), 5.0f, kRed);
        }
        if (hold[c] > kMinDb) box(x0 + w * dbToPos(hold[c]) - 1.0f, by, 2.0f, 5.0f, kText);
    }
}

// --- the frame -----------------------------------------------------------------------

void RackWidget::draw() {
    if (!editingText()) renamingId.clear();   // the rename ended (Enter, Escape, or a click)
    box(0, 0, width(), height(), kBg);
    if (perform) {
        drawPerform();
        drawEdgeFlash();
        return;
    }

    const RackViewModel& view = controller.view();
    scrollY = std::clamp(scrollY, 0.0f, maxScroll());

    scissor(0, topH(), width(), rowsHeight());
    for (std::size_t i = 0; i < view.rows.size(); ++i) {
        const float y = rowY(i);
        if (y + kRowH < topH() || y > topH() + rowsHeight()) continue;
        drawRow(view.rows[i], i);
    }
    drawAddArea(view.rows.empty() ? topH() : rowY(view.rows.size() - 1) + kRowH, topH() + rowsHeight());
    resetScissor();

    // Drawn after the rows, so their regions cover rows scrolled under them.
    if (view.rig.loaded) drawRig();
    drawDock();
    beginShift(toolbarY());   // the toolbar draws itself at the top
    drawToolbar();
    endShift(toolbarY());
    if (view.setlist.open) drawSetlistRow();
    drawStatus();
    drawEdgeFlash();
}

// The space below the rows: a large + in its middle, and a right-click
// anywhere in it (or a click on the +) lists the instruments to add
// (docs/look.md). Too short to hold the +, it only takes the right-click.
void RackWidget::drawAddArea(float top, float bottom) {
    const float h = bottom - top;
    if (h < 8.0f) return;
    const bool  empty = controller.view().rows.empty();
    const float cx = width() / 2, cy = top + h / 2 - (empty ? 14.0f : 0.0f), r = 30.0f;
    const bool  plus = h >= r * 2 + 16.0f;
    if (plus) {
        beginPath();
        circle(cx, cy, r);
        strokeColor(kSlate.r, kSlate.g, kSlate.b, 64);
        strokeWidth(1.5f);
        stroke();
        beginPath();
        moveTo(cx - r * 0.5f, cy);
        lineTo(cx + r * 0.5f, cy);
        moveTo(cx, cy - r * 0.5f);
        lineTo(cx, cy + r * 0.5f);
        strokeColor(kSlate.r, kSlate.g, kSlate.b, 140);
        strokeWidth(4.0f);
        lineCap(ROUND);
        stroke();
        lineCap(BUTT);
        if (empty)
            label(cx, cy + r + 22.0f, "This rack has no plugins yet. Add an instrument here, or with + Add plugin.",
                  16.0f, kDim, ALIGN_CENTER | ALIGN_MIDDLE);
    }
    region(
        0, top, width(), h,
        [this, cx, cy, r, plus](const Press& p) {
            const bool onPlus = plus && std::hypot(p.x - cx, p.y - cy) <= r;
            if (p.button == dgl::kMouseButtonRight || onPlus) openAddMenu(p.x, p.y, true);
        },
        {}, true);
}

// --- the Perform view (docs/perform.md, decisions 10 to 15) --------------------------------

void RackWidget::setPerforming(bool on) {
    if (on == perform) return;
    perform = on;
    closeMenu();
    dismissOverlays();
    repaint();
}

bool RackWidget::animating() const {
    const TransportModel& t = controller.view().transport;
    return (t.running || t.countIn > 0) && (perform || t.flash);
}

// The song large, with Previous and Next as big buttons; the beat as one box
// a pulse, or the count-in's countdown; bar · beat, the tempo; the transport;
// the current looper; the status bar. Nothing that edits the rack.
void RackWidget::drawPerform() {
    const RackViewModel&  view = controller.view();
    const TransportModel& t    = view.transport;
    const SetlistModel&   set  = view.setlist;
    const BeatNow b = controller.heardBeat(nowNanoseconds() + static_cast<Nanoseconds>(kDisplayLagSeconds * 1e9));
    const float   w = width(), cx = w / 2;
    region(0, 0, w, height(), nullptr);   // nothing under it takes a click

    // Back to the rack (Tab).
    button(w - kPad - 110.0f, 10.0f, 110.0f, 30.0f, "Edit (Tab)", false, true, kAccent);
    region(w - kPad - 110.0f, 10.0f, 110.0f, 30.0f, [this](const Press&) { setPerforming(false); });

    // The song, and where Next goes.
    float y = 54.0f;
    if (set.open && set.current >= 0 && set.current < static_cast<int>(set.songs.size())) {
        const SongModel& song = set.songs[static_cast<std::size_t>(set.current)];
        label(cx, y + 12.0f, std::to_string(set.current + 1) + " / " + std::to_string(set.songs.size()), 20.0f, kDim,
              ALIGN_CENTER | ALIGN_MIDDLE);
        label(cx, y + 54.0f, song.name, 46.0f, song.problems.empty() ? kText : kAmber, ALIGN_CENTER | ALIGN_MIDDLE);
        if (set.next >= 0) {
            const SongModel& next = set.songs[static_cast<std::size_t>(set.next)];
            label(cx, y + 100.0f, "next: " + next.name, 22.0f, next.problems.empty() ? kDim : kAmber,
                  ALIGN_CENTER | ALIGN_MIDDLE);
        }
    } else {
        label(cx, y + 54.0f, view.rackName.empty() ? std::string("Untitled rack") : view.rackName, 46.0f, kText,
              ALIGN_CENTER | ALIGN_MIDDLE);
    }
    if (set.open) {   // big, touch-sized ◀ ▶
        const float bw = 110.0f, bh = 110.0f;
        auto arrow = [&](float x, bool left, bool enabled) {
            box(x, y, bw, bh, enabled ? kPanel : kBarBg, 10.0f);
            beginPath();
            const float mx = x + bw / 2, my = y + bh / 2, s = 26.0f;
            if (left) {
                moveTo(mx + s / 2, my - s);
                lineTo(mx - s, my);
                lineTo(mx + s / 2, my + s);
            } else {
                moveTo(mx - s / 2, my - s);
                lineTo(mx + s, my);
                lineTo(mx - s / 2, my + s);
            }
            closePath();
            fill(enabled ? kText : kTrack);
            NanoVG::fill();
        };
        arrow(kPad, true, set.previous >= 0);
        arrow(w - kPad - bw, false, set.next >= 0);
        if (set.previous >= 0)
            region(kPad, y, bw, bh, [this](const Press&) { switchSong([this] { controller.previousSong(); }); });
        if (set.next >= 0)
            region(w - kPad - bw, y, bw, bh, [this](const Press&) { switchSong([this] { controller.nextSong(); }); });
    }

    // The beat: a box a pulse, the one sounding lit (the downbeat amber); or
    // the count-in's countdown, very large, in amber.
    // A taller window gives the beat the room: it's what's read from afar.
    y = 190.0f;
    const float extra = std::max(0.0f, height() - kStatusH - 600.0f);
    const float boxH  = std::min(130.0f + extra * 0.7f, 320.0f);
    if (b.state == BeatNow::State::CountingIn) {
        label(cx, y + boxH / 2, std::to_string(b.countIn), std::min(150.0f + extra * 0.6f, 300.0f), kAmber,
              ALIGN_CENTER | ALIGN_MIDDLE);
    } else {
        const int   n    = std::clamp(b.pulsesInBar, 1, 12);
        const float gap  = 14.0f, room = w - 2 * kPad - 240.0f;
        const float boxW = std::min(150.0f, (room - gap * static_cast<float>(n - 1)) / static_cast<float>(n));
        const float x0   = cx - (boxW * static_cast<float>(n) + gap * static_cast<float>(n - 1)) / 2;
        for (int i = 0; i < n; ++i) {
            const float x   = x0 + static_cast<float>(i) * (boxW + gap);
            const bool  lit = b.state == BeatNow::State::Running && i == b.pulse && b.sincePulse >= 0.0 &&
                             b.sincePulse < kPulseLitSeconds * 2.5;
            box(x, y, boxW, boxH, !lit ? kTrack : i == 0 ? kAmber : kGreen, 10.0f);
            if (i == 0 && !lit) outline(x, y, boxW, boxH, kAmber, 10.0f);   // where the bar starts
        }
    }

    // Bar · beat, large; the tempo and the time signature beside.
    y += boxH + 26.0f;
    char text[48];
    if (b.state == BeatNow::State::Running) std::snprintf(text, sizeof text, "%d \xC2\xB7 %d", b.bar, b.beat);
    else std::snprintf(text, sizeof text, "%s", b.state == BeatNow::State::CountingIn ? "count-in" : "stopped");
    label(cx, y + 30.0f, text, b.state == BeatNow::State::Running ? 56.0f : 30.0f,
          b.state == BeatNow::State::Running ? kText : kDim, ALIGN_CENTER | ALIGN_MIDDLE);
    std::snprintf(text, sizeof text, "%.1f BPM   %d/%d", t.tempoBpm, t.numerator, t.denominator);
    label(cx, y + 76.0f, text, 22.0f, kDim, ALIGN_CENTER | ALIGN_MIDDLE);

    // The transport, large: stopped, counting in and running each its own colour.
    y += 108.0f;
    const float tw = 180.0f, th = 70.0f, tx = cx - tw / 2;
    const UiColor face = b.state == BeatNow::State::Running ? kGreen : b.state == BeatNow::State::CountingIn ? kAmber : kPanel;
    box(tx, y, tw, th, face, 10.0f);
    beginPath();
    if (b.state == BeatNow::State::Stopped) {
        moveTo(cx - 16.0f, y + 16.0f);
        lineTo(cx + 22.0f, y + th / 2);
        lineTo(cx - 16.0f, y + th - 16.0f);
        closePath();
    } else {
        rect(cx - 18.0f, y + 17.0f, 36.0f, 36.0f);
    }
    fill(b.state == BeatNow::State::Stopped ? kText : kBarBg);
    NanoVG::fill();
    region(tx, y, tw, th, [this](const Press&) { controller.toggleTransport(); });

    // Panic (docs/panic.md), large, to the transport's right: red on the panel,
    // lit red for a moment after one.
    const float px = tx + tw + 30.0f, pw = 150.0f;
    box(px, y, pw, th, t.panicLit ? kRed : kPanel, 10.0f);
    label(px + pw / 2, y + th / 2, "Panic", 26.0f, t.panicLit ? kBarBg : kRed, ALIGN_CENTER | ALIGN_MIDDLE);
    region(px, y, pw, th, [this](const Press&) { controller.panic(); });

    // The current looper: its state and its place in the loop, one wide bar.
    y += th + 24.0f;
    for (const LooperRowModel& l : view.loopers) {
        if (!l.current) continue;
        static constexpr const char* kStates[] = {"empty", "armed", "recording", "playing", "overdubbing", "stopped"};
        const std::string state = kStates[std::clamp(static_cast<int>(l.state), 0, 5)];
        const float       lw = std::min(w - 2 * kPad, 700.0f), lx = cx - lw / 2;
        label(lx, y + 10.0f, l.name + ": " + state, 20.0f,
              l.state == LooperState::Recording || l.state == LooperState::Overdubbing ? kRed : kText);
        box(lx, y + 26.0f, lw, 16.0f, kTrack, 4.0f);
        if (l.lengthBeats > 0.0)
            box(lx, y + 26.0f, lw * static_cast<float>(std::clamp(l.position / l.lengthBeats, 0.0, 1.0)), 16.0f,
                l.state == LooperState::Playing || l.state == LooperState::Overdubbing ? kGreen : kAccent, 4.0f);
        break;
    }

    drawStatus();
}

// The window's edge, on each pulse (docs/perform.md, decision 13): the song's
// setting, and always during a count-in; brighter on the downbeat, fading.
void RackWidget::drawEdgeFlash() {
    const TransportModel& t = controller.view().transport;
    const BeatNow b = controller.heardBeat(nowNanoseconds() + static_cast<Nanoseconds>(kDisplayLagSeconds * 1e9));
    if (b.state == BeatNow::State::Stopped || (!t.flash && b.state != BeatNow::State::CountingIn)) return;
    if (b.sincePulse < 0.0 || b.sincePulse >= kPulseLitSeconds) return;
    const float fade = 1.0f - static_cast<float>(b.sincePulse / kPulseLitSeconds);
    globalAlpha(fade * (b.downbeat ? 1.0f : 0.6f));
    const UiColor c = b.downbeat || b.state == BeatNow::State::CountingIn ? kAmber : kText;
    box(0, 0, width(), kEdgeFlashW, c);
    box(0, height() - kEdgeFlashW, width(), kEdgeFlashW, c);
    box(0, 0, kEdgeFlashW, height(), c);
    box(width() - kEdgeFlashW, 0, kEdgeFlashW, height(), c);
    globalAlpha(1.0f);
}

// --- the setlist row (docs/setlists.md, "The setlist row") ----------------------------------

// The brand, ◀ 3/12 Song name ▾ ▶, then where Next goes; the setlist's name,
// its MIDI control and Help at the right. The top row has the brand and Help:
// this one while a setlist is open, else the toolbar (docs/look.md).
void RackWidget::drawSetlistRow() {
    const SetlistModel& set = controller.view().setlist;
    box(0, 0, width(), kSetlistH, kPanel);
    box(0, kSetlistH - 1.0f, width(), 1.0f, kTrack);
    region(0, 0, width(), kSetlistH, nullptr);

    const float y = 6.0f, h = 28.0f, arrowW = 44.0f;
    // Skip shapes (|◀ and ▶|), so they can't be taken for the transport's Start.
    auto arrow = [&](float x, bool left, bool enabled) {
        if (enabled) buttonFace(x, y, arrowW, h, false, kAccent);
        else box(x, y, arrowW, h, kBarBg, 3.0f);
        const float   cx = x + arrowW / 2 + (left ? 2.0f : -2.0f), cy = y + h / 2;
        const UiColor c  = enabled ? kText : kTrack;
        beginPath();
        moveTo(cx + (left ? 5.0f : -5.0f), cy - 7.0f);
        lineTo(cx + (left ? -5.0f : 5.0f), cy);
        lineTo(cx + (left ? 5.0f : -5.0f), cy + 7.0f);
        closePath();
        fill(c);
        NanoVG::fill();
        box(left ? cx - 8.0f : cx + 6.0f, cy - 7.0f, 2.5f, 14.0f, c);
    };

    // The brand (docs/look.md), then a faint divider.
    float x = kPad + brand(kPad, kSetlistH / 2, 26.0f) + 12.0f;
    box(x - 7.0f, 8.0f, 1.0f, kSetlistH - 16.0f, kLine);

    // Previous.
    arrow(x, true, set.previous >= 0);
    if (set.previous >= 0)
        region(x, y, arrowW, h, [this](const Press&) { switchSong([this] { controller.previousSong(); }); });
    x += arrowW + 10.0f;

    // Where we are, and the song: a click opens the song list.
    const int         count = static_cast<int>(set.songs.size());
    const std::string where = set.current >= 0 ? std::to_string(set.current + 1) + "/" + std::to_string(count)
                                               : "-/" + std::to_string(count);
    label(x, kSetlistH / 2, where, 13.0f, kDim);
    const float nameX = x + std::max(44.0f, labelWidth(where, 13.0f) + 10.0f);
    songNameX         = nameX;
    std::string song;
    UiColor     songColor = kText;
    if (set.songs.empty()) {
        song      = "No songs yet";
        songColor = kDim;
    } else if (set.current >= 0) {
        song = set.songs[static_cast<std::size_t>(set.current)].name;
    } else {
        song      = "Not a song in this set: " + controller.view().rackName;
        songColor = kAmber;
    }
    const float nameW = std::min(labelWidth(song, 16.0f), std::max(80.0f, width() * 0.3f));
    dropdown(nameX - 8.0f, y, nameW + 38.0f, h, song, songColor, 16.0f);
    region(nameX - 8.0f, y, nameW + 38.0f, h, [this, nameX](const Press&) { openSongMenu(nameX, kSetlistH); });
    x = nameX + nameW + 40.0f;

    // Next, and where it goes.
    arrow(x, false, set.next >= 0);
    if (set.next >= 0) region(x, y, arrowW, h, [this](const Press&) { switchSong([this] { controller.nextSong(); }); });
    x += arrowW + 12.0f;
    // A switch waiting for its rack (being prepared: the status bar counts),
    // else where Next goes, with a dot lit once its rack is prepared.
    std::string next = count > 0 ? "end of the set" : "";
    if (set.waiting >= 0) {
        next = "going to: " + set.songs[static_cast<std::size_t>(set.waiting)].name;
    } else if (set.next >= 0) {
        const SongModel& to = set.songs[static_cast<std::size_t>(set.next)];
        beginPath();
        circle(x + 4.0f, kSetlistH / 2, 4.0f);
        fill(to.prepared ? kGreen : kTrack);
        NanoVG::fill();
        x += 14.0f;
        next = "next: " + to.name;
    }
    const std::string name = set.name;
    // Help, a "?" at the right end: the help page in its own window (openHelp).
    const float helpX = width() - kPad - 28.0f;
    button(helpX, y, 28.0f, h, "?", false, true, kAccent);
    region(helpX, y, 28.0f, h, [this](const Press&) { openHelp(); });
    // The setlist's MIDI control (section 4) left of Help, after its name:
    // lit when it has triggers, blinking amber while learning.
    const float midiX     = helpX - 8.0f - kMidiW;
    const bool  blinkOn   = std::fmod(ui::nowSeconds(), 0.5) < 0.25;
    midiButton(midiX, y, kMidiW, h, set.learning ? blinkOn : !set.triggers.empty(), set.learning ? kAmber : kAccent);
    region(midiX, y, kMidiW, h, [this, midiX](const Press&) { openSetlistMidiMenu(midiX, kSetlistH); });
    const float       nameRight = midiX - 10.0f;
    const float       setW      = labelWidth(name, 13.0f);
    save();
    scissor(x, 0, std::max(0.0f, nameRight - setW - 16.0f - x), kSetlistH);
    const bool nextProblems = set.next >= 0 && !set.songs[static_cast<std::size_t>(set.next)].problems.empty();
    label(x, kSetlistH / 2, next, 13.0f, set.waiting >= 0 || nextProblems ? kAmber : kDim);
    restore();
    label(nameRight, kSetlistH / 2, name, 13.0f, kDim, ALIGN_RIGHT | ALIGN_MIDDLE);
}

// The setlist's triggers: learn Next, Previous or Program Change, or remove one.
void RackWidget::openSetlistMidiMenu(float x, float y) {
    const SetlistModel& set = controller.view().setlist;
    Menu                m;
    m.w     = 380.0f;
    m.x     = std::max(0.0f, x + kMidiW - m.w);   // under the button, kept on screen
    m.y     = y;
    m.title = set.learning ? (set.learningAction == SetlistTrigger::Action::Song ? "Send a Program Change..."
                                                                                  : "Press a pad, key or pedal...")
                           : "Setlist: MIDI control (wins over a rack's)";
    if (set.learning) m.items.push_back(MenuItem{"Stop learning", [this] { controller.cancelLearn(); }});
    for (const auto& [action, text] : {std::pair{SetlistTrigger::Action::Next, "Learn Move to Next Song"},
                                      {SetlistTrigger::Action::Previous, "Learn Move to Previous Song"},
                                      {SetlistTrigger::Action::Song, "Learn Go to Song by Program Change (n: song n)"}})
        m.items.push_back(MenuItem{text, [this, a = action] { controller.learnSetlistTrigger(a); },
                                   set.learning && set.learningAction == action});
    for (std::size_t i = 0; i < set.triggers.size(); ++i)
        m.items.push_back(MenuItem{"Remove " + set.triggers[i], [this, i] { controller.removeSetlistTrigger(i); },
                                   false, true});
    openMenu(std::move(m));
}

// Every song: its number and name, the playing one ticked, a missing rack
// greyed out (it can't be played until it's back).
void RackWidget::openSongMenu(float x, float y) {
    const SetlistModel& set = controller.view().setlist;
    Menu                m;
    m.x     = x;
    m.y     = y;
    m.w     = 360.0f;
    m.title = set.name + (set.checking ? "   (checking...)" : "");
    for (std::size_t i = 0; i < set.songs.size(); ++i) {
        const SongModel&  s    = set.songs[i];
        const std::string text = std::to_string(i + 1) + "   " + s.name + (s.missing ? "   (rack missing)" : "") +
                                 (s.unsaved ? "   (unsaved)" : "");
        MenuItem item{text,
                      s.missing ? std::function<void()>{[this, i, x, y] { openMissingSongMenu(i, x, y); }}
                                : std::function<void()>{[this, i] { switchSong([this, i] { controller.goToSong(i); }); }},
                      static_cast<int>(i) == set.current};
        item.warn = !s.problems.empty();
        m.items.push_back(std::move(item));
        // What Check setlist found, under the song, in amber.
        for (const std::string& problem : s.problems) {
            MenuItem line{"      " + problem, {}};
            line.warn = true;
            m.w       = std::max(m.w, std::min(760.0f, 7.5f * static_cast<float>(line.label.size()) + 40.0f));   // about 7.5 px a character
            m.items.push_back(std::move(line));
        }
    }
    if (set.songs.empty()) m.items.push_back(MenuItem{"No songs yet", {}});

    // The current song's own edits (adding songs is File > New / Add a rack).
    const int current = set.current;
    if (current >= 0) {
        const auto        i    = static_cast<std::size_t>(current);
        const std::string name = set.songs[i].name;
        m.items.push_back(MenuItem{"This song (" + name + "):", {}});
        m.items.push_back(MenuItem{"   New song (a copy of this one)",
                                   [this] { switchSong([this] { controller.newSong(); }); }});
        m.items.push_back(MenuItem{"   Add this rack again", [this] { controller.addThisRackAgain(); }});
        m.items.push_back(MenuItem{"   Move up", current > 0 ? std::function<void()>{[this, i] { controller.moveSong(i, -1); }}
                                                             : std::function<void()>{}});
        m.items.push_back(MenuItem{"   Move down", i + 1 < set.songs.size()
                                                       ? std::function<void()>{[this, i] { controller.moveSong(i, 1); }}
                                                       : std::function<void()>{}});
        m.items.push_back(MenuItem{"   Rename in setlist...", [this, i, name] {
                                       editText(songNameX - 6.0f, 6.0f, 320.0f, 28.0f, name, RackController::kMaxNameBytes,
                                                [this, i](const std::string& text) { controller.renameSong(i, text); });
                                   }});
        m.items.push_back(MenuItem{"   Remove from the set...",
                                   set.songs.size() > 1 ? std::function<void()>{[this, i, x, y] { confirmRemoveSong(i, x, y); }}
                                                        : std::function<void()>{},
                                   false, true});
    }
    openMenu(std::move(m));
}

void RackWidget::openMissingSongMenu(std::size_t index, float x, float y) {
    const SetlistModel& set = controller.view().setlist;
    if (index >= set.songs.size()) return;
    Menu m;
    m.x     = x;
    m.y     = y;
    m.w     = 360.0f;
    m.title = set.songs[index].name + ": its rack is missing";
    m.items.push_back(MenuItem{"Remove from the set...", [this, index, x, y] { confirmRemoveSong(index, x, y); }, false,
                               true});
    m.items.push_back(MenuItem{"Cancel", [] {}});
    openMenu(std::move(m));
}

void RackWidget::confirmRemoveSong(std::size_t index, float x, float y) {
    const SetlistModel& set = controller.view().setlist;
    if (index >= set.songs.size()) return;
    Menu m;
    m.x     = x;
    m.y     = y;
    m.w     = 360.0f;
    m.title = "Remove " + set.songs[index].name + " from the set?";
    m.items.push_back(MenuItem{"Remove it (its rack goes when the set is saved)", [this, index] { controller.removeSong(index); },
                               false, true});
    m.items.push_back(MenuItem{"Cancel", [] {}});
    openMenu(std::move(m));
}

void RackWidget::switchSong(std::function<void()> go) {
    closeMenu();
    go();
}

void RackWidget::replaceSetThen(std::function<void()> go) {
    closeMenu();
    if (!controller.unsavedChanges()) {
        go();
        return;
    }
    keepChangesThen(std::move(go), false);
}

void RackWidget::drawToolbar() {
    const RackViewModel& view = controller.view();
    box(0, 0, width(), kToolbarH, kBarBg);
    region(0, 0, width(), kToolbarH, nullptr);

    // The brand (docs/look.md), then a faint divider and the rack's name. With
    // a setlist open, the brand and Help are in its row, the top one.
    const bool  top   = !view.setlist.open;
    const float nameX = top ? kPad + brand(kPad, kToolbarH / 2, 26.0f) + 12.0f : kPad;
    if (top) box(nameX - 7.0f, 10.0f, 1.0f, kToolbarH - 20.0f, kLine);
    const std::string name = view.rackName.empty() ? "Untitled rack" : view.rackName;
    save();
    scissor(nameX, 0, kTransportX - kPad - nameX, kToolbarH);
    label(nameX, kToolbarH / 2 - (view.modified ? 6.0f : 0.0f), name, 16.0f, kText);
    // Ctrl-S (Cmd-S) saves all of it: the set, this rack, the others kept unsaved, the rig.
    const std::size_t songs = view.otherUnsaved + (view.modified ? 1 : 0);
    const std::string unsaved = view.otherUnsaved != 0 ? std::to_string(songs) + (songs == 1 ? " song unsaved" : " songs unsaved")
                                : view.modified         ? "unsaved changes"
                                : view.rig.modified     ? "unsaved rig changes"
                                : view.setlist.edited   ? "unsaved set changes"
                                                        : "";
    if (!unsaved.empty()) label(nameX, kToolbarH / 2 + 11.0f, unsaved, 11.0f, kAmber);
    restore();
    drawTransport(kTransportX);

    // Help, a "?" at the right end: the help page in its own window (openHelp).
    const float helpX = top ? width() - kPad - 28.0f : width() - kPad + 8.0f;
    if (top) {
        button(helpX, 8.0f, 28.0f, 28.0f, "?", false, true, kAccent);
        region(helpX, 8.0f, 28.0f, 28.0f, [this](const Press&) { openHelp(); });
    }

    // Sized to their labels, with 8 px gaps, so the transport keeps its room
    // at the default width (1100).
    const float fileX = helpX - 8.0f - 58.0f;
    button(fileX, 8.0f, 58.0f, 28.0f, "File", false, true, kAccent);
    region(fileX, 8.0f, 58.0f, 28.0f, [this, fileX](const Press&) { openFileMenu(fileX - 190.0f, topH()); });

    const float addX = fileX - 8.0f - 104.0f;
    button(addX, 8.0f, 104.0f, 28.0f, "+ Add plugin", false, true, kAccent);
    region(addX, 8.0f, 104.0f, 28.0f, [this, addX](const Press&) { openAddMenu(addX, topH()); });

    // The Perform view (Tab).
    const float performX = addX - 8.0f - 84.0f;
    button(performX, 8.0f, 84.0f, 28.0f, "Perform", false, true, kAccent);
    region(performX, 8.0f, 84.0f, 28.0f, [this](const Press&) { setPerforming(true); });
}

// Tempo (drag up/down, Shift for fine; wheel; double-click for 120), Tap, time
// signature (a menu), and a light per beat of the bar.
void RackWidget::drawTransport(float x) {
    const TransportModel& t = controller.view().transport;
    char                  text[32];
    // Counting in (docs/perform.md): the countdown, in amber, where the tempo is.
    if (t.countIn > 0) std::snprintf(text, sizeof text, "Count-in %d", t.countIn);
    else std::snprintf(text, sizeof text, "%.1f BPM", t.tempoBpm);
    valueBox(x, 8.0f, 104.0f, 28.0f, text, t.countIn > 0 ? kAmber : kText, 14.0f);
    region(
        x, 8.0f, 104.0f, 28.0f,
        [this](const Press& p) {
            if (tempoClicked && p.time - lastTempoTime < 400) {
                controller.setTempo(120.0);
                tempoClicked = false;
                return;
            }
            tempoClicked  = true;
            lastTempoTime = p.time;
            drag = [this, start = controller.view().transport.tempoBpm, startY = p.y](float, float y,
                                                                                        std::uint32_t mod) {
                const double perPixel = (mod & dgl::kModifierShift) != 0 ? 0.05 : 0.5;
                controller.setTempo(start + (startY - y) * perPixel);   // up is faster
            };
        },
        [this](float notches) { controller.setTempo(controller.view().transport.tempoBpm + notches); });

    button(x + 110.0f, 8.0f, 48.0f, 28.0f, "Tap", false, true, kAccent);
    region(x + 110.0f, 8.0f, 48.0f, 28.0f, [this](const Press& p) { controller.tapTempo(p.time / 1000.0); });

    // Start/Stop: a triangle or a square, green while running (Space too).
    const float playX = x + 164.0f;
    buttonFace(playX, 8.0f, 34.0f, 28.0f, t.running, kGreen);
    beginPath();
    if (t.running) {
        rect(playX + 11.0f, 16.0f, 12.0f, 12.0f);
    } else {
        moveTo(playX + 12.0f, 15.0f);
        lineTo(playX + 24.0f, 22.0f);
        lineTo(playX + 12.0f, 29.0f);
        closePath();
    }
    fill(t.running ? kBarBg : kText);
    NanoVG::fill();
    region(playX, 8.0f, 34.0f, 28.0f, [this](const Press&) { controller.toggleTransport(); });

    // Panic (docs/panic.md): red text on the panel, lit red for a moment after one.
    const float panicX = playX + 40.0f;
    buttonFace(panicX, 8.0f, kPanicW, 28.0f, t.panicLit, kRed);
    label(panicX + kPanicW / 2, kToolbarH / 2, "Panic", 13.0f, t.panicLit ? kBarBg : kRed, ALIGN_CENTER | ALIGN_MIDDLE);
    region(panicX, 8.0f, kPanicW, 28.0f, [this](const Press&) { controller.panic(); });

    // The MIDI control (the transport's, and Panic's): lit when there's any,
    // amber if start on first note's input or Panic's isn't connected,
    // blinking amber while learning.
    const float midiX    = panicX + kPanicW + 6.0f;
    const bool  blinkOn  = std::fmod(ui::nowSeconds(), 0.5) < 0.25;
    const bool  mapped   = !t.triggers.empty() || !t.startOnNote.empty() || !t.panicControl.empty();
    const bool  learning = t.learning || t.panicLearning;
    midiButton(midiX, 8.0f, kMidiW, 28.0f, learning ? blinkOn : mapped,
               learning || !t.startOnNoteConnected || !t.panicConnected ? kAmber : kAccent);
    region(midiX, 8.0f, kMidiW, 28.0f, [this, midiX](const Press&) { openTransportMenu(midiX, topH()); });

    const float sigX = midiX + kMidiW + 6.0f;
    std::snprintf(text, sizeof text, "%d/%d", t.numerator, t.denominator);
    dropdown(sigX, 8.0f, 52.0f, 28.0f, text, kText);
    region(sigX, 8.0f, 52.0f, 28.0f, [this, sigX](const Press&) {
        Menu m;
        m.x     = sigX;
        m.y     = topH();
        m.w     = 140.0f;
        m.title = "Time signature";
        const TransportModel& now = controller.view().transport;
        for (const auto& [n, d] : {std::pair{2, 4}, {3, 4}, {4, 4}, {5, 4}, {6, 8}, {7, 8}, {9, 8}, {12, 8}})
            m.items.push_back(MenuItem{std::to_string(n) + "/" + std::to_string(d),
                                       [this, n, d] { controller.setTimeSignature(n, d); },
                                       now.numerator == n && now.denominator == d, false});
        openMenu(std::move(m));
    });

    const int   beats   = std::clamp(t.beatsInBar, 1, 12);
    const float spacing = beats > 8 ? 12.0f : 15.0f;
    for (int b = 0; b < beats; ++b) {
        const bool lit = t.onBeat && b == t.beatInBar;
        beginPath();
        circle(sigX + 68.0f + static_cast<float>(b) * spacing, kToolbarH / 2, 5.0f);
        fill(!lit ? kTrack : b == 0 || t.countIn > 0 ? kAmber : kGreen);   // the downbeat stands out; the count-in's all amber
        NanoVG::fill();
    }

    // "⋮" after the lights: what they and the click count, and the click. Its
    // dots are blue while the click plays, amber if it's on but its output
    // isn't there.
    const float dotsX = sigX + 60.0f, moreX = sigX + 62.0f + static_cast<float>(beats) * spacing;
    for (int i = -1; i <= 1; ++i) {
        beginPath();
        circle(moreX + 6.0f, kToolbarH / 2 + static_cast<float>(i) * 6.0f, 2.0f);
        fill(!t.click ? kText : t.clickConnected ? kAccent : kAmber);
        NanoVG::fill();
    }
    region(dotsX, 8.0f, moreX + 14.0f - dotsX, 28.0f, [this, moreX](const Press&) { openMetronomeMenu(moreX, topH()); });
}

// The ⋮ menu: what the lights count and the edge flash here; the count-in, the
// click and MIDI clock each a submenu, so the whole fits a short window.
void RackWidget::openMetronomeMenu(float x, float y) {
    controller.refreshPlaybackDevices();   // devices come and go
    const TransportModel& t = controller.view().transport;
    Menu                  m;
    m.x     = x;
    m.y     = y;
    m.w     = 420.0f;
    m.title = "Beat lights, click and MIDI clock";
    m.items.push_back(MenuItem{"Count the beats (6/8: 2, 7/8: 7)", [this] { controller.setMetronomeCount(false); },
                               !t.everyNote});
    m.items.push_back(MenuItem{"Count every note (6/8: 6)", [this] { controller.setMetronomeCount(true); }, t.everyNote});
    // The edge flash (docs/perform.md): this song's.
    m.items.push_back(MenuItem{"Flash the window's edge on each beat", [this, on = t.flash] { controller.setFlash(!on); },
                               t.flash});

    // The count-in (docs/perform.md): this song's, before bar 1 at a start.
    const std::string countIn = t.countInBars == 0.0   ? "off"
                                : t.countInBars == 0.5 ? "half a bar"
                                : t.countInBars == 1.0 ? "1 bar"
                                                       : "2 bars";
    m.items.push_back(MenuItem{"Count-in: " + countIn + "  \xE2\x96\xB8", [this, x, y] { openCountInMenu(x, y); }});

    std::string click = "off";
    if (t.click) {
        click = std::to_string(static_cast<int>(std::lround(t.clickLevelDb))) + " dB";
        if (!t.clickOutput.empty()) click += " to " + t.clickOutput;
    }
    MenuItem clickItem{"Click: " + click + "  \xE2\x96\xB8", [this, x, y] { openClickMenu(x, y); }};
    clickItem.warn = t.click && (t.clickOutput.empty() || t.clickJoinFailed || !t.clickConnected);
    m.items.push_back(clickItem);
    if (const std::string why = clickSilence(t); !why.empty()) m.items.push_back(MenuItem{"   " + why, {}});
    m.items.push_back(MenuItem{"Test the click (one blip now)",
                               t.clickOutput.empty() ? std::function<void()>{} : [this] { controller.testClick(); }});

    std::string clock;
    if (!t.clockOutput.empty()) clock = "to " + t.clockOutput;
    if (t.clockPublished) clock += std::string(clock.empty() ? "" : ", ") + "for other apps";
    if (clock.empty()) clock = "off";
    else if (t.clockWhileStopped) clock += ", while stopped";
    m.items.push_back(MenuItem{"MIDI clock: " + clock + "  \xE2\x96\xB8", [this, x, y] { openClockMenu(x, y); }});
    openMenu(std::move(m));
}

// Why the click is silent, or "" when it isn't (or is off).
std::string RackWidget::clickSilence(const TransportModel& t) {
    if (!t.click) return "";
    if (t.clickOutput.empty()) return "Silent: choose an output (Click \xE2\x96\xB8)";
    if (t.clickJoinFailed) return "Silent: can't join its output to the main output's";
    if (!t.clickConnected) return "Silent: its output isn't connected";
    if (!t.running) return "Sounds while the transport runs (Space)";
    return "";
}

void RackWidget::openCountInMenu(float x, float y) {
    const TransportModel& t = controller.view().transport;
    Menu                  m;
    m.x     = x;
    m.y     = y;
    m.w     = 420.0f;
    m.title = "Count-in (this song)";
    m.items.push_back(MenuItem{"\xE2\x97\x82 Back", [this, x, y] { openMetronomeMenu(x, y); }});
    for (const auto& [bars, text] : {std::pair{0.0, "No count-in"}, {0.5, "Count-in: half a bar"}, {1.0, "Count-in: 1 bar"},
                                    {2.0, "Count-in: 2 bars"}})
        m.items.push_back(MenuItem{text, [this, b = bars] { controller.setCountIn(b); }, t.countInBars == bars});
    openMenu(std::move(m));
}

// The click: on, level, and its output device.
void RackWidget::openClickMenu(float x, float y) {
    controller.refreshPlaybackDevices();
    const TransportModel& t = controller.view().transport;
    Menu                  m;
    m.x     = x;
    m.y     = y;
    m.w     = 420.0f;
    m.title = "Click";
    m.items.push_back(MenuItem{"\xE2\x97\x82 Back", [this, x, y] { openMetronomeMenu(x, y); }});
    // One choice: no click, or a click at a level (choosing a level turns it on).
    m.items.push_back(MenuItem{"No click", [this] { controller.setClick(false); }, !t.click});
    for (const float db : {-24.0f, -18.0f, -12.0f, -6.0f, 0.0f})
        m.items.push_back(MenuItem{"Click at " + std::to_string(static_cast<int>(db)) + " dB",
                                   [this, db] { controller.setClickLevel(db); },
                                   t.click && std::fabs(t.clickLevelDb - db) < 0.5f});
    // Why it's silent, where it's plain to see.
    if (const std::string why = clickSilence(t); !why.empty())
        m.items.push_back(MenuItem{"   " + (t.clickOutput.empty() ? std::string("Silent: choose an output below") : why), {}});
    m.items.push_back(MenuItem{"Test the click (one blip now)",
                               t.clickOutput.empty() ? std::function<void()>{} : [this] { controller.testClick(); }});
    bool listed = false;
    for (const std::string& device : t.playbackDevices) {
        listed = listed || device == t.clickOutput;
        const std::string note = device == t.mainDevice ? "  (also the mains)" : "";
        m.items.push_back(MenuItem{"Click output: " + device + note,
                                   [this, device] { controller.setClickOutput(device); }, device == t.clickOutput});
    }
    if (!t.clickOutput.empty() && !listed)
        m.items.push_back(MenuItem{"Click output: " + t.clickOutput + " (not connected)", {}, true});
    if (t.playbackDevices.empty()) m.items.push_back(MenuItem{"No playback devices found", {}});
    openMenu(std::move(m));
}

// MIDI clock out (docs/sequences.md, section 8): the rig's, as the click's output is.
void RackWidget::openClockMenu(float x, float y) {
    const TransportModel& t = controller.view().transport;
    Menu                  m;
    m.x     = x;
    m.y     = y;
    m.w     = 420.0f;
    m.title = "MIDI clock (the rig's, in every song)";
    m.items.push_back(MenuItem{"\xE2\x97\x82 Back", [this, x, y] { openMetronomeMenu(x, y); }});
    m.items.push_back(MenuItem{"No MIDI clock to a device", [this] { controller.setClockOutput(""); },
                               t.clockOutput.empty()});
    bool clockListed = false;
    for (const std::string& destination : t.clockDestinations) {
        clockListed = clockListed || destination == t.clockOutput;
        m.items.push_back(MenuItem{"MIDI clock to: " + destination,
                                   [this, destination] { controller.setClockOutput(destination); },
                                   destination == t.clockOutput});
    }
    if (!t.clockOutput.empty() && !clockListed)
        m.items.push_back(MenuItem{"MIDI clock to: " + t.clockOutput + " (not connected)", {}, true});
    m.items.push_back(MenuItem{"MIDI clock for other apps (\"StageHand Clock\")",
                               [this, on = t.clockPublished] { controller.setClockPublished(!on); },
                               t.clockPublished});
    m.items.push_back(MenuItem{"MIDI clock while stopped (keeps arpeggiators in time)",
                               [this, on = t.clockWhileStopped] { controller.setClockWhileStopped(!on); },
                               t.clockWhileStopped});
    openMenu(std::move(m));
}

UiColor RackWidget::rowColor(const std::string& rowId) const {
    const std::vector<RowModel>& rows = controller.view().rows;
    for (std::size_t i = 0; i < rows.size(); ++i)
        if (rows[i].id == rowId) return kRowColors[i % kRowColorCount];
    return kTrack;
}

void RackWidget::sourceTint(const std::vector<std::string>& targetIds, float y, UiColor base) {
    if (targetIds.empty()) {   // plays into nothing yet: no colour
        box(0, y, width(), kSeqRowH, base);
        return;
    }
    const UiColor color = rowColor(targetIds.front());
    gradientBox(0, y, width(), kSeqRowH, mix(base, color, kTintLeft), mix(base, color, kTintRight));
    const float part = kSeqRowH / static_cast<float>(targetIds.size());
    for (std::size_t i = 0; i < targetIds.size(); ++i)
        box(0, y + part * static_cast<float>(i), kStripeW, part, rowColor(targetIds[i]));
}

void RackWidget::drawRow(const RowModel& row, std::size_t index) {
    const float   y     = rowY(index);
    const UiColor color = kRowColors[index % kRowColorCount];
    const UiColor base  = index % 2 ? kRowB : kRowA;
    // A section, as the bus strips are (docs/look.md), in the row's colour.
    tintedSection(4.0f, y + 2.0f, width() - 8.0f, kRowH - 4.0f, mix(base, color, kTintLeft),
                  mix(base, color, kTintRight), color, kStripeW + 1.0f);
    box(kInputW, y + 8.0f, 1.0f, kRowH - 16.0f, kLine);
    box(outputX(), y + 8.0f, 1.0f, kRowH - 16.0f, kLine);

    // Dimmed when it can't sound: a placeholder, or muted (its M button stays bright).
    globalAlpha(row.state == RowState::Running && !row.muted ? 1.0f : 0.55f);
    drawRowInput(row, y);
    drawRowPlugin(row, y);
    if (row.state != RowState::Placeholder) drawRowOutput(row, y);
    globalAlpha(1.0f);

    // Remove: the red X at the right end, asking first.
    const float rx = outputX() + outputW() - kPad - kRemoveSize, ry = y + (kRowH - kRemoveSize) / 2;
    removeButton(rx, ry, kRemoveSize);
    // Shift-click removes it at once, without asking.
    region(rx, ry, kRemoveSize, kRemoveSize, [this, id = row.id, name = row.name, rx, ry](const Press& p) {
        if ((p.mod & dgl::kModifierShift) != 0) removeRow(id);
        else confirmRemoveRow(id, name, rx + kRemoveSize, ry + kRemoveSize + 2.0f);
    });
}

// Input: activity light, source (a menu), protocol badge; key range (drag its
// ends, or the middle to move it) and the filter chip (opens the filter panel).
void RackWidget::drawRowInput(const RowModel& row, float y) {
    beginPath();
    circle(kPad + 5.0f, y + 22.0f, 5.0f);
    fill(row.midiActive ? kGreen : kTrack);
    NanoVG::fill();

    // The source, then the MIDI effects (docs/midi-effects.md), sharing the line.
    const float lineW   = kInputW - kPad * 2 - 16.0f - 62.0f + 4.0f;
    const float fxW     = 108.0f;
    const float sourceW = lineW - fxW - 6.0f;
    dropdown(kKeyBarX - 4.0f, y + 10.0f, sourceW, 24.0f, row.sourceLabel, row.sourceConnected ? kText : kRed, 14.0f);
    region(kKeyBarX - 4.0f, y + 8.0f, sourceW, 28.0f,
           [this, row, y](const Press&) { openSourceMenu(row, kKeyBarX, y + 36.0f); });

    fxDropdown(row, false, kKeyBarX - 4.0f + sourceW + 6.0f, y + 10.0f, fxW, 24.0f, "MIDI FX");

    button(kInputW - kPad - 36.0f, y + 13.0f, 36.0f, 18.0f, protocolText(row.sourceProtocol),
           row.sourceProtocol == SourceProtocol::Midi2, true, kAccent);
    if (row.protocolWarning) {   // MIDI 2.0 into a MIDI 1.0 plugin: per-note data is lost
        beginPath();
        circle(kInputW - kPad - 50.0f, y + 22.0f, 8.0f);
        fill(kAmber);
        NanoVG::fill();
        label(kInputW - kPad - 50.0f, y + 22.0f, "!", 13.0f, kBarBg, ALIGN_CENTER | ALIGN_MIDDLE);
    }

    const MidiFilter f = filterOf(row);
    box(kKeyBarX, y + 39.0f, 128.0f, 10.0f, kWell);
    box(kKeyBarX + f.noteLow, y + 39.0f, static_cast<float>(f.noteHigh - f.noteLow + 1), 10.0f, kAccent);
    region(kKeyBarX - 6.0f, y + 34.0f, 140.0f, 20.0f,
           [this, row](const Press& p) { startKeyRangeDrag(row, kKeyBarX, p); });

    std::string summary = noteName(f.noteLow) + "-" + noteName(f.noteHigh) + "  " + maskText("ch", f.channelMask);
    if (f.transpose != 0) summary += (f.transpose > 0 ? "  +" : "  ") + std::to_string(f.transpose);
    const float chipX = kKeyBarX + 136.0f, chipW = kInputW - kPad - chipX;
    const bool  open  = filterId == row.id;
    buttonFace(chipX, y + 35.0f, chipW, 18.0f, open, kAccent);
    save();
    scissor(chipX, y, chipW - 4.0f, kRowH);
    label(chipX + 6.0f, y + 44.0f, summary, 12.0f, open ? kBarBg : kText);
    restore();
    region(chipX, y + 33.0f, chipW, 22.0f, [this, row](const Press&) {
        closeMenu();
        linkOpen.reset();
        if (filterId == row.id) {
            filterId.clear();
            return;
        }
        filterId    = row.id;
        panelFilter = row.filter;
    });
}

// Plugin: slot name, plugin and vendor (or why it didn't load), and the editor
// button.
void RackWidget::drawRowPlugin(const RowModel& row, float y) {
    const float px      = kInputW + kPad;
    const float editorX = kInputW + kPluginW - kPad - 62.0f;
    const float linkX   = editorX - 4.0f - 30.0f;   // its Control Links, beside the editor
    // Its share of the period (docs/panic.md, section 9), at the end of the
    // name's line: amber past half of it.
    const std::string dsp   = row.state == RowState::Placeholder ? "" : "DSP " + std::to_string(row.loadPercent) + "%";
    const float       dspW  = dsp.empty() ? 0.0f : labelWidth(dsp, 11.0f) + 8.0f;
    const float       nameW = linkX - px - 8.0f - dspW;
    // The name: click it to type another (empty: its plugin's name again).
    if (renamingId == kRowRename + row.id) moveTextField(px - 6.0f, y + 11.0f, nameW + 6.0f, 24.0f);   // it follows the row
    region(px - 2.0f, y + 8.0f, nameW, 26.0f,
           [this, id = row.id, name = row.name](const Press&) { startRowRename(id, name); });
    save();
    scissor(px, y, nameW, kRowH);
    label(px, y + 23.0f, row.name, 16.0f, kText);
    restore();
    // The plugin, with a menu's arrow: click it to replace the plugin. Its
    // line is the name's, without the DSP readout.
    const float       detailW = nameW + dspW;
    const bool        missing = row.state == RowState::Placeholder;
    const std::string detail  = missing ? "not loaded: " + row.problem
                                        : row.pluginName + (row.vendor.empty() ? "" : " - " + row.vendor);
    const float cx = std::min(px + labelWidth(detail, 12.0f) + 9.0f, px + detailW - 6.0f), cy = y + 44.0f;
    save();
    scissor(px, y, detailW, kRowH);
    save();
    scissor(px, y, cx - 7.0f - px, kRowH);   // a long one is cut short of its arrow
    label(px, y + 44.0f, detail, 12.0f, missing ? kRed : kDim);
    restore();
    beginPath();
    moveTo(cx - 4.0f, cy - 2.0f);
    lineTo(cx + 4.0f, cy - 2.0f);
    lineTo(cx, cy + 3.0f);
    closePath();
    fill(kDim);
    NanoVG::fill();
    restore();
    region(px - 2.0f, y + 34.0f, cx + 6.0f - px, 20.0f,
           [this, row, px, y](const Press&) { openReplaceMenu(row, px, y + 56.0f); });


    if (!dsp.empty())
        label(linkX - 6.0f, y + 23.0f, dsp, 11.0f, row.loadPercent > 50 ? kAmber : kDim, ALIGN_RIGHT | ALIGN_MIDDLE);

    // Its Control Links and Editor, over its audio effects (docs/rig.md,
    // "Audio effects on a row"), as the sends are stacked A over B.
    LinkPlace place;
    place.row = row.id;
    linkButton(place, linkX, y + 6.0f, 30.0f, 24.0f);
    button(editorX, y + 6.0f, 62.0f, 24.0f, "Editor", row.editorOpen, row.hasEditor, kAccent);
    if (row.hasEditor)
        region(editorX, y + 6.0f, 62.0f, 24.0f, [this, id = row.id](const Press&) {
            if (const RowModel* now = rowById(id)) now->editorOpen ? controller.closeEditor(id) : controller.openEditor(id);
        });
    fxDropdown(row, true, linkX, y + 34.0f, editorX + 62.0f - linkX, 24.0f, "FX");
}

// Output: mute, gain fader over the meters, clip light, gain and output text.
void RackWidget::drawRowOutput(const RowModel& row, float y) {
    const float ox = outputX() + kPad;
    save();
    globalAlpha(1.0f);   // the way back from muted is never dimmed
    button(ox, y + 10.0f, 30.0f, 26.0f, "M", row.muted, true, kAmber);
    restore();
    region(ox, y + 10.0f, 30.0f, 26.0f, [this, id = row.id](const Press&) {
        if (const RowModel* now = rowById(id)) controller.setMuted(id, !now->muted);
    });

    if (controller.view().rig.loaded) {   // the sends, A over B
        sendBox(row, 0, ox + 38.0f, y + 6.0f);
        sendBox(row, 1, ox + 38.0f, y + 34.0f);
    }

    const float x0 = faderX0(), x1 = faderX1();
    slider(x0, x1, y + 20.0f, dbToPos(row.gainDb), dbToPos(0.0f), 20.0f, kAccent, row.muted);
    region(
        x0 - 8.0f, y + 5.0f, x1 - x0 + 16.0f, 28.0f,
        [this, id = row.id, span = x1 - x0](const Press& p) {
            const RowModel* now = rowById(id);
            if (now == nullptr) return;
            // Double-click resets to 0 dB. Otherwise the fader moves with the drag,
            // not to where it was clicked: a stray click on stage changes nothing.
            if (id == lastFaderId && p.time - lastFaderTime < 400) {
                controller.setGainDb(id, 0.0f);
                lastFaderId.clear();
                return;
            }
            lastFaderId   = id;
            lastFaderTime = p.time;
            drag = [this, id, gain = now->gainDb, span, startX = p.x](float x, float, std::uint32_t mod) {
                const bool  fine = (mod & dgl::kModifierShift) != 0;
                const float db   = gain + (x - startX) * (kMaxDb - kMinDb) / span * (fine ? 0.1f : 1.0f);
                float       out  = std::clamp(std::round(db * 10.0f) / 10.0f, kMinDb, kMaxDb);
                if (std::fabs(out) < 0.35f && !fine) out = 0.0f;   // detent at unity
                controller.setGainDb(id, out);
            };
        },
        [this, id = row.id](float notches) {   // half a dB per notch
            const RowModel* now = rowById(id);
            if (now == nullptr) return;
            const float db = std::clamp(now->gainDb + notches * 0.5f, kMinDb, kMaxDb);
            controller.setGainDb(id, std::round(db * 10.0f) / 10.0f);
        });

    meterBars(x0, x1, y + 37.0f, row.meterDb, row.peakHoldDb);
    box(x1 + 8.0f, y + 36.0f, 14.0f, 14.0f, row.clipped ? kRed : kBarBg, 2.0f);
    region(x1 + 4.0f, y + 32.0f, 22.0f, 22.0f, [this, id = row.id](const Press&) { controller.clearClip(id); });
    label(x1 + 30.0f, y + 21.0f, row.muted ? "muted" : dbText(row.gainDb), 13.0f, row.muted ? kAmber : kText);
    // The output pair: a menu when there's more than one pair to choose from.
    const std::string out = "out " + std::to_string(row.firstOutput + 1) + "-" + std::to_string(row.firstOutput + 2);
    if (controller.view().status.outputs > 2) {
        dropdown(x1 + 26.0f, y + 35.0f, 76.0f, 19.0f, out, kText, 12.0f);
        region(x1 + 26.0f, y + 34.0f, 70.0f, 20.0f,
               [this, row, x = x1 + 26.0f, y](const Press&) { openOutputMenu(row, x, y + 56.0f); });
    } else {
        label(x1 + 30.0f, y + 44.0f, out, 12.0f, kDim);
    }
}

void RackWidget::drawStatus() {
    const StatusModel& s = controller.view().status;
    const float        y = height() - kStatusH;
    box(0, y, width(), kStatusH, kBarBg);
    region(0, y, width(), kStatusH, nullptr);

    // Left to right: the rate and period; the DSP load (its colour follows the
    // peak: one late block is a click); xruns (red for a few seconds after
    // one; a click resets the count); the protocol; dropped MIDI.
    char text[96];
    float x  = kPad;
    auto  at = [&](const std::string& part, UiColor colour) {
        label(x, y + kStatusH / 2, part, 12.0f, colour);
        const float w = labelWidth(part, 12.0f);
        x += w + 18.0f;
        return w;
    };
    // The rate and the buffer each open their menu (R2-20).
    if (s.nextRate > 0.0)   // chosen, and applied at the next launch: in sight until then
        std::snprintf(text, sizeof text, "%.0f Hz (%.0f Hz next launch)", s.sampleRate, s.nextRate);
    else
        std::snprintf(text, sizeof text, "%.0f Hz", s.sampleRate);
    const float rateX = x;
    const float rateW = at(text, s.nextRate > 0.0 ? kAmber : kDim);
    region(rateX - 4.0f, y, rateW + 8.0f, kStatusH, [this, rateX, y](const Press&) { openSampleRateMenu(rateX, y); });
    x -= 18.0f - 10.0f;   // the two read as one
    std::snprintf(text, sizeof text, "%u frames", s.bufferSize);
    const float bufferX = x;
    const float bufferW = at(text, kDim);
    region(bufferX - 4.0f, y, bufferW + 8.0f, kStatusH, [this, bufferX, y](const Press&) { openBufferMenu(bufferX, y); });
    std::snprintf(text, sizeof text, "DSP %d%% \xC2\xB7 peak %d%%", s.dspPercent, s.dspPeakPercent);
    at(text, s.dspPeakPercent >= 90 ? kRed : s.dspPeakPercent >= 70 ? kAmber : kDim);
    std::string xruns = "xruns " + std::to_string(s.xruns);
    if (s.xrunSecondsAgo >= 0) {
        const int ago = s.xrunSecondsAgo;
        xruns += " \xC2\xB7 " + (ago < 60     ? std::to_string(ago) + " s ago"
                                 : ago < 3600 ? std::to_string(ago / 60) + " min ago"
                                              : std::to_string(ago / 3600) + " h ago");
    }
    const float xrunsX = x;
    const float xrunsW = at(xruns, s.xrunRecent ? kRed : s.xruns != 0 ? kAmber : kDim);
    if (s.xruns != 0) region(xrunsX - 4.0f, y, xrunsW + 8.0f, kStatusH, [this](const Press&) { controller.resetXruns(); });
    at(s.preference == MidiProtocol::Midi2 ? "MIDI 2.0" : "MIDI 1.0", kDim);
    if (s.midiDropped != 0) at("MIDI dropped " + std::to_string(s.midiDropped), kAmber);
    const float leftEnd = x - 18.0f;

    // Master meter at the right, with the rig's master fader before it; the
    // notice or save target between.
    const float mx1 = width() - kPad - 22.0f, mx0 = mx1 - 180.0f;
    meterBars(mx0, mx1, y + 9.0f, s.outputDb, s.outputDb);
    box(mx1 + 8.0f, y + 8.0f, 14.0f, 14.0f, s.outputClipped ? kRed : kTrack, 2.0f);
    region(mx1 + 4.0f, y + 4.0f, 22.0f, 22.0f, [this](const Press&) { controller.clearOutputClip(); });
    float textEnd = mx0 - 12.0f;
    if (const RigModel& rig = controller.view().rig; rig.loaded) {
        const float f1 = mx0 - 14.0f, f0 = f1 - 110.0f;
        // Right-click: its Control Links (a volume pedal on the master, say);
        // "master" is lit while it has some.
        LinkPlace masterPlace;
        masterPlace.kind = LinkPlace::Kind::Master;
        bool linked      = false;
        for (const ControlLinkModel& link : controller.view().controlLinks)
            for (const ControlLinkTargetModel& t : link.targets) linked = linked || linkAt(t.target, t.rows, masterPlace);
        dbFader(f0, f1, y + kStatusH / 2, rig.masterDb, false, 18.0f, "\x01master",
                [this]() -> std::optional<float> { return controller.view().rig.masterDb; },
                [this](float db) { controller.setMasterDb(db); },
                [this, masterPlace, f0, y](const Press&) { openLinksMenu(masterPlace, f0, y - 4.0f); });
        const std::string master = "master " + dbText(rig.masterDb);
        label(f0 - 8.0f, y + kStatusH / 2, master, 12.0f, rig.masterDb > 0.0f ? kAmber : linked ? kAccent : kDim,
              ALIGN_RIGHT | ALIGN_MIDDLE);
        textEnd = f0 - 16.0f - labelWidth(master, 12.0f);
    }

    const float tx = leftEnd + 28.0f;
    save();
    scissor(tx, y, std::max(0.0f, textEnd - tx), kStatusH);
    if (!notice.empty() && ui::nowSeconds() < noticeUntil)
        label(tx, y + kStatusH / 2, notice, 12.0f, kAccent);
    else if (!controller.view().controlLinkTouching.empty())
        label(tx, y + kStatusH / 2,
              "Control Link: touch a knob or slider in " + controller.view().controlLinkTouching + "'s editor (Esc stops)",
              12.0f, kAmber);
    else if (controller.view().controlLinkLearning)
        label(tx, y + kStatusH / 2, "Control Link: now move a knob, fader or pedal (Esc stops)", 12.0f, kAmber);
    else if (!s.preparing.empty())
        label(tx, y + kStatusH / 2, s.preparing, 12.0f, kDim);
    else if (!s.saveTarget.empty())
        label(tx, y + kStatusH / 2, "Saves to " + s.saveTarget, 12.0f, kDim);
    else
        label(tx, y + kStatusH / 2, s.noSaveReason, 12.0f, kAmber);
    restore();
}

// The status bar's sample rate menu (R2-20): saved for this machine, used
// from the next launch (the plugins run at the rate they were started at).
void RackWidget::openSampleRateMenu(float x, float y) {
    const RackController::AudioChoices choices = controller.audioChoices();
    const double                       now     = controller.view().status.sampleRate;
    char                               text[64];
    Menu                               m;
    m.w     = 250.0f;
    m.x     = x;
    m.y     = y - 4.0f;
    m.title = "Sample rate, from the next launch";
    if (choices.sampleRates.empty()) {
        m.items.push_back(MenuItem{"Set by PipeWire", nullptr});
    } else {
        std::snprintf(text, sizeof text, "The device's own (now %.0f Hz)", now);
        m.items.push_back(MenuItem{text, [this] { controller.chooseSampleRate(0.0); }, choices.chosenRate <= 0.0});
        for (const double rate : choices.sampleRates) {
            std::snprintf(text, sizeof text, "%.0f Hz", rate);
            m.items.push_back(MenuItem{text, [this, rate] { controller.chooseSampleRate(rate); }, choices.chosenRate == rate});
        }
    }
    openMenu(std::move(m));
}

// The buffer menu: now on macOS; from the next launch on Linux (PipeWire's
// quantum is set as StageHand's client opens).
void RackWidget::openBufferMenu(float x, float y) {
    const RackController::AudioChoices choices = controller.audioChoices();
    const std::uint32_t                now     = controller.view().status.bufferSize;
    Menu                               m;
    m.w     = 220.0f;
    m.x     = x;
    m.y     = y - 4.0f;
    m.title = choices.bufferLive ? "Buffer size" : "Buffer size, from the next launch";
    for (const std::uint32_t frames : choices.bufferSizes) {
        const bool checked = choices.bufferLive ? frames == now : frames == choices.chosenBuffer;
        m.items.push_back(MenuItem{std::to_string(frames) + " frames",
                                   [this, frames] { controller.chooseBufferSize(frames); }, checked});
    }
    if (m.items.empty()) m.items.push_back(MenuItem{"Not available", nullptr});
    openMenu(std::move(m));
}

// --- the rig (docs/rig.md) ------------------------------------------------------------------

void RackWidget::dbFader(float x0, float x1, float cy, float db, bool dim, float thumbH, const std::string& key,
                         std::function<std::optional<float>()> current, std::function<void(float)> set,
                         std::function<void(const Press&)> right) {
    slider(x0, x1, cy, dbToPos(db), dbToPos(0.0f), thumbH, kAccent, dim);
    region(
        x0 - 8.0f, cy - thumbH / 2 - 2.0f, x1 - x0 + 16.0f, thumbH + 4.0f,
        [this, key, current, set, right, span = x1 - x0](const Press& p) {
            if (p.button == dgl::kMouseButtonRight) {
                right(p);
                return;
            }
            const std::optional<float> now = current();
            if (!now) return;
            if (key == lastFaderId && p.time - lastFaderTime < 400) {   // as a row's fader
                set(0.0f);
                lastFaderId.clear();
                return;
            }
            lastFaderId   = key;
            lastFaderTime = p.time;
            drag = [set, start = *now, span, startX = p.x](float x, float, std::uint32_t mod) {
                const bool  fine = (mod & dgl::kModifierShift) != 0;
                const float to   = start + (x - startX) * (kMaxDb - kMinDb) / span * (fine ? 0.1f : 1.0f);
                float       out  = std::clamp(std::round(to * 10.0f) / 10.0f, kMinDb, kMaxDb);
                if (std::fabs(out) < 0.35f && !fine) out = 0.0f;   // detent at unity
                set(out);
            };
        },
        [current, set](float notches) {
            const std::optional<float> now = current();
            if (!now) return;
            set(std::round(std::clamp(*now + notches * 0.5f, kMinDb, kMaxDb) * 10.0f) / 10.0f);
        },
        static_cast<bool>(right));
}

// "A -12" lit, or "A off" dim. Below kMinDb a send is off; from off, a drag or
// notch up starts it at kMinDb. To a pre-fader bus, "pre" under it: the
// row's fader doesn't move this send.
void RackWidget::sendBox(const RowModel& row, std::size_t bus, float x, float y) {
    const std::optional<float>& db   = row.sendDb[bus];
    char                        text[24];
    if (db) std::snprintf(text, sizeof text, "%c %.0f", 'A' + static_cast<int>(bus), static_cast<double>(*db));
    else std::snprintf(text, sizeof text, "%c off", 'A' + static_cast<int>(bus));
    if (controller.view().rig.buses[bus].preFader) {
        buttonFace(x, y, kSendW, 24.0f, db.has_value(), kAccent);
        const UiColor ink = db ? kBarBg : kText;
        label(x + kSendW / 2, y + 9.0f, text, 12.0f, ink, ALIGN_CENTER | ALIGN_MIDDLE);
        label(x + kSendW / 2, y + 19.0f, "pre", 9.0f, db ? kBarBg : kDim, ALIGN_CENTER | ALIGN_MIDDLE);
    } else {
        button(x, y, kSendW, 24.0f, text, db.has_value(), true, kAccent);
    }
    auto current = [this, id = row.id, bus]() -> std::optional<std::optional<float>> {
        const RowModel* now = rowById(id);
        if (now == nullptr) return std::nullopt;
        return now->sendDb[bus];
    };
    auto setTo = [this, id = row.id, bus](float to) {
        controller.setSendDb(id, bus, to < kMinDb ? std::nullopt : std::optional<float>(std::min(to, kMaxDb)));
    };
    region(
        x, y, kSendW, 24.0f,
        [this, key = row.id + "\x01send" + std::to_string(bus), current, setTo](const Press& p) {
            const auto now = current();
            if (!now) return;
            if (key == lastFaderId && p.time - lastFaderTime < 400) {   // double-click: on (0 dB) or off
                setTo(*now ? kMinDb - 1.0f : 0.0f);
                lastFaderId.clear();
                return;
            }
            lastFaderId   = key;
            lastFaderTime = p.time;
            drag = [setTo, start = now->value_or(kMinDb - 1.0f), startY = p.y](float, float y, std::uint32_t mod) {
                const bool  fine = (mod & dgl::kModifierShift) != 0;
                const float to   = std::max(start, kMinDb) + (startY - y) * (fine ? 0.05f : 0.5f);   // up: louder
                setTo(start < kMinDb && y >= startY ? start : fine ? std::round(to * 10.0f) / 10.0f : std::round(to));
            };
        },
        [current, setTo](float notches) {   // a dB a notch
            const auto now = current();
            if (!now) return;
            setTo(*now ? std::round(**now + notches) : notches > 0 ? kMinDb : kMinDb - 1.0f);
        });
}

void RackWidget::drawRig() {
    const RigModel& rig = controller.view().rig;
    const float     top = topH(), bottom = top + rowsHeight() + (busesScroll() ? 0.0f : rigHeight());
    for (std::size_t b = 0; b < kRigBuses; ++b) {
        const float y = rigTop() + static_cast<float>(b) * kBusH;
        // Scrolled out of sight: not drawn. Partly in sight, the toolbar and
        // the dock, drawn after, cover the rest (their regions too).
        if (y + kBusH > top && y < bottom) drawBusStrip(rig.buses[b], b, y);
    }
}

// Bus A: its two effects in series (each a menu, with its editor), then the
// return as a row's output: mute, fader over the meter, level, output pair.
void RackWidget::drawBusStrip(const BusModel& bus, std::size_t index, float y) {
    box(0, y, width(), kBusH, kBg);
    section(4.0f, y + 2.0f, width() - 8.0f, kBusH - 4.0f);
    region(0, y, width(), kBusH, nullptr);
    label(kPad, y + 17.0f, "Bus " + bus.name, 15.0f, kAccent);
    label(kPad + 56.0f, y + 17.0f, "DSP " + std::to_string(bus.loadPercent) + "%", 11.0f,   // its effects'
          bus.loadPercent > 50 ? kAmber : kDim);
    label(kPad, y + 35.0f, index == 0 ? "rig: " + controller.view().rig.name + (controller.view().rig.modified ? " *" : "")
                                      : "effects in series",
          11.0f, kDim);

    const float slotsX = 130.0f, slotW = (outputX() - slotsX - kPad - 8.0f) / RigBus::kEffects;
    for (std::size_t e = 0; e < RigBus::kEffects; ++e) {
        const BusEffectModel& effect = bus.effects[e];
        const float           x      = slotsX + static_cast<float>(e) * slotW;
        const float           editW  = effect.hasEditor ? 52.0f : 0.0f;
        const float           linkW  = effect.name.empty() ? 0.0f : 30.0f;   // its Control Links
        const float chipW = slotW - 8.0f - (editW > 0.0f ? editW + 4.0f : 0.0f) - (linkW > 0.0f ? linkW + 4.0f : 0.0f);
        const std::string     text   = std::to_string(e + 1) + "  " + (effect.name.empty() ? "empty" : effect.name) +
                                 (effect.problem.empty() ? "" : " (not loaded)");
        dropdown(x, y + 11.0f, chipW, 26.0f, text, !effect.problem.empty() ? kAmber : effect.name.empty() ? kDim : kText);
        region(x, y + 11.0f, chipW, 26.0f, [this, index, e, x, y](const Press&) { openEffectMenu(index, e, x, y + kBusH); });
        if (editW > 0.0f) {
            const float ex = x + chipW + 4.0f;
            button(ex, y + 11.0f, editW, 26.0f, "Edit", effect.editorOpen, true, kAccent);
            region(ex, y + 11.0f, editW, 26.0f, [this, index, e, open = effect.editorOpen](const Press&) {
                open ? controller.closeBusEditor(index, e) : controller.openBusEditor(index, e);
            });
        }
        if (linkW > 0.0f) {
            LinkPlace place;
            place.kind   = LinkPlace::Kind::Effect;
            place.bus    = static_cast<int>(index);
            place.effect = static_cast<int>(e);
            linkButton(place, x + chipW + 4.0f + (editW > 0.0f ? editW + 4.0f : 0.0f), y + 11.0f, linkW, 26.0f);
        }
    }

    const float ox = outputX() + kPad;
    button(ox, y + 8.0f, 30.0f, 24.0f, "M", bus.muted, true, kAmber);
    region(ox, y + 8.0f, 30.0f, 24.0f, [this, index](const Press&) {
        controller.setBusMuted(index, !controller.view().rig.buses[index].muted);
    });
    // Where the rows' sends to it are taken, under their send boxes: after
    // their faders (Post, the default) or before them, still after mute (Pre).
    button(ox + 38.0f, y + 8.0f, kSendW, 24.0f, bus.preFader ? "Pre" : "Post", bus.preFader, true, kAccent);
    region(ox + 38.0f, y + 8.0f, kSendW, 24.0f, [this, index](const Press&) {
        controller.setBusPreFader(index, !controller.view().rig.buses[index].preFader);
    });
    // The return's Control Links, where a row has its red X; the fader's right-click too.
    LinkPlace returnPlace;
    returnPlace.kind = LinkPlace::Kind::Return;
    returnPlace.bus  = static_cast<int>(index);
    linkButton(returnPlace, outputX() + outputW() - kPad - 30.0f, y + (kBusH - 24.0f) / 2, 30.0f, 24.0f);
    const float x0 = faderX0(), x1 = faderX1();
    dbFader(x0, x1, y + 18.0f, bus.returnDb, bus.muted, 20.0f, "\x01bus" + std::to_string(index),
            [this, index]() -> std::optional<float> { return controller.view().rig.buses[index].returnDb; },
            [this, index](float db) { controller.setReturnDb(index, db); },
            [this, returnPlace, x0, y](const Press& p) { openLinksMenu(returnPlace, std::max(x0, p.x - 40.0f), y + kBusH); });
    meterBars(x0, x1, y + 32.0f, bus.meterDb, bus.peakHoldDb);
    label(x1 + 30.0f, y + 17.0f, bus.muted ? "muted" : dbText(bus.returnDb), 13.0f, bus.muted ? kAmber : kText);
    const std::string out = "out " + std::to_string(bus.firstOutput + 1) + "-" + std::to_string(bus.firstOutput + 2);
    if (controller.view().status.outputs > 2) {
        dropdown(x1 + 26.0f, y + 27.0f, 76.0f, 19.0f, out, kText, 12.0f);
        region(x1 + 26.0f, y + 27.0f, 70.0f, 20.0f,
               [this, index, x = x1 + 26.0f, y](const Press&) { openBusOutputMenu(index, x, y + kBusH); });
    } else {
        label(x1 + 30.0f, y + 36.0f, out, 12.0f, kDim);
    }
}

// The effects first (the scan's audio effects), then the rest greyed; Empty.
void RackWidget::openEffectMenu(std::size_t bus, std::size_t slot, float x, float y) {
    const BusEffectModel& effect = controller.view().rig.buses[bus].effects[slot];
    Menu                  m;
    m.w     = 360.0f;
    m.x     = x;
    m.y     = y;
    m.title = "Bus " + controller.view().rig.buses[bus].name + ", effect " + std::to_string(slot + 1);
    m.items.push_back(MenuItem{"Empty (passes audio on)", [this, bus, slot] { controller.setBusEffect(bus, slot, nullptr); },
                               effect.name.empty()});
    std::vector<PluginDescriptor> plugins = controller.availablePlugins();   // scans once
    std::stable_sort(plugins.begin(), plugins.end(),
                     [](const PluginDescriptor& a, const PluginDescriptor& b) { return a.name < b.name; });
    bool any = false;
    for (const PluginDescriptor& plugin : plugins) {
        if (plugin.kind != PluginKind::Effect) continue;
        any = true;
        m.items.push_back(MenuItem{"   " + plugin.name + (plugin.vendor.empty() ? "" : "  -  " + plugin.vendor),
                                   [this, bus, slot, plugin] { controller.setBusEffect(bus, slot, &plugin); },
                                   plugin.name == effect.name});
    }
    if (!any) m.items.push_back(MenuItem{"No audio effects found", {}});
    openMenu(std::move(m));
}

void RackWidget::openBusOutputMenu(std::size_t bus, float x, float y) {
    const BusModel& b = controller.view().rig.buses[bus];
    Menu            m;
    m.w     = 180.0f;
    m.x     = std::min(x, width() - m.w - 8.0f);
    m.y     = y;
    m.title = "Bus " + b.name + " returns into";
    const std::uint32_t outputs = controller.view().status.outputs;
    for (std::uint32_t o = 0; o + 1 < outputs; o += 2)
        m.items.push_back(MenuItem{"Output " + std::to_string(o + 1) + "-" + std::to_string(o + 2),
                                   [this, bus, o] { controller.setBusOutput(bus, o); }, b.firstOutput == o});
    openMenu(std::move(m));
}

// --- the sources dock (docs/sequences.md, section 4) -----------------------------------

void RackWidget::drawDock() {
    const RackViewModel& view = controller.view();
    const float          top  = dockTop();
    box(0, top, width(), dockHeight(), kBarBg);
    box(0, top, width(), 1.0f, kTrack);
    region(0, top, width(), dockHeight(), nullptr, [this](float notches) {
        dockScroll = std::clamp(dockScroll - notches * kSeqRowH / 2.0f, 0.0f, dockMaxScroll());
    });

    // Header: title, + Sequence, Stop all; with the inputs, a section.
    section(4.0f, top + 2.0f, width() - 8.0f, kDockHeadH + kInputsH - 3.0f);
    label(kPad, top + kDockHeadH / 2, "Sources", 13.0f, kPurple);
    const float stopX = width() - kPad - 80.0f, addX = stopX - 8.0f - 110.0f;
    button(addX, top + 3.0f, 110.0f, 22.0f, "+ Sequence", false, true, kAccent);
    region(addX, top + 3.0f, 110.0f, 22.0f, [this, addX, top](const Press&) {
        Menu m;
        m.x     = addX;
        m.y     = top + kDockHeadH;
        m.w     = 220.0f;
        m.title = "New sequence";
        // Then where it plays, then its name (newSequence).
        m.items.push_back(MenuItem{"MIDI 2.0 (EDO pitches)", [this, addX, top] { newSequence(MidiProtocol::Midi2, addX, top + kDockHeadH); }});
        m.items.push_back(MenuItem{"MIDI 1.0 (note numbers)", [this, addX, top] { newSequence(MidiProtocol::Midi1, addX, top + kDockHeadH); }});
        openMenu(std::move(m));
    });
    // + Looper (its switch is in each looper's row).
    const float looperX = addX - 8.0f - 96.0f;
    button(looperX, top + 3.0f, 96.0f, 22.0f, "+ Looper", false, true, kAccent);
    region(looperX, top + 3.0f, 96.0f, 22.0f,
           [this, looperX, top](const Press&) { newLooper(looperX, top + kDockHeadH); });
    button(stopX, top + 3.0f, 80.0f, 22.0f, "Stop all", false, !view.sequences.empty(), kAccent);
    region(stopX, top + 3.0f, 80.0f, 22.0f, [this](const Press&) { controller.stopAllSequences(); });

    // Inputs: one chip per open input, lit by its messages.
    const float iy = top + kDockHeadH;
    label(kPad, iy + kInputsH / 2, "Inputs", 12.0f, kDim);
    float x = kPad + 56.0f;
    save();
    scissor(0, iy, width() - kPad, kInputsH);
    for (const InputChipModel& chip : view.inputs) {
        // A device that left: amber, until it's back.
        const std::string text = chip.label + (chip.connected ? "" : " (disconnected)");
        const float       w    = labelWidth(text, 12.0f) + 30.0f;
        beginPath();
        roundedRect(x, iy + 6.0f, w, 22.0f, 11.0f);
        fillColor(kSlate.r, kSlate.g, kSlate.b, 77);   // the button face's slate, as a pill
        NanoVG::fill();
        beginPath();
        circle(x + 11.0f, iy + 17.0f, 4.0f);
        fill(!chip.connected ? kAmber : chip.active ? kGreen : kBarBg);
        NanoVG::fill();
        label(x + 21.0f, iy + 17.0f, text, 12.0f, chip.connected ? kText : kAmber);
        x += w + 8.0f;
    }
    if (view.inputs.empty()) label(x, iy + kInputsH / 2, "no MIDI inputs open", 12.0f, kDim);
    restore();

    // Sequence rows, scrolled if there are more than fit.
    const float rowsTop = iy + kInputsH, rowsH = dockHeight() - kDockHeadH - kInputsH;
    dockScroll          = std::clamp(dockScroll, 0.0f, dockMaxScroll());
    save();
    scissor(0, rowsTop, width(), rowsH);
    for (std::size_t i = 0; i < view.sequences.size() + view.loopers.size(); ++i) {
        const float y = rowsTop + static_cast<float>(i) * kSeqRowH - dockScroll;
        if (y + kSeqRowH < rowsTop || y > rowsTop + rowsH) continue;
        if (i < view.sequences.size()) drawSequenceRow(view.sequences[i], y);
        else drawLooperRow(view.loopers[i - view.sequences.size()], y);
    }
    restore();
    if (view.sequences.empty() && view.loopers.empty() && rowsH >= kSeqRowH / 2)
        label(kPad + 56.0f, rowsTop + kSeqRowH / 2, "No sequences or loopers yet. Add one with + Sequence or + Looper.",
              12.0f, kDim);
}

void RackWidget::drawSequenceRow(const SequenceRowModel& seq, float y) {
    sourceTint(seq.targetIds, y, kBarBg);
    box(0, y, width(), 1.0f, kLine);

    // Play/Stop: a triangle or a square; a pending start or stop blinks.
    const bool pending = seq.state == SequenceState::Starting || seq.state == SequenceState::Stopping;
    const bool running = seq.state == SequenceState::Playing || seq.state == SequenceState::Stopping;
    const bool blinkOn = std::fmod(ui::nowSeconds(), 0.5) < 0.25;
    buttonFace(kPad, y + 8.0f, 32.0f, 28.0f, pending ? blinkOn : running, pending ? kAmber : kGreen);
    beginPath();
    if (running) {
        rect(kPad + 10.0f, y + 16.0f, 12.0f, 12.0f);
    } else {
        moveTo(kPad + 11.0f, y + 15.0f);
        lineTo(kPad + 23.0f, y + 22.0f);
        lineTo(kPad + 11.0f, y + 29.0f);
        closePath();
    }
    fill(running || pending ? kBarBg : kText);
    NanoVG::fill();
    region(kPad, y + 8.0f, 32.0f, 28.0f, [this, id = seq.id](const Press&) { controller.togglePlay(id); });

    // Name, and what it is and who plays it.
    const float nameX = kPad + 44.0f, editX = 262.0f, mapX = 314.0f, mapW = 130.0f;
    if (seq.id == renamingId) moveTextField(nameX - 6.0f, y + 4.0f, editX - nameX, 24.0f);   // it follows the row
    save();
    scissor(nameX, y, editX - nameX - 10.0f, kSeqRowH);
    label(nameX, y + 16.0f, seq.name, 14.0f, kText);
    std::string detail = seq.protocol == MidiProtocol::Midi2 ? "MIDI 2.0, " + std::to_string(seq.edo) + "-EDO"
                                                             : std::string("MIDI 1.0");
    detail += ", " + std::to_string(seq.noteCount) + (seq.noteCount == 1 ? " note" : " notes");
    // Where it plays: a click on this line opens the Plays into menu.
    if (seq.usedBy.empty()) {
        detail += "  > no rows: click to choose";
    } else {
        detail += "  >";
        for (std::size_t i = 0; i < seq.usedBy.size(); ++i) detail += (i ? ", " : " ") + seq.usedBy[i];
    }
    label(nameX, y + 33.0f, detail, 11.0f, seq.usedBy.empty() ? kAmber : kDim);
    restore();
    // A click on the name renames it; the editor opens from the Edit button and
    // the mini-map; the second line chooses the rows.
    auto openEditor = [this, id = seq.id](const Press&) {
        if (openSequenceEditor) openSequenceEditor(id);
    };
    region(nameX, y + 4.0f, editX - nameX - 10.0f, 21.0f,
           [this, id = seq.id, name = seq.name](const Press&) { startRename(id, name); });
    region(nameX, y + 25.0f, editX - nameX - 10.0f, kSeqRowH - 29.0f,
           [this, id = seq.id, nameX, y](const Press&) { openTargetsMenu(id, nameX, y + kSeqRowH - 4.0f); });
    button(editX, y + 10.0f, 44.0f, 24.0f, "Edit", false, true, kPurple);
    region(editX, y + 10.0f, 44.0f, 24.0f, openEditor);
    region(mapX, y + 10.0f, mapW, 24.0f, openEditor);

    // Mini-map: beats, note starts, the playhead.
    box(mapX, y + 10.0f, mapW, 24.0f, kRowA, 3.0f);
    const float  unitW        = mapW / static_cast<float>(seq.length);
    const double unitsPerBeat = seq.rate.unitsPerBeat();
    if (unitsPerBeat >= 1.0)
        for (double u = 0.0; u < seq.length; u += unitsPerBeat)
            box(mapX + static_cast<float>(u) * unitW, y + 10.0f, 1.0f, 24.0f, kTrack);
    for (const std::uint32_t start : seq.noteStarts)
        box(mapX + static_cast<float>(start) * unitW, y + 16.0f, std::max(2.0f, unitW - 1.0f), 12.0f, kPurple, 1.0f);
    if (running)
        box(mapX + static_cast<float>(seq.position) * unitW - 1.0f, y + 8.0f, 2.0f, 28.0f, kAmber);

    // At Start (starts with the transport), rate, length, launch, Repeat, MIDI;
    // the red X at the right end.
    float x = mapX + mapW + 8.0f;
    button(x, y + 10.0f, 62.0f, 24.0f, "At Start", seq.atStart, true, kPurple);
    region(x, y + 10.0f, 62.0f, 24.0f,
           [this, id = seq.id, on = seq.atStart](const Press&) { controller.setSequenceAtStart(id, !on); });
    x += 72.0f;
    const std::string rate = seq.rate.denominator == 1
                                 ? std::to_string(seq.rate.numerator)
                                 : std::to_string(seq.rate.numerator) + "/" + std::to_string(seq.rate.denominator);
    dropdown(x, y + 10.0f, 70.0f, 24.0f, "Rate " + rate, kText);
    region(x, y + 10.0f, 70.0f, 24.0f, [this, id = seq.id, x, y, current = seq.rate](const Press&) {
        Menu m;
        m.x     = x;
        m.y     = y + 36.0f;
        m.w     = 190.0f;
        m.title = "Units per beat";
        for (const auto& [n, d] : {std::pair{1, 4}, {1, 3}, {1, 2}, {1, 1}, {2, 1}, {3, 1}, {4, 1}, {8, 1}, {16, 1}}) {
            const std::string text = d == 1 ? std::to_string(n) : std::to_string(n) + "/" + std::to_string(d);
            const auto        r    = SequenceRate{static_cast<std::uint16_t>(n), static_cast<std::uint16_t>(d)};
            m.items.push_back(MenuItem{text + (n == 4 && d == 1 ? "   (sixteenths)" : ""),
                                       [this, id, r] { controller.setSequenceRate(id, r); },
                                       current.numerator == r.numerator && current.denominator == r.denominator});
        }
        openMenu(std::move(m));
    });
    x += 78.0f;
    stepper(x, y + 11.0f, std::to_string(seq.length) + " units", [this, id = seq.id](int dir, bool big) {
        for (const SequenceRowModel& now : controller.view().sequences)
            if (now.id == id)
                controller.setSequenceLength(id, static_cast<std::uint32_t>(
                                                     std::max(1, static_cast<int>(now.length) + dir * (big ? 4 : 1))));
    });
    x += 148.0f;
    const char* launch = seq.launch == LaunchQuantize::Bar ? "Bar" : seq.launch == LaunchQuantize::Beat ? "Beat" : "Now";
    dropdown(x, y + 10.0f, 60.0f, 24.0f, launch, kText);
    region(x, y + 10.0f, 60.0f, 24.0f, [this, id = seq.id, x, y, current = seq.launch](const Press&) {
        Menu m;
        m.x     = x;
        m.y     = y + 36.0f;
        m.w     = 200.0f;
        m.title = "Play and Stop take effect at";
        for (const auto& [q, text] : {std::pair{LaunchQuantize::Bar, "The next bar"},
                                     {LaunchQuantize::Beat, "The next beat"},
                                     {LaunchQuantize::Immediate, "Immediately"}})
            m.items.push_back(MenuItem{text, [this, id, q = q] { controller.setSequenceLaunch(id, q); }, current == q});
        openMenu(std::move(m));
    });
    x += 66.0f;
    button(x, y + 10.0f, 64.0f, 24.0f, "Repeat", seq.repeat, true, kPurple);
    region(x, y + 10.0f, 64.0f, 24.0f,
           [this, id = seq.id, repeat = seq.repeat](const Press&) { controller.setSequenceRepeat(id, !repeat); });
    x += 70.0f;
    // MIDI triggers: lit when it has some, blinking amber while learning one.
    midiButton(x, y + 10.0f, kMidiW, 24.0f, seq.learning ? blinkOn : !seq.triggers.empty(), seq.learning ? kAmber : kPurple);
    region(x, y + 10.0f, kMidiW, 24.0f, [this, seq, x, y](const Press&) { openTriggerMenu(seq, x, y + 36.0f); });
    x += kMidiW + 6.0f;
    const float rx = std::max(x + 8.0f, width() - kPad - kRemoveSize), ry = y + (kSeqRowH - kRemoveSize) / 2;
    removeButton(rx, ry, kRemoveSize);
    // Shift-click removes it at once, without asking.
    region(rx, ry, kRemoveSize, kRemoveSize, [this, id = seq.id, name = seq.name, rx, ry](const Press& p) {
        if ((p.mod & dgl::kModifierShift) != 0) controller.removeSequence(id);
        else confirmRemoveSequence(id, name, rx + kRemoveSize, ry + kRemoveSize + 2.0f);
    });
}

// --- loopers (docs/looper.md) ----------------------------------------------------------

namespace {

std::string beatsText(double beats) {
    if (beats <= 0.0) return "off";
    if (beats >= 1.0) return beats == 1.0 ? "1 beat" : std::to_string(static_cast<int>(beats)) + " beats";
    return "1/" + std::to_string(static_cast<int>(std::lround(4.0 / beats)));   // a quarter-note beat: 1/16 is 0.25
}

} // namespace

void RackWidget::drawLooperRow(const LooperRowModel& l, float y) {
    sourceTint(l.targetIds, y, l.current ? kPanel : kBarBg);   // the current one: the one the looper switch drives
    box(0, y, width(), 1.0f, kLine);
    region(0, y, width(), kSeqRowH, [this, id = l.id](const Press&) { controller.selectLooper(id); });

    // The button: what the looper switch's tap does next. Record (a red dot),
    // stop (a square, while playing) or play (a triangle); waiting blinks.
    const bool    blinkOn   = std::fmod(ui::nowSeconds(), 0.5) < 0.25;
    const bool    recording = l.state == LooperState::Recording || l.state == LooperState::Overdubbing;
    const bool    playing   = l.state == LooperState::Playing;
    buttonFace(kPad, y + 8.0f, 32.0f, 28.0f, l.waiting ? blinkOn : recording || playing,
               l.waiting ? kAmber : recording ? kRed : kGreen);
    beginPath();
    if (l.state == LooperState::Empty || l.state == LooperState::Armed || recording) {
        circle(kPad + 16.0f, y + 22.0f, 6.0f);
        fill(recording ? kText : kRed);
    } else if (playing) {
        rect(kPad + 10.0f, y + 16.0f, 12.0f, 12.0f);
        fill(kBarBg);
    } else {
        moveTo(kPad + 11.0f, y + 15.0f);
        lineTo(kPad + 23.0f, y + 22.0f);
        lineTo(kPad + 11.0f, y + 29.0f);
        closePath();
        fill(kText);
    }
    NanoVG::fill();
    region(kPad, y + 8.0f, 32.0f, 28.0f, [this, id = l.id](const Press&) {
        controller.selectLooper(id);
        controller.tapLooper(id);
    });

    // Name; its state, length and notes; where it records from and plays into.
    const float nameX = kPad + 44.0f, textW = 224.0f;
    static const char* const kStates[] = {"empty", "armed", "recording", "playing", "overdubbing", "stopped"};
    std::string state = kStates[static_cast<int>(l.state)];
    // Recording, waiting for its end: Tap to end's own rounding (docs/looper.md, 9).
    const bool endsAtBar = l.state == LooperState::Recording && l.fixedLength == 0 ? l.fixedInBars : l.atBar;
    if (l.waiting) state += l.state == LooperState::Armed ? ": waiting for the " + std::string(l.atBar ? "bar" : "beat")
                                                          : ": at the next " + std::string(endsAtBar ? "bar" : "beat");
    const std::string renameKey = "\x01loop:" + l.id;   // not to be taken for a sequence with the same id
    if (renamingId == renameKey) moveTextField(nameX - 6.0f, y + 3.0f, textW, 24.0f);   // it follows the row
    save();
    scissor(nameX, y, textW, kSeqRowH);
    label(nameX, y + 15.0f, l.name + (l.current ? "   (footswitch)" : ""), 14.0f, kText);
    std::string detail = state;
    if (l.lengthBeats > 0.0) {   // the rack's beats (6/8: dotted quarters); the loop counts quarters
        const auto& t = controller.view().transport;
        detail += ", " + beatsText(l.lengthBeats / beatQuarters(t.numerator, t.denominator));
    }
    if (l.passes > 1) detail += ", " + std::to_string(l.passes - 1) + (l.passes == 2 ? " overdub" : " overdubs");
    detail += "   " + l.inputLabel + " >";
    if (l.targetNames.empty()) detail += " no rows: click to choose";
    for (std::size_t i = 0; i < l.targetNames.size(); ++i) detail += (i ? ", " : " ") + l.targetNames[i];
    label(nameX, y + 32.0f, detail, 11.0f, !l.inputConnected || l.targetNames.empty() ? kAmber : kDim);
    restore();
    // A click on the name renames it (and makes it current); the second line chooses the rows.
    region(nameX, y + 4.0f, textW, 21.0f, [this, id = l.id, name = l.name](const Press&) {
        controller.selectLooper(id);
        startLooperRename(id, name);
    });
    region(nameX, y + 25.0f, textW, kSeqRowH - 29.0f,
           [this, id = l.id, nameX, y](const Press&) { openLooperTargetsMenu(id, nameX, y + kSeqRowH - 4.0f); });

    // Where it is in the loop, and how full it is (shown once past 75%). A
    // stopped loop that holds notes is filled dimly, with its note count, so
    // it doesn't look empty.
    const float mapX = nameX + textW + 10.0f, mapW = 120.0f;
    const bool  held = l.lengthBeats > 0.0 && l.state == LooperState::Stopped;
    box(mapX, y + 10.0f, mapW, 24.0f, held ? mix(kRowA, kGreen, 0.3f) : kRowA, 3.0f);
    if (l.lengthBeats > 0.0 && (playing || l.state == LooperState::Overdubbing))
        box(mapX, y + 10.0f, mapW * static_cast<float>(l.position / l.lengthBeats), 24.0f, recording ? kRed : kGreen, 3.0f);
    else if (recording)
        box(mapX, y + 10.0f, mapW, 24.0f, kRed, 3.0f);
    const float full = l.capacity ? static_cast<float>(l.notes) / static_cast<float>(l.capacity) : 0.0f;
    if (full > 0.75f || l.dropped != 0)
        label(mapX + mapW / 2, y + 22.0f,
              l.dropped != 0 ? "full: " + std::to_string(l.dropped) + " dropped"
                             : std::to_string(l.notes) + "/" + std::to_string(l.capacity) + " notes",
              11.0f, l.dropped != 0 ? kRed : kAmber, ALIGN_CENTER | ALIGN_MIDDLE);
    else if (held)
        label(mapX + mapW / 2, y + 22.0f, std::to_string(l.notes) + (l.notes == 1 ? " note" : " notes"), 11.0f, kText,
              ALIGN_CENTER | ALIGN_MIDDLE);

    // ● at Start (docs/looper.md, 19): as a sequence's At Start, it arms
    // itself when its song comes in. A red dot, as on the record button.
    float x = mapX + mapW + 8.0f;
    button(x, y + 10.0f, 66.0f, 24.0f, "", l.recordAtStart, true, kPurple);
    beginPath();
    circle(x + 12.0f, y + 22.0f, 4.5f);
    fill(kRed);
    NanoVG::fill();
    label(x + 21.0f, y + 22.0f, "at Start", 13.0f, l.recordAtStart ? kBarBg : kText, ALIGN_LEFT | ALIGN_MIDDLE);
    region(x, y + 10.0f, 66.0f, 24.0f,
           [this, id = l.id, on = l.recordAtStart](const Press&) { controller.setLooperRecordAtStart(id, !on); });
    x += 72.0f;

    // Undo, Clear; then its settings: input, quantize, start, length.
    const bool undo = l.passes > 1 || l.state == LooperState::Overdubbing;
    button(x, y + 10.0f, 50.0f, 24.0f, "Undo", false, undo, kPurple);
    if (undo) region(x, y + 10.0f, 50.0f, 24.0f, [this, id = l.id](const Press&) { controller.undoLooper(id); });
    x += 56.0f;
    const bool clear = l.state != LooperState::Empty;
    button(x, y + 10.0f, 50.0f, 24.0f, "Clear", false, clear, kPurple);
    if (clear) region(x, y + 10.0f, 50.0f, 24.0f, [this, id = l.id](const Press&) { controller.clearLooper(id); });
    x += 56.0f;
    // Keep: convert to a sequence in this rack (saved with it); the looper plays on.
    const bool keep = l.lengthBeats > 0.0;
    button(x, y + 10.0f, 50.0f, 24.0f, "Keep", false, keep, kPurple);
    if (keep) region(x, y + 10.0f, 50.0f, 24.0f, [this, id = l.id](const Press&) { controller.keepLooperAsSequence(id); });
    x += 62.0f;
    button(x, y + 10.0f, 64.0f, 24.0f, "Input", false, true, l.inputConnected ? kPurple : kAmber);
    region(x, y + 10.0f, 64.0f, 24.0f, [this, id = l.id, x, y](const Press&) {
        controller.refreshSources();
        Menu m;
        m.x     = x;
        m.y     = y + 36.0f;
        m.w     = 260.0f;
        m.title = "Records from";
        m.items.push_back(MenuItem{"All inputs", [this, id] { controller.setLooperInput(id, MidiSourceRef{}); }});
        for (const SourceChoice& choice : controller.view().sources)
            if (choice.ref.kind == MidiSourceRef::Kind::Device || choice.ref.kind == MidiSourceRef::Kind::Virtual)
                m.items.push_back(MenuItem{choice.label, [this, id, ref = choice.ref] { controller.setLooperInput(id, ref); }});
        openMenu(std::move(m));
    });
    x += 70.0f;
    dropdown(x, y + 10.0f, 74.0f, 24.0f, "Q " + beatsText(l.quantize), kText);
    region(x, y + 10.0f, 74.0f, 24.0f, [this, id = l.id, x, y, current = l.quantize](const Press&) {
        Menu m;
        m.x     = x;
        m.y     = y + 36.0f;
        m.w     = 220.0f;
        m.title = "Quantize what it records to";
        for (const auto& [beats, text] : {std::pair{0.0, "Off (as played)"}, {0.125, "1/32"}, {0.25, "1/16"},
                                         {0.5, "1/8"}, {1.0, "1/4"}, {2.0, "1/2"}})
            m.items.push_back(MenuItem{text, [this, id, b = beats] { controller.setLooperQuantize(id, b); }, current == beats});
        openMenu(std::move(m));
    });
    x += 80.0f;
    dropdown(x, y + 10.0f, 58.0f, 24.0f, l.atBar ? "Bar" : "Beat", kText);
    region(x, y + 10.0f, 58.0f, 24.0f, [this, id = l.id, x, y, atBar = l.atBar](const Press&) {
        Menu m;
        m.x     = x;
        m.y     = y + 36.0f;
        m.w     = 260.0f;
        m.title = "Starts and stops at";
        m.items.push_back(MenuItem{"The next bar", [this, id] { controller.setLooperStart(id, true); }, atBar});
        m.items.push_back(MenuItem{"The next beat", [this, id] { controller.setLooperStart(id, false); }, !atBar});
        openMenu(std::move(m));
    });
    x += 64.0f;
    const std::string length = l.fixedLength == 0 ? (l.fixedInBars ? "Tap to end" : "Tap (beat)")
                               : std::to_string(l.fixedLength) + (l.fixedInBars ? (l.fixedLength == 1 ? " bar" : " bars")
                                                                                : (l.fixedLength == 1 ? " beat" : " beats"));
    dropdown(x, y + 10.0f, 76.0f, 24.0f, length, kText);
    region(x, y + 10.0f, 76.0f, 24.0f, [this, id = l.id, x, y, l](const Press&) {
        Menu m;
        m.x     = x;
        m.y     = y + 36.0f;
        m.w     = 300.0f;
        m.title = "Loop length";
        // Tap to end, rounded up to the bar or (rarely wanted) the beat: its own
        // choice, apart from where the loop starts (docs/looper.md, 9).
        m.items.push_back(MenuItem{"Tap to end, rounded up to the bar",
                                   [this, id] { controller.setLooperLength(id, 0, true); },
                                   l.fixedLength == 0 && l.fixedInBars});
        m.items.push_back(MenuItem{"Tap to end, rounded up to the beat",
                                   [this, id] { controller.setLooperLength(id, 0, false); },
                                   l.fixedLength == 0 && !l.fixedInBars});
        // Bars only (2026-12-19): 1 to 8, 12, 16. A length in beats, from an
        // older rack, still plays and is shown, ticked, until another is chosen.
        for (const std::uint32_t n : {1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 12u, 16u})
            m.items.push_back(MenuItem{std::to_string(n) + (n == 1 ? " bar" : " bars"),
                                       [this, id, n] { controller.setLooperLength(id, n, true); },
                                       l.fixedInBars && l.fixedLength == n});
        if (!l.fixedInBars && l.fixedLength > 0)
            m.items.push_back(MenuItem{std::to_string(l.fixedLength) + (l.fixedLength == 1 ? " beat" : " beats"),
                                       [this, id, n = l.fixedLength] { controller.setLooperLength(id, n, false); }, true});
        openMenu(std::move(m));
    });
    x += 82.0f;
    // Clean: a fat finger's slip (the short note beside the right one) isn't played.
    button(x, y + 10.0f, 50.0f, 24.0f, "Clean", l.cleanup, true, kPurple);
    region(x, y + 10.0f, 50.0f, 24.0f,
           [this, id = l.id, on = l.cleanup](const Press&) { controller.setLooperCleanup(id, !on); });
    x += 56.0f;
    // The looper switch: one, in the rig, driving the current looper; the
    // same in every looper's row. Lit when learned, amber if its input isn't
    // connected, blinking amber while learning.
    const RackViewModel& view = controller.view();
    midiButton(x, y + 10.0f, kMidiW, 24.0f, view.looperSwitchLearning ? blinkOn : !view.looperSwitch.empty(),
               view.looperSwitchLearning || !view.looperSwitchConnected ? kAmber : kPurple);
    region(x, y + 10.0f, kMidiW, 24.0f, [this, x, y](const Press&) { openLooperSwitchMenu(x, y + 36.0f); });
    x += kMidiW + 6.0f;

    // Remove: the red X at the right, without asking (what it recorded isn't saved).
    const float rx = std::max(x + 8.0f, width() - kPad - kRemoveSize), ry = y + (kSeqRowH - kRemoveSize) / 2;
    removeButton(rx, ry, kRemoveSize);
    region(rx, ry, kRemoveSize, kRemoveSize, [this, id = l.id](const Press&) { controller.removeLooper(id); });
}

// + Looper: what it records (an input), then a row it plays into (more from its row's second line).
void RackWidget::newLooper(float x, float y) {
    controller.refreshSources();
    Menu m;
    m.x     = x;
    m.y     = y;
    m.w     = 260.0f;
    m.title = "New looper: records from";
    // Then its name, typed in its row (Enter keeps "Loop N"), as for a new sequence.
    auto named = [this](const std::string& id) {
        if (const LooperSetup* looper = controller.looper(id)) startLooperRename(id, looper->name);
    };
    auto then = [this, x, y, named](MidiSourceRef input) {
        Menu rows;
        rows.x     = x;
        rows.y     = y;
        rows.w     = 260.0f;
        rows.title = "and plays into";
        for (const RowModel& row : controller.view().rows)
            rows.items.push_back(
                MenuItem{row.name, [this, named, input, id = row.id] { named(controller.addLooper(input, {id})); }});
        rows.items.push_back(MenuItem{"No row yet", [this, named, input] { named(controller.addLooper(input, {})); }});
        openMenu(std::move(rows));
    };
    m.items.push_back(MenuItem{"All inputs", [then] { then(MidiSourceRef{}); }});
    for (const SourceChoice& choice : controller.view().sources)
        if (choice.ref.kind == MidiSourceRef::Kind::Device || choice.ref.kind == MidiSourceRef::Kind::Virtual)
            m.items.push_back(MenuItem{choice.label, [then, ref = choice.ref] { then(ref); }});
    openMenu(std::move(m));
}

void RackWidget::startRowRename(const std::string& id, const std::string& name) {
    renamingId = kRowRename + id;
    editText(kInputW + kPad - 6.0f, 0.0f, 200.0f, 24.0f, name, RackController::kMaxNameBytes,   // placed when the row draws
             [this, id](const std::string& text) {
                 renamingId.clear();
                 controller.renameSlot(id, text);
             });
}

void RackWidget::startLooperRename(const std::string& id, const std::string& name) {
    renamingId = "\x01loop:" + id;
    editText(kPad + 38.0f, 0.0f, 230.0f, 24.0f, name, RackController::kMaxNameBytes,   // placed when the row draws
             [this, id](const std::string& text) {
                 renamingId.clear();
                 controller.renameLooper(id, text);
             });
}

void RackWidget::openLooperTargetsMenu(const std::string& id, float x, float y) {
    const LooperRowModel* looper = nullptr;
    for (const LooperRowModel& l : controller.view().loopers)
        if (l.id == id) looper = &l;
    if (looper == nullptr) return;
    Menu m;
    m.x     = x;
    m.y     = y;
    m.w     = 260.0f;
    m.title = looper->name + " plays into";
    for (const RowModel& row : controller.view().rows) {
        const bool on = std::find(looper->targetIds.begin(), looper->targetIds.end(), row.id) != looper->targetIds.end();
        m.items.push_back(MenuItem{row.name, [this, id, row = row.id, on] { controller.setLooperTarget(id, row, !on); }, on});
    }
    if (controller.view().rows.empty()) m.items.push_back(MenuItem{"No rows yet", {}});
    openMenu(std::move(m));
}

// The looper switch: one momentary footswitch for the current looper. Tap:
// record, play, stop; hold while playing: overdub.
void RackWidget::openLooperSwitchMenu(float x, float y) {
    const RackViewModel& view = controller.view();
    Menu                 m;
    m.x     = x;
    m.y     = y;
    m.w     = 420.0f;
    m.title = view.looperSwitchLearning ? "Press the footswitch..." : "Looper footswitch (optional; the same in every song)";
    if (view.looperSwitchLearning) m.items.push_back(MenuItem{"Stop learning", [this] { controller.cancelLearn(); }});
    else
        m.items.push_back(MenuItem{view.looperSwitch.empty() ? "Learn a footswitch..." : "Learn another footswitch...",
                                   [this] { controller.learnLooperSwitch(); }});
    if (!view.looperSwitch.empty())
        m.items.push_back(MenuItem{"Remove " + view.looperSwitch + (view.looperSwitchConnected ? "" : " (not connected)"),
                                   [this] { controller.removeLooperSwitch(); }, false, true});
    // How it works, greyed: notes, not choices.
    m.items.push_back(MenuItem{"No footswitch? Click the record button at the row's left.", {}});
    m.items.push_back(MenuItem{"It works the highlighted looper; click a row to choose it.", {}});
    m.items.push_back(MenuItem{"Tap: record, then play, then stop.", {}});
    m.items.push_back(MenuItem{"Hold while playing: overdub (a momentary switch).", {}});
    openMenu(std::move(m));
}

void RackWidget::confirmRemoveSequence(const std::string& id, const std::string& name, float right, float y) {
    Menu m;
    m.w     = 260.0f;
    m.x     = std::max(8.0f, right - m.w);
    m.y     = y;
    m.title = "Remove " + name + "?";
    m.items.push_back(MenuItem{"Remove", [this, id] { controller.removeSequence(id); }, false, true});
    m.items.push_back(MenuItem{"(Shift-click the X to skip this)", {}});
    m.items.push_back(MenuItem{"Cancel", [] {}});
    openMenu(std::move(m));
}

// Learn a trigger (the next pad, key or pedal pressed), or remove one.
void RackWidget::openTriggerMenu(const SequenceRowModel& seq, float x, float y) {
    Menu m;
    m.x     = x;
    m.y     = y;
    m.w     = 340.0f;
    m.title = seq.learning ? "Press a pad, key or pedal..." : "MIDI control of " + seq.name;
    if (seq.learning) m.items.push_back(MenuItem{"Stop learning", [this] { controller.cancelLearn(); }});
    for (const auto& [action, text] : {std::pair{SequenceTrigger::Action::Toggle, "Learn Play/Stop"},
                                      {SequenceTrigger::Action::Start, "Learn Start"},
                                      {SequenceTrigger::Action::Stop, "Learn Stop"}})
        m.items.push_back(MenuItem{text, [this, id = seq.id, a = action] { controller.learnTrigger(id, a); },
                                   seq.learning && seq.learningAction == action});
    for (std::size_t i = 0; i < seq.triggers.size(); ++i)
        m.items.push_back(MenuItem{"Remove " + seq.triggers[i],
                                   [this, id = seq.id, i] { controller.removeTrigger(id, i); }, false, true});
    openMenu(std::move(m));
}

// The transport's MIDI control: learn its triggers, remove them, and start on
// first note (off, any input, or one input).
void RackWidget::openTransportMenu(float x, float y) {
    controller.refreshSources();   // devices come and go
    const TransportModel& t = controller.view().transport;
    Menu                  m;
    m.x     = x;
    m.y     = y;
    m.w     = 340.0f;
    m.title = t.learning || t.panicLearning ? "Press a pad, key or pedal..." : "Transport: MIDI control";
    if (t.learning || t.panicLearning) m.items.push_back(MenuItem{"Stop learning", [this] { controller.cancelLearn(); }});
    for (const auto& [action, text] : {std::pair{SequenceTrigger::Action::Toggle, "Learn Start/Stop"},
                                      {SequenceTrigger::Action::Start, "Learn Start"},
                                      {SequenceTrigger::Action::Stop, "Learn Stop"}})
        m.items.push_back(MenuItem{text, [this, a = action] { controller.learnTransportTrigger(a); },
                                   t.learning && t.learningAction == action});
    for (std::size_t i = 0; i < t.triggers.size(); ++i)
        m.items.push_back(MenuItem{"Remove " + t.triggers[i], [this, i] { controller.removeTransportTrigger(i); },
                                   false, true});
    m.items.push_back(MenuItem{"Start on first note: off", [this] { controller.setStartOnNote(false); },
                               t.startOnNote.empty()});
    for (const SourceChoice& choice : controller.view().sources) {
        if (choice.ref.kind == MidiSourceRef::Kind::Sequence) continue;
        const std::string label = choice.ref.kind == MidiSourceRef::Kind::All ? "any input" : choice.label;
        m.items.push_back(MenuItem{"Start on first note: " + label,
                                   [this, ref = choice.ref] { controller.setStartOnNote(true, ref); },
                                   !t.startOnNote.empty() && t.startOnNote == choice.label});
    }
    // Panic's control (docs/panic.md): in the rig, the same in every song.
    m.items.push_back(MenuItem{"Learn Panic (all songs)", [this] { controller.learnPanic(); }, t.panicLearning});
    if (!t.panicControl.empty())
        m.items.push_back(MenuItem{"Remove Panic: " + t.panicControl + (t.panicConnected ? "" : " (not connected)"),
                                   [this] { controller.removePanic(); }, false, true});
    openMenu(std::move(m));
}

// --- the rack file: New, Open, Save, Save As, and quitting --------------------------------

void RackWidget::openFileMenu(float x, float y) {
    const bool savingOff = controller.savingOff();
    Menu       m;
    m.x     = x;
    m.y     = y;
    m.w     = 260.0f;
    m.title = controller.setPath().empty() ? "Untitled set" : controller.setPath();
    const std::string cmd = std::string(ui::kCommandName) + "-";
    m.items.push_back(MenuItem{"New set           " + cmd + "N", [this] { fileAction(FileAction::New); }});
    m.items.push_back(MenuItem{"Open...           " + cmd + "O", [this] { fileAction(FileAction::Open); }});
    m.items.push_back(MenuItem{"Save              " + cmd + "S",
                               savingOff ? std::function<void()>{} : [this] { fileAction(FileAction::Save); }});
    m.items.push_back(MenuItem{"Save As...",
                               savingOff ? std::function<void()>{} : [this] { fileAction(FileAction::SaveAs); }});
    // Songs (docs/documents.md): a copy of this one, or a rack from elsewhere copied in.
    m.items.push_back(MenuItem{"New song (a copy of this one)", [this] { switchSong([this] { controller.newSong(); }); }});
    m.items.push_back(MenuItem{"Import a rack...", [this] {
                                   if (chooseFile)
                                       chooseFile(Choose::Rack, "Import a rack into this set (choose its .rack folder)",
                                                  startFolder(), "",
                                                  [this](const std::string& path) { controller.importRack(path); });
                               }});
    m.items.push_back(MenuItem{controller.checkingSetlist() ? "Check set (checking...)" : "Check set",
                               [this] { controller.checkSetlist(); }});
    m.items.push_back(MenuItem{"Set settings...", [this, x, y] { openSwitchMenu(x, y); }});
    m.items.push_back(MenuItem{"Control Links...  " + cmd + "L", [this] { openLinksList(); }});
    m.items.push_back(MenuItem{"Help", [this] { openHelp(); }});
    m.items.push_back(MenuItem{"About StageHand", [this] { openAbout(); }});
    openMenu(std::move(m));
}

// About StageHand: the name, the version (STAGEHAND_VERSION_DISPLAY, from
// CMakeLists.txt: a dev build shows its commit) and the links, as a page in a
// help window (uw-core's AboutPage). The logo is the toolbar's, built in, so
// it shows even where help/ isn't installed.
void RackWidget::openAbout() {
    const std::string page = uw::help::aboutPage(
        {"StageHand", STAGEHAND_VERSION_DISPLAY,
         "Live-performance host for CLAP plugins, with MIDI 1.0 and MIDI 2.0 both first-class.",
         "https://github.com/erickampman/StageHand"});
    aboutWindow.setInitialSize(460, 340);
    aboutWindow.open(*this, "About StageHand", reinterpret_cast<const uchar*>(page.data()),
                     static_cast<uint>(page.size()), {{"Unlikelyware.png", kBrandLogo, kBrandLogoSize}});
}

// The help page: help/help.md, which the build puts beside the executable on
// Linux (and `cmake --install` in share/stagehand/help, beside bin) and in the
// bundle's Resources on the Mac, with the logo it shows, in a window of
// StageHand's own (uw-core's HelpWindow): no browser and no server. A missing
// page is said in the status bar.
void RackWidget::openHelp() {
    namespace fs = std::filesystem;
    if (helpPage.empty()) {
        std::error_code ec;
#ifdef __APPLE__
        char     buffer[4096];
        uint32_t size = sizeof buffer;
        const fs::path self = _NSGetExecutablePath(buffer, &size) == 0 ? fs::path(buffer) : fs::path();
        const fs::path page = fs::weakly_canonical(self, ec).parent_path() / "../Resources/help/help.md";
#else
        const fs::path self = fs::read_symlink("/proc/self/exe", ec);
        fs::path       page = self.parent_path() / "help/help.md";
        if (!fs::exists(page, ec)) page = self.parent_path() / "../share/stagehand/help/help.md";
#endif
        auto read = [](const fs::path& path) {
            std::ifstream      in(path, std::ios::binary);
            std::ostringstream out;
            out << in.rdbuf();
            return out.str();
        };
        if (!self.empty() && fs::exists(page, ec)) {
            helpPage = read(page);
            helpLogo = read(page.parent_path() / "Unlikelyware.png");
        }
        if (helpPage.empty()) {
            showNotice("The help page isn't installed (help/help.md beside the app)", ui::nowSeconds());
            return;
        }
    }
    helpWindow.open(*this, "StageHand Help", reinterpret_cast<const uchar*>(helpPage.data()),
                    static_cast<uint>(helpPage.size()),
                    {{"Unlikelyware.png", reinterpret_cast<const uchar*>(helpLogo.data()),
                      static_cast<uint>(helpLogo.size())}});
}

// How a song switch behaves (docs/setlists.md, section 5): one choice ticked
// in each group; a click changes it and the menu stays open on the new state.
void RackWidget::openSwitchMenu(float x, float y) {
    const SwitchSettings s = controller.view().setlist.switching;
    Menu                 m;
    m.x     = x;
    m.y     = y;
    m.w     = 330.0f;
    m.title = "Switching songs (this setlist)";
    auto choice = [&](const char* text, bool checked, SwitchSettings changed) {
        m.items.push_back(MenuItem{std::string("   ") + text, [this, changed, x, y] {
                                       controller.setSwitchSettings(changed);
                                       openSwitchMenu(x, y);
                                   },
                                   checked});
    };
    using S = SwitchSettings;
    S next = s;
    m.items.push_back(MenuItem{"The transport", {}});
    next.transport = S::Transport::Keep;
    choice("keeps running (medleys)", s.transport == S::Transport::Keep, next);
    next.transport = S::Transport::Stop;
    choice("stops: the song starts from bar 1", s.transport == S::Transport::Stop, next);
    next = s;
    m.items.push_back(MenuItem{"A switch happens", {}});
    next.when = S::When::NextBar;
    choice("at the next bar (while it runs)", s.when == S::When::NextBar, next);
    next.when = S::When::Now;
    choice("at once (as soon as it's ready)", s.when == S::When::Now, next);
    next = s;
    m.items.push_back(MenuItem{"The old song", {}});
    next.oldRack = S::OldRack::RingOut;
    choice("rings out", s.oldRack == S::OldRack::RingOut, next);
    next.oldRack = S::OldRack::Cut;
    choice("is cut (its notes end, faded)", s.oldRack == S::OldRack::Cut, next);
    openMenu(std::move(m));
}

// New, Open and Quit would lose the set's unsaved changes: ask first.
void RackWidget::fileAction(FileAction action) {
    closeMenu();
    if (action == FileAction::Save && !controller.setPath().empty()) {
        controller.save();
        return;
    }
    if (action == FileAction::Save || action == FileAction::SaveAs) {
        saveAsThen({});
        return;
    }
    if (!controller.unsavedChanges()) {
        proceed(action);
        return;
    }
    keepChangesThen([this, action] { proceed(action); }, action == FileAction::Quit);
}

void RackWidget::openDocument(const std::string& path) {
    replaceSetThen([this, path] { controller.openSet(path); });
}

void RackWidget::keepChangesThen(std::function<void()> then, bool quitting) {
    Menu m;
    m.x     = width() / 2 - 150.0f;
    m.y     = topH() + 20.0f;
    m.w     = 300.0f;
    m.title = "Keep the changes to " + controller.view().setlist.name + "?";
    if (controller.setPath().empty())
        m.items.push_back(MenuItem{"Save As...", [this, then] { saveAsThen(then); }});
    else
        m.items.push_back(MenuItem{"Save", [this, then] {
                                       if (controller.save() && then) then();
                                   }});
    m.items.push_back(MenuItem{quitting ? "Quit without saving" : "Discard the changes", [this, then, quitting] {
                                   if (quitting) controller.discardChanges();
                                   if (then) then();
                               },
                               false, true});
    m.items.push_back(MenuItem{"Cancel", [] {}});
    openMenu(std::move(m));
}

void RackWidget::proceed(FileAction action) {
    switch (action) {
        case FileAction::New: controller.newSet(); break;
        case FileAction::Open:
            if (chooseFile)
                chooseFile(Choose::Set, "Open a set", startFolder(), "",
                           [this](const std::string& path) { controller.openSet(path); });
            break;
        case FileAction::Quit: controller.quit(); break;
        case FileAction::Save:
        case FileAction::SaveAs: break;   // handled by fileAction()
    }
}

// Save As, then `then` once it's saved. An existing set is replaced only
// after asking.
void RackWidget::saveAsThen(std::function<void()> then, const std::string& title) {
    if (!chooseFile) return;
    const std::string name = controller.view().setlist.name + ".setlist";
    chooseFile(Choose::Save, title, startFolder(), name, [this, then](const std::string& path) {
        const RackController::SaveAsResult result = controller.saveAs(path);
        if (result == RackController::SaveAsResult::Saved) {
            if (then) then();
            return;
        }
        if (result != RackController::SaveAsResult::NeedsReplace) return;
        Menu m;
        m.x     = width() / 2 - 170.0f;
        m.y     = topH() + 20.0f;
        m.w     = 340.0f;
        m.title = "Replace the existing set " + std::filesystem::path(setPathOf(path)).filename().string() + "?";
        m.items.push_back(MenuItem{"Replace it", [this, path, then] {
                                       if (controller.saveAs(path, true) == RackController::SaveAsResult::Saved && then)
                                           then();
                                   },
                                   false, true});
        m.items.push_back(MenuItem{"Cancel", [] {}});
        openMenu(std::move(m));
    });
}

std::string RackWidget::startFolder() const {
    namespace fs = std::filesystem;
    if (!controller.setPath().empty()) return fs::path(controller.setPath()).parent_path().string();
    const char* const home = std::getenv("HOME");
    if (home == nullptr) return "/";
    std::error_code ec;
    const fs::path  racks = fs::path(home) / "Racks";
    return fs::is_directory(racks, ec) ? racks.string() : std::string(home);
}

// Another rack replaced this one: nothing open refers to it any more.
void RackWidget::rackReplaced() {
    closeMenu();
    dismissOverlays();
    drag    = nullptr;
    dragEnd = nullptr;
    scrollY = dockScroll = 0;
}

// Type a sequence's name over its row's name (Enter keeps it, Escape doesn't).
void RackWidget::startRename(const std::string& id, const std::string& name) {
    renamingId = id;
    editText(kPad + 38.0f, 0.0f, 212.0f, 24.0f, name, RackController::kMaxNameBytes,   // placed when the row draws
             [this, id](const std::string& text) {
                 renamingId.clear();
                 controller.renameSequence(id, text);
             });
}

// --- menus ---------------------------------------------------------------------------

void RackWidget::openSourceMenu(const RowModel& row, float x, float y) {
    controller.refreshSources();   // devices come and go
    Menu m;
    m.x     = x;
    m.y     = y;
    m.w     = 300.0f;
    m.title = "MIDI source for " + row.name;
    for (const SourceChoice& choice : controller.view().sources) {
        std::string text = choice.label;
        // A virtual input's label already says its protocol.
        if (choice.protocol != SourceProtocol::Mixed && choice.ref.kind != MidiSourceRef::Kind::Virtual)
            text += std::string("   (") + protocolText(choice.protocol) + ")";
        m.items.push_back(MenuItem{text, [this, id = row.id, ref = choice.ref] { controller.setSource(id, ref); },
                                   sameSource(choice.ref, row.source), false});
    }
    openMenu(std::move(m));
}

void RackWidget::confirmRemoveRow(const std::string& id, const std::string& name, float right, float y) {
    Menu m;
    m.w     = 260.0f;
    m.x     = std::max(8.0f, right - m.w);
    m.y     = y;
    m.title = "Remove " + name + "?";
    m.items.push_back(MenuItem{"Remove", [this, id] { removeRow(id); }, false, true});
    m.items.push_back(MenuItem{"(Shift-click the X to skip this)", {}});
    m.items.push_back(MenuItem{"Cancel", [] {}});
    openMenu(std::move(m));
}

void RackWidget::removeRow(const std::string& id) {
    if (filterId == id) filterId.clear();
    controller.removeSlot(id);
}

// Which backend output pair the row plays into.
void RackWidget::openOutputMenu(const RowModel& row, float x, float y) {
    Menu m;
    m.w     = 180.0f;
    m.x     = std::min(x, width() - m.w - 8.0f);
    m.y     = y;
    m.title = row.name + " plays into";
    const std::uint32_t outputs = controller.view().status.outputs;
    for (std::uint32_t o = 0; o + 1 < outputs; o += 2)
        m.items.push_back(MenuItem{"Output " + std::to_string(o + 1) + "-" + std::to_string(o + 2),
                                   [this, id = row.id, o] { controller.setFirstOutput(id, o); }, row.firstOutput == o});
    openMenu(std::move(m));
}

void RackWidget::openAddMenu(float x, float y, bool instrumentsOnly) {
    openPluginMenu(
        x, y, instrumentsOnly ? "Add an instrument" : "Add a plugin (added at the bottom)",
        [this](const PluginDescriptor& plugin) {
            controller.addPlugin(plugin, controller.view().rows.size());
            scrollY = 1e9f;   // show the new row (clamped when drawn)
        },
        {}, instrumentsOnly);
}

// The row keeps everything but its plugin, which starts from its defaults
// (Session::replacePlugin). Its own plugin is ticked, and not chosen again.
void RackWidget::openReplaceMenu(const RowModel& row, float x, float y) {
    openPluginMenu(
        x, y, "Replace " + row.name + "'s plugin",
        [this, id = row.id](const PluginDescriptor& plugin) { controller.replacePlugin(id, plugin); }, {}, true,
        row.pluginId);
}

void RackWidget::openPluginMenu(float x, float y, const std::string& title,
                                std::function<void(const PluginDescriptor&)> chosen, const std::string& none,
                                bool instrumentsOnly, const std::string& current) {
    Menu m;
    m.x     = x;
    m.y     = y;
    m.w     = 360.0f;
    m.title = title;
    if (!none.empty()) m.items.push_back(MenuItem{none, [chosen] { chosen(PluginDescriptor{}); }, false, false});

    // Instruments first, then other plugins (note effects), each by name. Audio
    // effects are listed after them, greyed: they go in a row's FX, after its
    // instrument, or on the rig's buses (docs/rig.md).
    std::vector<PluginDescriptor> plugins = controller.availablePlugins();   // scans once; may take a moment
    std::stable_sort(plugins.begin(), plugins.end(), [](const PluginDescriptor& a, const PluginDescriptor& b) {
        return a.name < b.name;
    });
    auto text = [](const PluginDescriptor& p) { return p.name + (p.vendor.empty() ? "" : "  -  " + p.vendor); };
    auto section = [&](PluginKind kind, const std::string& heading, bool usable) {
        bool headed = false;
        for (const PluginDescriptor& plugin : plugins) {
            if (plugin.kind != kind) continue;
            if (!headed) m.items.push_back(MenuItem{heading, {}, false, false});
            headed = true;
            const bool ticked = !current.empty() && plugin.id == current;
            m.items.push_back(MenuItem{"   " + text(plugin),
                                       usable && !ticked ? std::function<void()>{[chosen, plugin] { chosen(plugin); }}
                                                         : std::function<void()>{},
                                       ticked, false});
        }
    };
    section(PluginKind::Instrument, "Instruments", true);
    if (!instrumentsOnly) {
        section(PluginKind::Other, "Other (note effects): add one from a row's MIDI FX", false);
        section(PluginKind::Effect, "Effects: add one from a row's FX, or on a bus", false);
    }
    if (m.items.empty()) m.items.push_back(MenuItem{instrumentsOnly ? "No CLAP instruments found" : "No CLAP plugins found", {}, false, false});
    openMenu(std::move(m));
}

void RackWidget::fxDropdown(const RowModel& row, bool audio, float x, float y, float w, float h, const char* empty) {
    const std::vector<EffectModel>& effects = audio ? row.audioEffects : row.midiEffects;
    const bool  missing = std::any_of(effects.begin(), effects.end(), [](const EffectModel& e) { return !e.problem.empty(); });
    std::string text    = empty;
    UiColor     ink     = kDim;
    if (!effects.empty()) {
        text = effects[0].name;
        if (effects.size() > 1) text += " +" + std::to_string(effects.size() - 1);
        const bool allBypassed = std::all_of(effects.begin(), effects.end(), [](const EffectModel& e) { return e.bypassed; });
        ink = missing ? kRed : allBypassed ? kDim : kText;
    }
    // One effect with an editor: its own editor button, as the row's plugin has.
    const bool  oneEditor = effects.size() == 1 && effects[0].hasEditor;
    const float editW     = 24.0f;
    const float boxW      = oneEditor ? w - editW - 4.0f : w;
    dropdown(x, y, boxW, h, text, ink, 13.0f);
    region(x, y - 2.0f, boxW, h + 4.0f, [this, row, audio, x, y, h](const Press&) { openFxMenu(row, audio, x, y + h + 2.0f); });
    if (!oneEditor) return;
    button(x + boxW + 4.0f, y, editW, h, "E", effects[0].editorOpen, true, kAccent);
    region(x + boxW + 4.0f, y - 2.0f, editW, h + 4.0f, [this, id = row.id, audio, effect = effects[0].id](const Press&) {
        const RowModel* now = rowById(id);
        if (now == nullptr) return;
        const std::vector<EffectModel>& list = audio ? now->audioEffects : now->midiEffects;
        if (list.empty() || list[0].id != effect) return;
        list[0].editorOpen ? controller.closeEffectEditor(id, effect) : controller.openEffectEditor(id, effect);
    });
}

void RackWidget::openFxMenu(const RowModel& row, bool audio, float x, float y) {
    const std::vector<EffectModel>& effects = audio ? row.audioEffects : row.midiEffects;
    const char* const               kind    = audio ? "audio" : "MIDI";
    Menu m;
    m.w     = 260.0f;
    m.x     = std::min(x, width() - m.w - 8.0f);
    m.y     = y;
    m.title = row.name + ": " + kind + " effects, in order";
    const std::string id = row.id;
    for (std::size_t e = 0; e < effects.size(); ++e) {
        const EffectModel& effect = effects[e];
        const std::string  fx     = effect.id;
        m.items.push_back(MenuItem{std::to_string(e + 1) + ". " + effect.name +
                                       (effect.problem.empty() ? "" : " (not loaded: passed by)"),
                                   {}, false, false, !effect.problem.empty()});
        m.items.push_back(MenuItem{"     Editor",
                                   effect.hasEditor ? std::function<void()>{[this, id, fx, open = effect.editorOpen] {
                                       open ? controller.closeEffectEditor(id, fx) : controller.openEffectEditor(id, fx);
                                   }}
                                                    : std::function<void()>{},
                                   effect.editorOpen, false});
        if (effect.problem.empty())
            m.items.push_back(MenuItem{"     Bypass", [this, id, fx, audio, on = effect.bypassed] {
                                           audio ? controller.setAudioEffectBypassed(id, fx, !on)
                                                 : controller.setMidiEffectBypassed(id, fx, !on);
                                       },
                                       effect.bypassed, false});
        if (e > 0)
            m.items.push_back(MenuItem{"     Move up", [this, id, fx, audio] {
                                           audio ? controller.moveAudioEffect(id, fx, -1) : controller.moveMidiEffect(id, fx, -1);
                                       }, false, false});
        if (e + 1 < effects.size())
            m.items.push_back(MenuItem{"     Move down", [this, id, fx, audio] {
                                           audio ? controller.moveAudioEffect(id, fx, 1) : controller.moveMidiEffect(id, fx, 1);
                                       }, false, false});
        m.items.push_back(MenuItem{"     Remove", [this, id, fx, audio] {
                                       audio ? controller.removeAudioEffect(id, fx) : controller.removeMidiEffect(id, fx);
                                   }, false, true});
    }
    if (row.state == RowState::Placeholder)
        m.items.push_back(MenuItem{std::string("Add ") + (audio ? "an audio" : "a MIDI") + " effect (the row's plugin isn't loaded)",
                                   {}, false, false});
    else
        m.items.push_back(MenuItem{std::string("Add ") + (audio ? "an audio" : "a MIDI") + " effect...",
                                   [this, id, audio, x, y] { openAddEffectMenu(id, audio, x, y); }, false, false});
    openMenu(std::move(m));
}

void RackWidget::openAddEffectMenu(const std::string& rowId, bool audio, float x, float y) {
    Menu m;
    m.w     = 360.0f;
    m.x     = std::min(x, width() - m.w - 8.0f);
    m.y     = y;
    const RowModel* row = rowById(rowId);
    m.title = std::string("Add ") + (audio ? "an audio" : "a MIDI") + " effect" +
              (row != nullptr ? " to " + row->name : std::string{}) + " (after the others)";
    std::vector<PluginDescriptor> plugins = controller.availablePlugins();   // scans once; may take a moment
    std::stable_sort(plugins.begin(), plugins.end(), [](const PluginDescriptor& a, const PluginDescriptor& b) {
        return a.name < b.name;
    });
    const PluginKind wanted = audio ? PluginKind::Effect : PluginKind::Other;
    for (const PluginDescriptor& plugin : plugins) {
        if (plugin.kind != wanted) continue;
        m.items.push_back(MenuItem{plugin.name + (plugin.vendor.empty() ? "" : "  -  " + plugin.vendor),
                                   [this, rowId, plugin, audio] {
                                       audio ? controller.addAudioEffect(rowId, plugin) : controller.addMidiEffect(rowId, plugin);
                                   },
                                   false, false});
    }
    if (m.items.empty())
        m.items.push_back(MenuItem{audio ? "No CLAP audio effects found" : "No CLAP note effects found", {}, false, false});
    openMenu(std::move(m));
}

void RackWidget::openTargetsMenu(const std::string& seqId, float x, float y) {
    const Sequence* seq = controller.sequence(seqId);
    if (seq == nullptr) return;
    Menu m;
    m.x     = x;
    m.y     = y;
    m.w     = 300.0f;
    m.title = seq->name + " plays into";
    for (const RowModel& row : controller.view().rows) {   // ticked: playing into it; a click toggles
        const bool on = std::find(seq->targets.begin(), seq->targets.end(), row.id) != seq->targets.end();
        m.items.push_back(MenuItem{row.name, [this, seqId, rowId = row.id, on] {
                                       controller.setSequenceTarget(seqId, rowId, !on);
                                   },
                                   on, false});
    }
    m.items.push_back(MenuItem{"New row...", [this, seqId, x, y] {
                                   openPluginMenu(x, y, "New row for this sequence", [this, seqId](const PluginDescriptor& plugin) {
                                       if (!controller.addRowForSequence(seqId, plugin).empty()) scrollY = 1e9f;
                                   });
                               },
                               false, false});
    openMenu(std::move(m));
}

void RackWidget::newSequence(MidiProtocol protocol, float x, float y) {
    // Create it playing into `row` ("" = nowhere yet), or into a new row for
    // `plugin`; then show it and name it straight away (Enter keeps "Sequence N").
    auto create = [this, protocol](const std::string& row, const PluginDescriptor* plugin) {
        const std::string id = controller.addSequence(protocol, row);
        if (plugin != nullptr && !plugin->id.empty() && !controller.addRowForSequence(id, *plugin).empty())
            scrollY = 1e9f;   // show the new row too
        dockScroll = 1e9f;    // show the new sequence (clamped when drawn)
        if (const Sequence* seq = controller.sequence(id)) startRename(id, seq->name);
    };
    auto choosePlugin = [this, x, y, create](const std::string& title) {
        openPluginMenu(x, y, title, [create](const PluginDescriptor& plugin) { create({}, &plugin); },
                       "No instrument for now");
    };
    if (controller.view().rows.empty()) {   // nothing to play into: choose an instrument first
        choosePlugin("New sequence: choose an instrument for it");
        return;
    }
    Menu m;
    m.x     = x;
    m.y     = y;
    m.w     = 300.0f;
    m.title = "New sequence plays into";
    for (const RowModel& row : controller.view().rows)
        m.items.push_back(MenuItem{row.name, [create, rowId = row.id] { create(rowId, nullptr); }, false, false});
    m.items.push_back(MenuItem{"New row...", [choosePlugin] { choosePlugin("New sequence: choose an instrument for it"); },
                               false, false});
    m.items.push_back(MenuItem{"No row for now", [create] { create({}, nullptr); }, false, false});
    openMenu(std::move(m));
}

// --- control links (docs/controls.md, sections 8 to 10) --------------------------------------

bool RackWidget::linkAt(const ControlLinkTarget& t, const std::vector<std::string>& rows, const LinkPlace& place) {
    using Kind = ControlLinkTarget::Kind;
    switch (place.kind) {
        case LinkPlace::Kind::Row:    return std::find(rows.begin(), rows.end(), place.row) != rows.end();
        case LinkPlace::Kind::Effect: return t.kind == Kind::Parameter && t.bus == place.bus && t.effect == place.effect;
        case LinkPlace::Kind::Return: return t.kind == Kind::Return && t.bus == place.bus;
        case LinkPlace::Kind::Master: return t.kind == Kind::Master;
    }
    return false;
}

std::string RackWidget::placeName(const LinkPlace& place) const {
    const std::string bus = place.bus == 1 ? "B" : "A";
    switch (place.kind) {
        case LinkPlace::Kind::Row: {
            const RowModel* row = rowById(place.row);
            return row != nullptr ? row->name : place.row;
        }
        case LinkPlace::Kind::Effect: return "Bus " + bus + " effect " + std::to_string(place.effect + 1);
        case LinkPlace::Kind::Return: return "Bus " + bus + " return";
        case LinkPlace::Kind::Master: return "the master";
    }
    return {};
}

namespace {

// A target's value as the dialog and menu show it: a level in dB, a stepped
// parameter's step, else where it is in the parameter's range.
std::string linkValueText(const ControlLinkTargetModel& t, double value) {
    char text[32];
    if (t.target.kind != ControlLinkTarget::Kind::Parameter) {
        if (value <= kMinDb) return "off";
        std::snprintf(text, sizeof text, "%+.1f dB", value);
    } else if (t.stepped) {
        std::snprintf(text, sizeof text, "%.0f", value);
    } else {
        const double span = t.maxValue - t.minValue;
        std::snprintf(text, sizeof text, "%.0f%%", span > 0.0 ? (value - t.minValue) / span * 100.0 : 0.0);
    }
    return text;
}

// Where `value` is along a target's range bar (0 to 1).
float linkPos(const ControlLinkTargetModel& t, double value) {
    const double span = t.maxValue - t.minValue;
    return span > 0.0 ? static_cast<float>(std::clamp((value - t.minValue) / span, 0.0, 1.0)) : 0.0f;
}

// What the control at `travel` sets the target to, as the engine maps it.
double linkMapped(const ControlLinkTargetModel& t, double travel) {
    CompiledControlLink::Target m;
    m.bottom  = t.target.bottom;
    m.top     = t.target.top;
    m.curve   = t.target.curve;
    m.stepped = t.stepped;
    return m.map(travel);
}

// Controller numbers a link can listen to, with their usual names. Not bank
// select (0, 32), data entry (6, 38), the (N)RPN numbers (96 to 101) or the
// channel mode messages (120 up): those mean something else to every synth.
bool linkableController(int n) {
    return n != 0 && n != 32 && n != 6 && n != 38 && !(n >= 96 && n <= 101) && n < 120;
}

const char* controllerName(int n) {
    switch (n) {
        case 1:  return "Mod wheel";
        case 2:  return "Breath";
        case 4:  return "Foot pedal";
        case 5:  return "Portamento time";
        case 7:  return "Volume";
        case 8:  return "Balance";
        case 10: return "Pan";
        case 11: return "Expression";
        case 12: return "Effect 1";
        case 13: return "Effect 2";
        case 64: return "Sustain pedal";
        case 65: return "Portamento";
        case 66: return "Sostenuto";
        case 67: return "Soft pedal";
        case 68: return "Legato";
        case 69: return "Hold 2";
        case 71: return "Resonance";
        case 72: return "Release";
        case 73: return "Attack";
        case 74: return "Brightness (cutoff)";
        case 75: return "Decay";
        case 76: return "Vibrato rate";
        case 77: return "Vibrato depth";
        case 78: return "Vibrato delay";
        case 84: return "Portamento control";
        case 91: return "Reverb";
        case 92: return "Tremolo";
        case 93: return "Chorus";
        case 94: return "Detune";
        case 95: return "Phaser";
        default: return "";
    }
}

std::string controllerText(int n) {
    const std::string name = controllerName(n);
    return "CC " + std::to_string(n) + (name.empty() ? "" : "  " + name);
}

const char* curveText(ControlCurve curve) {
    return curve == ControlCurve::SlowStart ? "Slow start" : curve == ControlCurve::FastStart ? "Fast start" : "Linear";
}

} // namespace

void RackWidget::linkButton(const LinkPlace& place, float x, float y, float w, float h) {
    const RackViewModel& view = controller.view();
    bool linked = false, unconnected = false, learning = false;
    for (const ControlLinkModel& link : view.controlLinks) {
        const bool here = std::any_of(link.targets.begin(), link.targets.end(), [&](const ControlLinkTargetModel& t) {
            return linkAt(t.target, t.rows, place);
        });
        if (!here) continue;
        linked      = true;
        unconnected = unconnected || !link.connected;
        learning    = learning || link.learning;
    }
    if (view.controlLinkLearning) {
        const ControlLinkTarget& t = view.controlLinkLearnTarget;
        learning = learning || linkAt(t, t.row.empty() ? std::vector<std::string>{} : std::vector{t.row}, place);
    }
    const bool blinkOn = std::fmod(ui::nowSeconds(), 0.5) < 0.25;
    midiButton(x, y, w, h, learning ? blinkOn : linked, learning || unconnected ? kAmber : kAccent);
    region(x, y, w, h, [this, place, x, y, h](const Press&) { openLinksMenu(place, x, y + h + 2.0f); });
}

// Learn one (from the list, or a level), then a line per link acting here
// (choose one to open it), then Remove lines. A row's links are this song's
// when learned, the rig's levels' and effects' all songs'; the dialog changes it.
void RackWidget::openLinksMenu(const LinkPlace& place, float x, float y) {
    using Kind               = ControlLinkTarget::Kind;
    const RackViewModel& view = controller.view();
    const ControlScope   scope = place.kind == LinkPlace::Kind::Row ? ControlScope::Song : ControlScope::AllSongs;
    Menu                 m;
    m.x     = x;
    m.y     = y;
    m.w     = 440.0f;
    m.title = "Control Links: " + placeName(place);
    if (view.controlLinkLearning) m.items.push_back(MenuItem{"Stop learning", [this] { controller.cancelLearn(); }});

    auto learnParameter = [this, place, scope, x, y](std::vector<RackController::ParameterChoice> params) {
        openParameterMenu(params, "Control Link: which parameter of " + placeName(place) + "?", x, y, false,
                          [this, place, scope](std::uint32_t id) {
                              ControlLinkTarget t;
                              t.row    = place.row;
                              t.bus    = place.bus;
                              t.effect = place.effect;
                              t.param  = id;
                              controller.learnControlLink(t, scope);
                          });
    };
    auto learnLevel = [this, place, scope](Kind kind, int bus) {
        return [this, place, scope, kind, bus] {
            ControlLinkTarget t;
            t.kind = kind;
            t.row  = place.row;
            t.bus  = bus;
            controller.learnControlLink(t, scope);
        };
    };
    // Learn from the editor: touch a knob in the plugin's window, then move the hardware.
    auto fromEditor = [this, place, scope] {
        ControlLinkTarget t;
        t.row    = place.row;
        t.bus    = place.bus;
        t.effect = place.effect;
        controller.learnControlLinkFromEditor(t, scope);
    };
    // Made, not learned: what it drives (a parameter, or a level), then its controller from a list.
    auto make = [this, place, scope, x, y](std::vector<RackController::ParameterChoice> params, bool levels) {
        Menu pick;
        pick.x      = x;
        pick.y      = y;
        pick.w      = 360.0f;
        pick.title  = "Control Link: what of " + placeName(place) + " will it drive?";
        pick.search = true;
        auto choose = [this, scope, x, y](ControlLinkTarget t) { return [this, t, scope, x, y] { makeLinkFor(t, scope, x, y, false); }; };
        ControlLinkTarget base;
        base.row    = place.row;
        base.bus    = place.bus;
        base.effect = place.effect;
        if (levels) {
            ControlLinkTarget gain = base;
            gain.kind              = Kind::Gain;
            pick.items.push_back(MenuItem{"The row's gain", choose(gain)});
            if (controller.view().rig.loaded)
                for (int bus = 0; bus < static_cast<int>(kRigBuses); ++bus) {
                    ControlLinkTarget send = base;
                    send.kind              = Kind::Send;
                    send.bus               = bus;
                    pick.items.push_back(MenuItem{bus == 0 ? "The row's send A" : "The row's send B", choose(send)});
                }
        }
        for (const RackController::ParameterChoice& p : params) {
            ControlLinkTarget t = base;
            t.param             = p.id;
            pick.items.push_back(MenuItem{p.name, choose(t)});
        }
        if (pick.items.empty()) pick.items.push_back(MenuItem{"No parameters to link", {}});
        openMenu(std::move(pick));
    };
    switch (place.kind) {
        case LinkPlace::Kind::Row:
            m.items.push_back(MenuItem{"Learn a Control Link from the editor...", fromEditor});
            m.items.push_back(MenuItem{"Learn a Control Link from the list...",
                                       [this, learnParameter, id = place.row] { learnParameter(controller.rowParameters(id)); }});
            m.items.push_back(MenuItem{"Learn the row's gain", learnLevel(Kind::Gain, -1)});
            if (view.rig.loaded) {
                m.items.push_back(MenuItem{"Learn the row's send A", learnLevel(Kind::Send, 0)});
                m.items.push_back(MenuItem{"Learn the row's send B", learnLevel(Kind::Send, 1)});
            }
            m.items.push_back(MenuItem{"Make a Control Link, choosing its controller...",
                                       [make, this, id = place.row] { make(controller.rowParameters(id), true); }});
            break;
        case LinkPlace::Kind::Effect:
            m.items.push_back(MenuItem{"Learn a Control Link from the editor...", fromEditor});
            m.items.push_back(MenuItem{"Learn a Control Link from the list...", [this, learnParameter, place] {
                                           learnParameter(controller.effectParameters(static_cast<std::size_t>(place.bus),
                                                                                      static_cast<std::size_t>(place.effect)));
                                       }});
            m.items.push_back(MenuItem{"Make a Control Link, choosing its controller...", [make, this, place] {
                                           make(controller.effectParameters(static_cast<std::size_t>(place.bus),
                                                                            static_cast<std::size_t>(place.effect)),
                                                false);
                                       }});
            break;
        case LinkPlace::Kind::Return:
        case LinkPlace::Kind::Master: {
            const bool        isReturn = place.kind == LinkPlace::Kind::Return;
            ControlLinkTarget level;
            level.kind = isReturn ? Kind::Return : Kind::Master;
            level.bus  = isReturn ? place.bus : -1;
            m.items.push_back(MenuItem{"Learn a Control Link for " + placeName(place),
                                       learnLevel(level.kind, level.bus)});
            m.items.push_back(MenuItem{"Make one for " + placeName(place) + ", choosing its controller...",
                                       [this, level, scope, x, y] { makeLinkFor(level, scope, x, y, false); }});
            break;
        }
    }

    // "KeyLab 88, CC 74, ch 1 -> Cutoff 30-80%, pick-up": as much as fits.
    std::vector<MenuItem> removes;
    for (const ControlLinkModel& link : view.controlLinks) {
        std::string targets;
        std::size_t elsewhere = 0;
        bool        waiting   = false;
        std::vector<std::size_t> here;
        for (std::size_t j = 0; j < link.targets.size(); ++j) {
            const ControlLinkTargetModel& t = link.targets[j];
            waiting                         = waiting || t.waiting;
            if (!linkAt(t.target, t.rows, place)) {
                ++elsewhere;
                continue;
            }
            here.push_back(j);
            std::string name = t.text;
            if (t.target.kind == Kind::Parameter) name = t.target.paramName.empty() ? t.text : t.target.paramName;
            else if (place.kind == LinkPlace::Kind::Row) name = t.target.kind == Kind::Gain ? "gain" : t.target.bus == 1 ? "send B" : "send A";
            targets += (targets.empty() ? "" : ", ") + name + " " + linkValueText(t, t.target.bottom) + " to " +
                       linkValueText(t, t.target.top);
        }
        if (here.empty()) continue;
        if (elsewhere != 0) targets += " + " + std::to_string(elsewhere) + " more";
        std::string text = link.control + " \xE2\x86\x92 " + targets + (link.pickUp ? ", pick-up" : ", jump");
        if (link.scope == ControlScope::AllSongs) text += ", all songs";
        if (link.overridden) text += " (overridden)";
        if (!link.connected) text += " (not connected)";
        else if (waiting) text += "  waiting for pick-up";
        MenuItem open{text, [this, scope = link.scope, index = link.index] { openLink(scope, index); }};
        open.warn = !link.connected || waiting;
        m.items.push_back(std::move(open));
        // Remove takes what acts here; a macro keeps its other targets.
        ControlLinkSetup kept = link.setup();
        for (auto j = here.rbegin(); j != here.rend(); ++j) kept.targets.erase(kept.targets.begin() + static_cast<std::ptrdiff_t>(*j));
        removes.push_back(MenuItem{"Remove " + link.control + " \xE2\x86\x92 " + targets,
                                   [this, scope = link.scope, index = link.index, kept] {
                                       controller.setControlLink(scope, index, kept);   // none left: removed
                                   },
                                   false, true});
    }
    for (MenuItem& item : removes) m.items.push_back(std::move(item));
    m.items.push_back(MenuItem{"All Control Links...", [this] { openLinksList(); }});
    openMenu(std::move(m));
}

ControlScope RackWidget::startScope(const ControlLinkTarget& t) {
    using Kind = ControlLinkTarget::Kind;
    const bool rowThing = t.kind == Kind::Gain || t.kind == Kind::Send || (t.kind == Kind::Parameter && t.bus < 0);
    return rowThing ? ControlScope::Song : ControlScope::AllSongs;
}

void RackWidget::openControllerMenu(const ControlLinkSetup& control, ControlScope scope, std::optional<std::size_t> except,
                                    const std::string& title, float x, float y, bool overPanel,
                                    std::function<void(std::uint8_t)> chosen) {
    Menu m;
    m.x         = x;
    m.y         = y;
    m.w         = 380.0f;
    m.title     = title;
    m.search    = true;
    m.overPanel = overPanel;
    for (int n = 0; n < 128; ++n) {
        if (!linkableController(n)) continue;
        ControlLinkSetup  c   = control;
        c.number              = static_cast<std::uint8_t>(n);
        const std::string use = controller.controlUse(c, scope, except);
        MenuItem item{controllerText(n) + (use.empty() ? "" : "  (" + use + ")"),
                      [chosen, n] { chosen(static_cast<std::uint8_t>(n)); }};
        item.checked = except.has_value() && n == control.number;
        item.warn    = !use.empty();
        m.items.push_back(std::move(item));
    }
    openMenu(std::move(m));
}

void RackWidget::makeLinkFor(ControlLinkTarget target, ControlScope scope, float x, float y, bool overPanel) {
    ControlLinkSetup control;   // All inputs, group 1, channel 1: the dialog changes them
    openControllerMenu(control, scope, std::nullopt, "Control Link: which controller? (All inputs, channel 1)", x, y,
                       overPanel, [this, control, target, scope](std::uint8_t number) mutable {
                           control.number = number;
                           if (const auto index = controller.makeControlLink(control, target, scope)) openLink(scope, *index);
                       });
}

void RackWidget::openParameterMenu(const std::vector<RackController::ParameterChoice>& params, const std::string& title,
                                   float x, float y, bool overPanel, std::function<void(std::uint32_t)> chosen) {
    Menu m;
    m.x         = x;
    m.y         = y;
    m.w         = 360.0f;
    m.title     = title;
    m.search    = true;
    m.overPanel = overPanel;
    for (const RackController::ParameterChoice& p : params)
        m.items.push_back(MenuItem{p.name, [chosen, id = p.id] { chosen(id); }});
    if (params.empty()) m.items.push_back(MenuItem{"No parameters to link", {}});
    openMenu(std::move(m));
}

void RackWidget::openLink(ControlScope scope, std::size_t index) {
    closeMenu();
    filterId.clear();   // the Control Links list stays, under it: Done goes back to it
    linkOpen         = OpenLink{scope, index};
    linkPending.reset();
    linkMissingSince = -1;
}

void RackWidget::editLink(const ControlLinkSetup& link) {
    if (!linkOpen) return;
    linkPending      = link;
    linkPendingUntil = ui::nowSeconds() + 1.0;
    controller.setControlLink(linkOpen->scope, linkOpen->index, link);
}

// The source (Learn again), the scope, pick-up or jump, pass on; then each
// target: its range bar (B, the control's bottom, and T, its top: either way
// round), its curve, where it is now and where the control would put it
// (amber while waiting for pick-up); + Add target.
void RackWidget::drawLinkPanel() {
    if (!linkOpen) return;
    const RackViewModel& view  = controller.view();
    const double         now   = ui::nowSeconds();
    const auto           found = std::find_if(view.controlLinks.begin(), view.controlLinks.end(), [&](const ControlLinkModel& l) {
        return l.scope == linkOpen->scope && l.index == linkOpen->index;
    });
    if (found == view.controlLinks.end()) {   // removed; or just moved, and the model hasn't caught up
        if (linkMissingSince < 0) linkMissingSince = now;
        if (now - linkMissingSince > 1.0) linkOpen.reset();
        return;
    }
    linkMissingSince      = -1;
    ControlLinkModel link = *found;
    if (linkPending) {   // the last edit, until the model has it
        if (*linkPending == link.setup() || now > linkPendingUntil) {
            linkPending.reset();
        } else if (linkPending->targets.size() == link.targets.size()) {
            link.pickUp = linkPending->pickUp;
            link.passOn = linkPending->passOn;
            for (std::size_t j = 0; j < link.targets.size(); ++j) link.targets[j].target = linkPending->targets[j];
        }
    }
    const ControlLinkSetup setup = link.setup();

    constexpr float kTargetH = 58.0f;
    const float     w        = std::min(width() - 2 * kPad, 720.0f);
    const float     x        = kPad;
    const float     y        = topH() + 6.0f;
    const float     optionsY = y + 46.0f;
    const float     noteH    = link.overridden ? 22.0f : 0.0f;
    const float     listenY  = optionsY + 38.0f + noteH;   // its input, group, channel and controller
    const float     controlY = listenY + 36.0f;
    const float     targetsY = controlY + 34.0f;
    const float     h        = targetsY - y + static_cast<float>(link.targets.size()) * kTargetH + 48.0f;
    box(x, y, w, h, kPanel, 6.0f);
    outline(x, y, w, h, kTrack, 6.0f);
    region(x, y, w, h, nullptr, [](float) {});

    // The source, and Learn again, Remove, Done.
    const float doneX = x + w - 16.0f - 60.0f, removeX = doneX - 8.0f - 70.0f, learnX = removeX - 8.0f - 110.0f;
    save();
    scissor(x, y, learnX - x - 8.0f, 44.0f);
    label(x + 16.0f, y + 22.0f, "Control Link: " + link.control + (link.connected ? "" : " (not connected)"), 14.0f,
          link.connected ? kText : kAmber);
    restore();
    const bool blinkOn = std::fmod(now, 0.5) < 0.25;
    button(learnX, y + 10.0f, 110.0f, 24.0f, link.learning ? "Stop learning" : "Learn again",
           link.learning && blinkOn, true, kAmber);
    region(learnX, y + 10.0f, 110.0f, 24.0f, [this, learning = link.learning](const Press&) {
        if (!linkOpen) return;
        if (learning) controller.cancelLearn();
        else controller.relearnControlLink(linkOpen->scope, linkOpen->index);
    });
    box(removeX, y + 10.0f, 70.0f, 24.0f, kTrack, 4.0f);   // a button with red text: it asks first
    label(removeX + 35.0f, y + 22.0f, "Remove", 13.0f, kRed, ALIGN_CENTER | ALIGN_MIDDLE);
    region(removeX, y + 10.0f, 70.0f, 24.0f, [this, removeX, y](const Press&) {
        Menu m;
        m.w         = 230.0f;
        m.x         = removeX + 70.0f - m.w;
        m.y         = y + 36.0f;
        m.title     = "Remove this Control Link?";
        m.overPanel = true;
        m.items.push_back(MenuItem{"Remove", [this] {
                                       if (!linkOpen) return;
                                       controller.removeControlLink(linkOpen->scope, linkOpen->index);
                                       linkOpen.reset();
                                   },
                                   false, true});
        m.items.push_back(MenuItem{"Cancel", [] {}});
        openMenu(std::move(m));
    });
    button(doneX, y + 10.0f, 60.0f, 24.0f, "Done", true, true, kAccent);
    region(doneX, y + 10.0f, 60.0f, 24.0f, [this](const Press&) {
        if (!linksList) {
            dismissOverlays();
            return;
        }
        linkOpen.reset();   // back to the Control Links list
        linkPending.reset();
    });

    // For this song or all songs; pick-up or jump; pass the controller on.
    float ox = x + 16.0f;
    auto choice = [&](const char* text, float bw, bool on, std::function<void()> act) {
        button(ox, optionsY, bw, 24.0f, text, on, true, kAccent);
        region(ox, optionsY, bw, 24.0f, [act](const Press&) { act(); });
        ox += bw + 4.0f;
    };
    auto setScope = [this](ControlScope to) {
        return [this, to] {
            if (!linkOpen || linkOpen->scope == to) return;
            if (const auto index = controller.setControlLinkScope(linkOpen->scope, linkOpen->index, to)) {
                linkOpen = OpenLink{to, *index};
                linkPending.reset();
                linkMissingSince = -1;
            }
        };
    };
    choice("This song", 90.0f, link.scope == ControlScope::Song, setScope(ControlScope::Song));
    choice("All songs", 90.0f, link.scope == ControlScope::AllSongs, setScope(ControlScope::AllSongs));
    ox += 16.0f;
    choice("Pick-up", 76.0f, link.pickUp, [this, setup] {
        ControlLinkSetup edited = setup;
        edited.pickUp           = true;
        editLink(edited);
    });
    choice("Jump", 60.0f, !link.pickUp, [this, setup] {
        ControlLinkSetup edited = setup;
        edited.pickUp           = false;
        editLink(edited);
    });
    ox += 16.0f;
    choice("Pass on too", 100.0f, link.passOn, [this, setup] {
        ControlLinkSetup edited = setup;
        edited.passOn           = !edited.passOn;
        editLink(edited);
    });
    if (link.overridden)
        label(x + 16.0f, optionsY + 38.0f, "This song has its own Control Link on this control: this one is off here.",
              12.0f, kAmber);

    // What it listens to, chosen on screen (Learn again does it by moving one):
    // the input, the group, the channel and the controller.
    {
        const ControlLinkSetup control = setup;
        auto setControl = [this](ControlLinkSetup edited) {
            if (linkOpen) controller.setControlLinkControl(linkOpen->scope, linkOpen->index, edited);
        };
        float lx = x + 16.0f;
        label(lx, listenY + 12.0f, "Listens to", 12.0f, kDim);
        lx += 70.0f;
        std::string input = "All inputs";
        for (const SourceChoice& c : view.sources)
            if (c.ref == control.source) input = c.label;
        const float inputW = 200.0f;
        dropdown(lx, listenY, inputW, 24.0f, input, link.connected ? kText : kAmber);
        region(lx, listenY, inputW, 24.0f, [this, control, setControl, lx, listenY](const Press&) {
            controller.refreshSources();   // inputs plugged in since
            Menu m;
            m.x         = lx;
            m.y         = listenY + 26.0f;
            m.w         = 300.0f;
            m.title     = "Control Link: from which input?";
            m.overPanel = true;
            for (const SourceChoice& c : controller.view().sources) {
                if (c.ref.kind == MidiSourceRef::Kind::None) continue;
                ControlLinkSetup edited = control;
                edited.source           = c.ref;
                MenuItem item{c.label, [setControl, edited] { setControl(edited); }};
                item.checked = c.ref == control.source;
                m.items.push_back(std::move(item));
            }
            openMenu(std::move(m));
        });
        lx += inputW + 6.0f;
        auto numberMenu = [this, control, setControl](const char* what, bool group, float mx, float my) {
            Menu m;
            m.x         = mx;
            m.y         = my;
            m.w         = 140.0f;
            m.title     = what;
            m.overPanel = true;
            for (int i = 0; i < 16; ++i) {
                ControlLinkSetup edited = control;
                (group ? edited.group : edited.channel) = static_cast<std::uint8_t>(i);
                MenuItem item{std::string(what) + " " + std::to_string(i + 1), [setControl, edited] { setControl(edited); }};
                item.checked = (group ? control.group : control.channel) == i;
                m.items.push_back(std::move(item));
            }
            openMenu(std::move(m));
        };
        const float groupW = 84.0f, channelW = 100.0f;
        dropdown(lx, listenY, groupW, 24.0f, "Group " + std::to_string(control.group + 1), kText);
        region(lx, listenY, groupW, 24.0f, [numberMenu, lx, listenY](const Press&) { numberMenu("Group", true, lx, listenY + 26.0f); });
        lx += groupW + 6.0f;
        dropdown(lx, listenY, channelW, 24.0f, "Channel " + std::to_string(control.channel + 1), kText);
        region(lx, listenY, channelW, 24.0f,
               [numberMenu, lx, listenY](const Press&) { numberMenu("Channel", false, lx, listenY + 26.0f); });
        lx += channelW + 6.0f;
        const float ccW = std::max(120.0f, x + w - 16.0f - lx);
        dropdown(lx, listenY, ccW, 24.0f, controllerText(control.number), kText);
        region(lx, listenY, ccW, 24.0f, [this, control, setControl, lx, listenY, scope = link.scope, index = link.index](const Press&) {
            openControllerMenu(control, scope, index, "Control Link: which controller?", lx, listenY + 26.0f, true,
                               [setControl, control](std::uint8_t number) {
                                   ControlLinkSetup edited = control;
                                   edited.number           = number;
                                   setControl(edited);
                               });
        });
    }

    // The control: where it is (once it has moved).
    const float barX0 = x + 16.0f, barX1 = x + w - 16.0f - 100.0f - 8.0f - 26.0f - 8.0f;
    label(barX0, controlY + 8.0f, "Control", 12.0f, kDim);
    const float cx0 = barX0 + 60.0f;
    box(cx0, controlY + 5.0f, barX1 - cx0, 6.0f, kBarBg, 3.0f);
    if (link.travel >= 0.0) {
        box(cx0, controlY + 5.0f, (barX1 - cx0) * static_cast<float>(link.travel), 6.0f, kTrack, 3.0f);
        label(barX1 + 8.0f, controlY + 8.0f, std::to_string(static_cast<int>(std::lround(link.travel * 100.0))) + "%",
              12.0f, kDim);
    } else {
        label(barX1 + 8.0f, controlY + 8.0f, "not moved yet", 12.0f, kDim);
    }

    for (std::size_t j = 0; j < link.targets.size(); ++j) {
        const ControlLinkTargetModel& t  = link.targets[j];
        const float                   ty = targetsY + static_cast<float>(j) * kTargetH;
        box(x + 8.0f, ty - 4.0f, w - 16.0f, 1.0f, kLine);
        // Its name; the range as values; waiting.
        std::string right = "B " + linkValueText(t, t.target.bottom) + "   T " + linkValueText(t, t.target.top);
        if (t.now) right = "now " + linkValueText(t, *t.now) + "     " + right;
        const float rightW = labelWidth(right, 12.0f);
        save();
        scissor(barX0, ty, barX1 - barX0 - rightW - 12.0f, 20.0f);
        label(barX0, ty + 9.0f, t.text + (t.present ? "" : " (not here)"), 13.0f, t.present ? kText : kDim);
        if (t.waiting)
            label(barX0 + labelWidth(t.text, 13.0f) + 12.0f, ty + 9.0f, "waiting for pick-up", 12.0f, kAmber);
        restore();
        label(barX1, ty + 9.0f, right, 12.0f, kDim, ALIGN_RIGHT | ALIGN_MIDDLE);

        // The bar: the range between B and T, the target now (a white line),
        // and where the control would put it (a dot; amber while waiting).
        const float by = ty + 30.0f, span = barX1 - barX0;
        box(barX0, by - 4.0f, span, 8.0f, kBarBg, 4.0f);
        const float bPos = linkPos(t, t.target.bottom), tPos = linkPos(t, t.target.top);
        box(barX0 + span * std::min(bPos, tPos), by - 4.0f, span * std::fabs(tPos - bPos), 8.0f, kTrack, 4.0f);
        if (t.now) box(barX0 + span * linkPos(t, *t.now) - 1.0f, by - 10.0f, 2.0f, 20.0f, kText);
        if (t.now && link.travel >= 0.0) {
            beginPath();
            circle(barX0 + span * linkPos(t, linkMapped(t, link.travel)), by + 13.0f, 4.0f);
            fill(t.waiting ? kAmber : kAccent);
            NanoVG::fill();
        }
        for (const auto& [pos, letter] : {std::pair{bPos, "B"}, {tPos, "T"}}) {
            const float hx = barX0 + span * pos;
            box(hx - 7.0f, by - 11.0f, 14.0f, 22.0f, kAccent, 3.0f);
            label(hx, by, letter, 11.0f, kBarBg, ALIGN_CENTER | ALIGN_MIDDLE);
        }
        region(barX0 - 8.0f, by - 12.0f, span + 16.0f, 24.0f, [this, setup, j, t, barX0, barX1](const Press& p) {
            startRangeDrag(setup, j, t, barX0, barX1, p);
        });

        // The curve: Linear, Slow start, Fast start, in turn.
        const float cvX = barX1 + 8.0f;
        button(cvX, by - 12.0f, 100.0f, 24.0f, curveText(t.target.curve), false, true, kAccent);
        region(cvX, by - 12.0f, 100.0f, 24.0f, [this, setup, j](const Press&) {
            ControlLinkSetup edited = setup;
            ControlCurve&    curve  = edited.targets[j].curve;
            curve = curve == ControlCurve::Linear ? ControlCurve::SlowStart
                    : curve == ControlCurve::SlowStart ? ControlCurve::FastStart
                                                       : ControlCurve::Linear;
            editLink(edited);
        });
        const float rx = cvX + 100.0f + 8.0f;
        removeButton(rx, by - 13.0f, 26.0f);
        region(rx, by - 13.0f, 26.0f, 26.0f, [this, setup, j](const Press&) {
            if (!linkOpen) return;
            ControlLinkSetup edited = setup;
            edited.targets.erase(edited.targets.begin() + static_cast<std::ptrdiff_t>(j));
            if (edited.targets.empty()) {   // the last: the link goes
                controller.removeControlLink(linkOpen->scope, linkOpen->index);
                linkOpen.reset();
                return;
            }
            editLink(edited);
        });
    }

    const float addY = targetsY + static_cast<float>(link.targets.size()) * kTargetH + 6.0f;
    button(x + 16.0f, addY, 120.0f, 26.0f, "+ Add target", false, true, kAccent);
    region(x + 16.0f, addY, 120.0f, 26.0f, [this, link, x, addY](const Press&) { openAddTargetMenu(link, x + 16.0f, addY + 28.0f); });
    label(x + 150.0f, addY + 13.0f, "Drag B (the control's bottom) and T (its top), either way round. Shift: fine.", 11.0f,
          kDim);
}

// Drag B or T, whichever is nearer the press (which moves it there).
void RackWidget::startRangeDrag(const ControlLinkSetup& link, std::size_t target, const ControlLinkTargetModel& shown,
                                float barX0, float barX1, const Press& p) {
    if (target >= link.targets.size()) return;
    const float span = barX1 - barX0;
    const bool  top  = std::fabs(p.x - (barX0 + span * linkPos(shown, shown.target.top))) <
                      std::fabs(p.x - (barX0 + span * linkPos(shown, shown.target.bottom)));
    const double startValue = top ? shown.target.top : shown.target.bottom;
    drag = [this, link, target, shown, barX0, span, top, startValue, startX = p.x](float x, float, std::uint32_t mod) {
        const double range = shown.maxValue - shown.minValue;
        const bool   fine  = (mod & dgl::kModifierShift) != 0;
        double       value = fine ? startValue + (x - startX) / span * range * 0.1
                                  : shown.minValue + std::clamp((x - barX0) / span, 0.0f, 1.0f) * range;
        value = std::clamp(value, shown.minValue, shown.maxValue);
        if (shown.stepped) value = std::round(value);
        else if (shown.target.kind != ControlLinkTarget::Kind::Parameter) value = std::round(value * 10.0) / 10.0;
        ControlLinkSetup edited = link;
        (top ? edited.targets[target].top : edited.targets[target].bottom) = value;
        editLink(edited);
    };
    if ((p.mod & dgl::kModifierShift) == 0) drag(p.x, p.y, p.mod);
}

// What else the control could drive: a row's parameter (from its list), gain
// or sends (this song's links only), a bus effect's parameter, a return, the master.
void RackWidget::openAddTargetMenu(const ControlLinkModel& link, float x, float y) {
    Menu m;
    m.x         = x;
    m.y         = y;
    m.w         = 360.0f;
    m.title     = "Add a target for " + link.control;
    m.overPanel = true;
    targetItems(m.items, link.scope == ControlScope::Song, x, y, true, [this](ControlLinkTarget t) {
        if (linkOpen) controller.addControlLinkTarget(linkOpen->scope, linkOpen->index, std::move(t));
    });
    openMenu(std::move(m));
}

void RackWidget::targetItems(std::vector<MenuItem>& items, bool levels, float x, float y, bool overPanel,
                             std::function<void(ControlLinkTarget)> chosen) {
    using Kind               = ControlLinkTarget::Kind;
    const RackViewModel& view = controller.view();
    auto parameterOf = [this, chosen, x, y, overPanel](ControlLinkTarget base, std::string name,
                                                       std::vector<RackController::ParameterChoice> params) {
        return [this, chosen, x, y, overPanel, base, name, params] {
            openParameterMenu(params, "Which parameter of " + name + "?", x, y, overPanel, [chosen, base](std::uint32_t id) {
                ControlLinkTarget t = base;
                t.param             = id;
                chosen(t);
            });
        };
    };
    for (const RowModel& row : view.rows) {
        ControlLinkTarget t;
        t.row = row.id;
        if (row.state == RowState::Running)
            items.push_back(MenuItem{row.name + ": a parameter...", parameterOf(t, row.name, controller.rowParameters(row.id))});
        if (!levels) continue;   // a row's levels are its song's
        t.kind = Kind::Gain;
        items.push_back(MenuItem{row.name + " gain", [chosen, t] { chosen(t); }});
        for (int bus = 0; bus < static_cast<int>(kRigBuses) && view.rig.loaded; ++bus) {
            t.kind = Kind::Send;
            t.bus  = bus;
            items.push_back(MenuItem{row.name + " send " + (bus == 0 ? "A" : "B"), [chosen, t] { chosen(t); }});
        }
    }
    if (view.rig.loaded)
        for (std::size_t b = 0; b < kRigBuses; ++b) {
            const std::string bus = "Bus " + view.rig.buses[b].name;
            for (std::size_t e = 0; e < RigBus::kEffects; ++e) {
                const BusEffectModel& effect = view.rig.buses[b].effects[e];
                if (effect.name.empty() || !effect.problem.empty()) continue;
                ControlLinkTarget t;
                t.bus             = static_cast<int>(b);
                t.effect          = static_cast<int>(e);
                const std::string name = bus + " effect " + std::to_string(e + 1) + " (" + effect.name + ")";
                items.push_back(MenuItem{name + ": a parameter...", parameterOf(t, name, controller.effectParameters(b, e))});
            }
            ControlLinkTarget t;
            t.kind = Kind::Return;
            t.bus  = static_cast<int>(b);
            items.push_back(MenuItem{bus + " return", [chosen, t] { chosen(t); }});
        }
    if (view.rig.loaded) {
        ControlLinkTarget t;
        t.kind = Kind::Master;
        items.push_back(MenuItem{"Master", [chosen, t] { chosen(t); }});
    }
}

// --- the Control Links list -----------------------------------------------------------

void RackWidget::openLinksList() {
    closeMenu();
    filterId.clear();
    linkOpen.reset();
    linkPending.reset();
    linksList   = true;
    linksScroll = 0;
}

// What it drives, then how its controller is chosen: moved (learned) or from a list.
void RackWidget::openNewLinkMenu(float x, float y) {
    Menu m;
    m.x         = x;
    m.y         = y;
    m.w         = 360.0f;
    m.title     = "New Control Link: what will it drive?";
    m.overPanel = true;
    targetItems(m.items, true, x, y, true, [this, x, y](ControlLinkTarget t) {
        Menu how;
        how.x         = x;
        how.y         = y;
        how.w         = 360.0f;
        how.title     = "New Control Link: its controller";
        how.overPanel = true;
        how.items.push_back(MenuItem{"Move it now (learn)", [this, t] { controller.learnControlLink(t, startScope(t)); }});
        how.items.push_back(MenuItem{"Choose it from a list...", [this, t, x, y] { makeLinkFor(t, startScope(t), x, y, true); }});
        openMenu(std::move(how));
    });
    if (m.items.empty()) m.items.push_back(MenuItem{"Nothing to link yet: add a plugin first", {}});
    openMenu(std::move(m));
}

// Every link, this song's then all songs': its control, what it drives, its
// mode and state; a click opens it, the red X removes it (asking first).
void RackWidget::drawLinksList() {
    if (!linksList || linkOpen) return;   // the dialog, over it, is drawn instead
    using Kind                 = ControlLinkTarget::Kind;
    const RackViewModel& view  = controller.view();
    constexpr float      kLineH = 32.0f, kHeadH = 26.0f;
    const float          w      = std::min(width() - 2 * kPad, 900.0f);
    const float          x      = kPad;
    const float          y      = topH() + 6.0f;

    // The content: a heading per scope that has links, then a line per link.
    std::size_t songs = 0, all = 0;
    for (const ControlLinkModel& l : view.controlLinks) (l.scope == ControlScope::Song ? songs : all) += 1;
    const float content = (songs != 0 ? kHeadH + songs * kLineH : 0.0f) + (all != 0 ? kHeadH + all * kLineH : 0.0f);
    const float listY   = y + 48.0f;
    const float maxH    = std::max(120.0f, height() - y - 40.0f);
    const float listH   = std::min(std::max(content, 40.0f), maxH - 48.0f - 36.0f);
    const float h       = 48.0f + listH + 36.0f;
    linksScroll         = std::clamp(linksScroll, 0.0f, std::max(0.0f, content - listH));
    box(x, y, w, h, kPanel, 6.0f);
    outline(x, y, w, h, kTrack, 6.0f);
    region(x, y, w, h, nullptr, [this](float notches) { linksScroll -= notches * kLineH; });

    label(x + 16.0f, y + 22.0f, "Control Links", 15.0f, kText);
    const float doneX = x + w - 16.0f - 60.0f, newX = doneX - 8.0f - 170.0f;
    button(newX, y + 10.0f, 170.0f, 24.0f, "+ New Control Link", false, true, kAccent);
    region(newX, y + 10.0f, 170.0f, 24.0f, [this, newX, y](const Press&) { openNewLinkMenu(newX - 190.0f, y + 36.0f); });
    button(doneX, y + 10.0f, 60.0f, 24.0f, "Done", true, true, kAccent);
    region(doneX, y + 10.0f, 60.0f, 24.0f, [this](const Press&) { dismissOverlays(); });

    save();
    scissor(x, listY, w, listH);
    if (view.controlLinks.empty())
        label(x + 16.0f, listY + 18.0f,
              "No Control Links yet. + New Control Link makes one; so does the MIDI plug on a row, a bus effect or a fader.",
              12.0f, kDim);
    float ly = listY - linksScroll;
    for (const ControlScope scope : {ControlScope::Song, ControlScope::AllSongs}) {
        if ((scope == ControlScope::Song ? songs : all) == 0) continue;
        label(x + 16.0f, ly + kHeadH / 2, scope == ControlScope::Song ? "This song (saved in the rack)" : "All songs (saved in the rig)",
              12.0f, kDim);
        ly += kHeadH;
        for (const ControlLinkModel& link : view.controlLinks) {
            if (link.scope != scope) continue;
            const float ry = ly;
            ly += kLineH;
            if (ry + kLineH < listY || ry > listY + listH) continue;   // scrolled out
            box(x + 8.0f, ry, w - 16.0f, 1.0f, kLine);
            bool        waiting = false;
            std::string targets;
            for (const ControlLinkTargetModel& t : link.targets) {
                waiting = waiting || t.waiting;
                std::string name = t.text + (t.present ? "" : " (not here)");
                if (t.target.kind == Kind::Parameter || t.target.kind == Kind::Gain || t.target.kind == Kind::Send)
                    name += " " + linkValueText(t, t.target.bottom) + " to " + linkValueText(t, t.target.top);
                targets += (targets.empty() ? "" : ", ") + name;
            }
            std::string state = link.pickUp ? "pick-up" : "jump";
            if (link.passOn) state += ", passed on";
            UiColor stateInk = kDim;
            if (!link.connected) state = "not connected", stateInk = kAmber;
            else if (link.overridden) state = "off: this song has its own", stateInk = kAmber;
            else if (waiting) state = "waiting for pick-up", stateInk = kAmber;
            constexpr float xW = 26.0f;
            const float rx    = x + w - 16.0f - xW;
            const float stW   = labelWidth(state, 12.0f);
            const float ctrlW = std::min(260.0f, labelWidth(link.control, 13.0f));
            const float midY  = ry + kLineH / 2;
            save();
            scissor(x + 16.0f, ry, ctrlW, kLineH);
            label(x + 16.0f, midY, link.control, 13.0f, link.connected ? kText : kAmber);
            restore();
            const float tx = x + 16.0f + ctrlW + 10.0f;
            label(tx, midY, "\xE2\x86\x92", 13.0f, kDim);
            save();
            scissor(tx + 20.0f, ry, std::max(0.0f, rx - 12.0f - stW - 12.0f - tx - 20.0f), kLineH);
            label(tx + 20.0f, midY, targets, 12.0f, kText);
            restore();
            label(rx - 12.0f, midY, state, 12.0f, stateInk, ALIGN_RIGHT | ALIGN_MIDDLE);
            region(x + 8.0f, ry, rx - 8.0f - x - 8.0f, kLineH,
                   [this, scope, index = link.index](const Press&) { openLink(scope, index); });
            removeButton(rx, midY - 13.0f, xW);
            region(rx, midY - 13.0f, xW, xW, [this, scope, index = link.index, rx, midY, text = link.control](const Press&) {
                Menu m;
                m.w         = 260.0f;
                m.x         = rx + xW - m.w;
                m.y         = midY + 14.0f;
                m.title     = "Remove " + text + "'s Control Link?";
                m.overPanel = true;
                m.items.push_back(MenuItem{"Remove", [this, scope, index] { controller.removeControlLink(scope, index); },
                                           false, true});
                m.items.push_back(MenuItem{"Cancel", [] {}});
                openMenu(std::move(m));
            });
        }
    }
    restore();
    label(x + 16.0f, y + h - 18.0f,
          "A row's links are this song's; a bus effect's, a return's and the master's are all songs'. Open one to change it.",
          11.0f, kDim);
}

// --- the filter panel ------------------------------------------------------------------

const RowModel* RackWidget::rowById(const std::string& id) const {
    for (const RowModel& row : controller.view().rows)
        if (row.id == id) return &row;
    return nullptr;
}

MidiFilter RackWidget::filterOf(const RowModel& row) const {
    return filterId == row.id ? panelFilter : row.filter;
}

void RackWidget::applyFilter(const std::string& id, const MidiFilter& filter) {
    if (filterId == id) panelFilter = filter;
    controller.setFilter(id, filter);
}

// Drag an end of the key range, or its middle to move it. A press outside the
// range extends the nearer end to it.
void RackWidget::startKeyRangeDrag(const RowModel& row, float barX, const Press& p) {
    const MidiFilter start = filterOf(row);
    const int        note  = std::clamp(static_cast<int>(std::floor(p.x - barX)), 0, 127);
    enum class Mode { Low, High, Move };
    Mode mode = Mode::Move;
    if (note < start.noteLow || (std::abs(note - start.noteLow) <= 3 && note - start.noteLow <= start.noteHigh - note))
        mode = Mode::Low;
    else if (note > start.noteHigh || std::abs(note - start.noteHigh) <= 3)
        mode = Mode::High;

    drag = [this, id = row.id, start, note, mode, barX](float x, float, std::uint32_t) {
        const int  n = std::clamp(static_cast<int>(std::floor(x - barX)), 0, 127);
        MidiFilter f = start;
        if (mode == Mode::Low) {
            f.noteLow = static_cast<std::uint8_t>(std::min(n, static_cast<int>(start.noteHigh)));
        } else if (mode == Mode::High) {
            f.noteHigh = static_cast<std::uint8_t>(std::max(n, static_cast<int>(start.noteLow)));
        } else {
            const int d = std::clamp(n - note, -static_cast<int>(start.noteLow), 127 - static_cast<int>(start.noteHigh));
            f.noteLow   = static_cast<std::uint8_t>(start.noteLow + d);
            f.noteHigh  = static_cast<std::uint8_t>(start.noteHigh + d);
        }
        applyFilter(id, f);
    };
    if (mode != Mode::Move) drag(p.x, p.y, p.mod);   // the press itself sets that end
}

void RackWidget::drawFilterPanel() {
    if (filterId.empty()) return;
    const std::vector<RowModel>& rows = controller.view().rows;
    const auto it = std::find_if(rows.begin(), rows.end(), [&](const RowModel& r) { return r.id == filterId; });
    if (it == rows.end()) {   // removed
        filterId.clear();
        return;
    }
    const RowModel&   row = *it;
    const std::string id  = row.id;
    const MidiFilter  f   = panelFilter;

    constexpr float w = 490.0f, h = 246.0f;
    const float     ry = rowY(static_cast<std::size_t>(it - rows.begin()));
    float           y  = ry + kRowH + 4.0f;
    if (y + h > height() - kStatusH) y = ry - h - 4.0f;
    y             = std::clamp(y, topH() + 4.0f, std::max(topH() + 4.0f, height() - kStatusH - h - 4.0f));
    const float x = kPad;

    box(x, y, w, h, kPanel, 6.0f);
    outline(x, y, w, h, kTrack, 6.0f);
    region(x, y, w, h, nullptr, [](float) {});
    label(x + 16.0f, y + 22.0f, "Input filter: " + row.name, 14.0f, kText);
    button(x + w - 16.0f - 60.0f - 8.0f - 60.0f, y + 10.0f, 60.0f, 24.0f, "Reset", false, true, kAccent);
    region(x + w - 16.0f - 60.0f - 8.0f - 60.0f, y + 10.0f, 60.0f, 24.0f,
           [this, id](const Press&) { applyFilter(id, MidiFilter{}); });
    button(x + w - 16.0f - 60.0f, y + 10.0f, 60.0f, 24.0f, "Done", true, true, kAccent);
    region(x + w - 16.0f - 60.0f, y + 10.0f, 60.0f, 24.0f, [this](const Press&) { filterId.clear(); });

    // Channels and groups: "All", or one box each. From "All", a click picks just
    // that one; the last one stays on.
    auto maskRow = [&](float ry2, const char* name, std::uint16_t mask, bool channels) {
        label(x + 16.0f, ry2 + 10.0f, name, 13.0f, kDim);
        button(x + 100.0f, ry2, 40.0f, 20.0f, "All", mask == 0xFFFF, true, kAccent);
        region(x + 100.0f, ry2, 40.0f, 20.0f, [this, id, f, channels](const Press&) {
            MidiFilter next = f;
            (channels ? next.channelMask : next.groupMask) = 0xFFFF;
            applyFilter(id, next);
        });
        for (int i = 0; i < 16; ++i) {
            const float bx = x + 148.0f + static_cast<float>(i) * 20.5f;
            const bool  on = mask != 0xFFFF && ((mask >> i) & 1u) != 0;
            button(bx, ry2, 18.0f, 20.0f, std::to_string(i + 1), on, true, kAccent);
            region(bx, ry2, 18.0f, 20.0f, [this, id, f, channels, i](const Press&) {
                MidiFilter     next  = f;
                std::uint16_t& field = channels ? next.channelMask : next.groupMask;
                field                = toggleBit(field, i);
                applyFilter(id, next);
            });
        }
    };
    maskRow(y + 48.0f, "Channels", f.channelMask, true);
    maskRow(y + 78.0f, "Groups", f.groupMask, false);

    label(x + 16.0f, y + 124.0f, "Keys", 13.0f, kDim);
    stepper(x + 100.0f, y + 113.0f, noteName(f.noteLow) + " (" + std::to_string(f.noteLow) + ")",
            [this, id, f](int dir, bool big) {
                MidiFilter next = f;
                next.noteLow    = static_cast<std::uint8_t>(std::clamp(f.noteLow + dir * (big ? 12 : 1), 0, 127));
                next.noteHigh   = std::max(next.noteHigh, next.noteLow);
                applyFilter(id, next);
            });
    label(x + 256.0f, y + 124.0f, "to", 13.0f, kDim, ALIGN_CENTER | ALIGN_MIDDLE);
    stepper(x + 276.0f, y + 113.0f, noteName(f.noteHigh) + " (" + std::to_string(f.noteHigh) + ")",
            [this, id, f](int dir, bool big) {
                MidiFilter next = f;
                next.noteHigh   = static_cast<std::uint8_t>(std::clamp(f.noteHigh + dir * (big ? 12 : 1), 0, 127));
                next.noteLow    = std::min(next.noteLow, next.noteHigh);
                applyFilter(id, next);
            });

    label(x + 16.0f, y + 158.0f, "Velocity", 13.0f, kDim);
    const int vLow = velocity7(f.velocityLow), vHigh = velocity7(f.velocityHigh);
    stepper(x + 100.0f, y + 147.0f, std::to_string(vLow), [this, id, f, vLow, vHigh](int dir, bool big) {
        MidiFilter next  = f;
        const int  low   = std::clamp(vLow + dir * (big ? 10 : 1), 0, 127);
        next.velocityLow = velocity16(low);
        if (low > vHigh) next.velocityHigh = velocity16(low);
        applyFilter(id, next);
    });
    label(x + 256.0f, y + 158.0f, "to", 13.0f, kDim, ALIGN_CENTER | ALIGN_MIDDLE);
    stepper(x + 276.0f, y + 147.0f, std::to_string(vHigh), [this, id, f, vLow, vHigh](int dir, bool big) {
        MidiFilter next   = f;
        const int  high   = std::clamp(vHigh + dir * (big ? 10 : 1), 0, 127);
        next.velocityHigh = velocity16(high);
        if (high < vLow) next.velocityLow = velocity16(high);
        applyFilter(id, next);
    });

    label(x + 16.0f, y + 192.0f, "Transpose", 13.0f, kDim);
    const int t = f.transpose;
    stepper(x + 100.0f, y + 181.0f, t == 0 ? "0" : (t > 0 ? "+" : "") + std::to_string(t) + " st",
            [this, id, f](int dir, bool big) {
                MidiFilter next = f;
                next.transpose  = static_cast<std::int8_t>(std::clamp(f.transpose + dir * (big ? 12 : 1), -48, 48));
                applyFilter(id, next);
            });

    label(x + 16.0f, y + 226.0f,
          "Shift-click: an octave for keys and transpose, 10 for velocity. The wheel works on values.", 11.0f, kDim);
}

// --- input -------------------------------------------------------------------------

void RackWidget::wheelUnclaimed(float, float, float notches, std::uint32_t) {
    if (!menuOpen() && !overlayOpen()) scrollY = std::clamp(scrollY - notches * kRowH / 2.0f, 0.0f, maxScroll());
}

bool RackWidget::onKeyboard(const KeyboardEvent& ev) {
    if (UiWidget::onKeyboard(ev)) return true;   // a text field has the keys
    if (!ev.press) return false;
    if (ev.key == dgl::kKeyEscape) {
        controller.cancelLearn();
        closeMenu();
        dismissOverlays();
        repaint();
        return true;
    }
    // Tab: the Perform view and back (a text field took its keys above).
    if (ev.key == dgl::kKeyTab && (ev.mod & ui::kCommand) == 0 && !menuOpen()) {
        setPerforming(!perform);
        return true;
    }
    // In the Perform view, the arrows are Previous and Next song.
    if (perform && (ev.key == dgl::kKeyLeft || ev.key == dgl::kKeyRight) && !menuOpen()) {
        if (ev.key == dgl::kKeyLeft) switchSong([this] { controller.previousSong(); });
        else switchSong([this] { controller.nextSong(); });
        repaint();
        return true;
    }
    if (ev.key == dgl::kKeySpace && (ev.mod & ui::kCommand) == 0 && !menuOpen()) {
        controller.toggleTransport();   // Start/Stop
        repaint();
        return true;
    }
    if ((ev.mod & ui::kCommand) == 0) return false;
    // With Control held, X11 may report the control character instead of the letter.
    auto is = [&ev](char letter) {
        return ev.key == static_cast<std::uint32_t>(letter) || ev.key == static_cast<std::uint32_t>(letter - 32) ||
               ev.key == static_cast<std::uint32_t>(letter - 'a' + 1);
    };
    if (is('q')) fileAction(FileAction::Quit);
    else if (is('s')) fileAction(FileAction::Save);   // Shift-S too, as in plugin editors
    else if (is('n')) fileAction(FileAction::New);
    else if (is('o')) fileAction(FileAction::Open);
    else if (is('l') && !perform) openLinksList();
    else return false;
    repaint();
    return true;
}

} // namespace stagehand
