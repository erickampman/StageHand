# Changelog

All notable changes to StageHand. Versions follow the git tags; the format is
[Keep a Changelog](https://keepachangelog.com/).

## [Unreleased]

## [0.9.5] - 2026-12-24

No changes; released with the other products at 0.9.5.

## [0.9.4] - 2026-12-24

### Added

- **About StageHand** in the File menu: the version, with links to the source, the downloads and
  Ko-fi. `stagehand --version` prints it. A build off a release's tag adds its commit.

## [0.9.3] - 2026-12-19

### Added

- **● at Start** on each looper's row: the looper arms itself when its song comes in, so a loop
  records from the song's first bar with no tap. With the transport running on through the
  switch, it records from the switch's bar; stopped, it waits and records from the next Start
  (after any count-in), without starting the transport itself. Saved in the rack
  (`"recordAtStart"`).
- MIDI clock out: the beat lights' **⋮** menu sends MIDI clock to a MIDI device or port, and/or
  publishes a "StageHand Clock" source for other apps. 24 clocks a quarter note at the tempo
  while the transport runs, none while it's stopped; Start lands on bar 1 as heard (after any
  count-in), Stop with the transport; turned on mid-song, it joins with Song Position and Continue. Saved in the rig
  (`"clockOutput"`, `"clockPublished"`). **MIDI clock while stopped** in the same menu (off at
  first) keeps the clocks going at the tempo after Stop, so an arpeggiator or drum machine started
  on its own (KeyboardEDO's Space) keeps StageHand's tempo; Start still comes before the first
  clock on starting. Saved in the rig (`"clockWhileStopped"`).
- Audio effects on a row: an **FX** menu under each row's Editor runs CLAP audio effects after
  its plugin, in order, before its fader, meter and sends. Editor, Bypass, Move and Remove as in
  MIDI FX. Saved in the rack (`"audioEffects"`). A row's DSP share moves to the end of its name's
  line. A second Panic resets them too.
- Pre-fader buses: **Post / Pre** on each bus strip, under the rows' sends. A Pre bus takes the
  rows' sends before their faders (a muted row still sends nothing), so a fader sets only the
  dry sound. A row's send to a Pre bus shows "pre". Saved in the rig (`"preFader"`); switching
  ramps, with no click. The return's Control Links button moved to the bus strip's right end.

### Changed

- A looper's length menu offers bars only: Tap to end, 1 to 8, 12 and 16 bars (was 1, 2, 4 and
  8 bars and 1, 2 and 4 beats). A length in beats saved before still plays, and shows in the
  menu until another is chosen.
- Tap to end has its own rounding: **Tap to end, rounded up to the bar** (the default) or **to the
  beat** (shown as "Tap (beat)"), where it followed the Bar or Beat the loop starts at. Saved in
  the rack (`"tapEnd"`, only when it differs from the start); racks saved before keep rounding as
  they did.
- The beat lights' **⋮** menu is shorter, so it fits a short window: the count-in, the click
  and MIDI clock each open a menu of their own (**Count-in ▸**, **Click ▸**, **MIDI clock ▸**),
  which shows what's chosen; **◂ Back** returns. A menu cut off by the window says so with
  "▲ more" or "▼ more" at the cut edge; a click there scrolls a page.
- A stopped looper that holds a loop shows it: its bar is filled dimly with the loop's note count,
  where before it looked the same as an empty one.
- The looper's wording: its length reads **Tap to end** (was "By press"); the footswitch menu
  says the switch is optional, that the row's record button does the same, which looper it
  works, and what a tap and a hold do, as greyed notes under its choices. The current looper is
  marked "(footswitch)". The help's Loopers section starts with how to record without one.
- The tempo counts the beat the click counts: in 6/8, 9/8 and 12/8 a dotted quarter, so 6/8 at
  120 BPM has two beats a bar at 120 a minute. A sequence's rate is per that beat too (in 6/8,
  3 per beat is eighth notes), and the sequence editor's ruler shows bar.beat. "Next beat"
  launches and the looper's beat follow it. 4/4 and other quarter-note meters are unchanged.
  Racks saved before in a compound meter keep their number, so they play 1.5 times faster;
  in 7/8 or 5/8 the number now counts eighths, in 2/2 halves.

### Fixed

- macOS: a click output that couldn't be joined to the main output (say the mains are on a
  Multi-Output Device) was tried again and again: repeated console lines, the window held up to
  half a second each time, and the audio restarted. It is now tried again only when the audio
  devices really change, or when the click's output is chosen again. The notice now names the
  main output and says to put the mains on a single device, and the ⋮ menu says "Silent: can't
  join its output to the main output's".

## [0.9.2] - 2026-12-08

No changes; released with the other products at 0.9.2.

## [0.9.1] - 2026-11-26

### Changed

- Help opens the help page in a window of the app's own, not in the web browser. Nothing is
  written to the temp folder, and on Linux no web server runs in the host any more.
- All inputs hears software and app MIDI sources too (another app's port, a
  virtual keyboard, the IAC bus), not only hardware: StageHand now opens every
  source at start and on hotplug, except loop-backs like Linux's Midi Through
  (`--midi all` still takes those). Before, an app's source was heard only
  after a row picked it by name
  ([#1](https://github.com/erickampman/unlikelyware/issues/1)).

### Fixed

- macOS: closing the rack window with unsaved changes asks first, as Cmd-Q does, and closing it
  quits StageHand even with a sequence or plugin editor window still open.

## [0.9.0] - 2026-11-14

First public preview.

### Added

- Live-performance host for CLAP plugins, with MIDI 1.0 and MIDI 2.0 both first-class: a MIDI 2.0
  keyboard reaches a MIDI 2.0 plugin at full resolution.
- Racks of plugins with their own inputs, filters and MIDI effects, in one window built for the
  stage.
- Sets: every song's rack and every plugin's state in one `.setlist` file, moving through the songs
  without gaps.
- A click, sequences and loopers to keep the band in time.
- App for Linux (x86-64) and macOS 26 or later (Apple Silicon).

### Known gaps

- See the README's Known gaps section.
