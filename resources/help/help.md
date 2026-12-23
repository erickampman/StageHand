<div style="display: flex; align-items: center; gap: 0.75rem; margin: 1.5rem 0 0.5rem;">
  <a href="https://www.unlikelyware.com" target="_blank" rel="noopener noreferrer">
    <img src="Unlikelyware.png" alt="Unlikelyware" style="width: 56px; height: auto; border-radius: 10px; margin: 0; display: block;">
  </a>
  <h1 style="margin: 0;">StageHand</h1>
</div>

<p>
  <em>StageHand runs on macOS and Linux. Shortcuts are written with Cmd, as on the Mac; on Linux, use Ctrl. Where the Mac says Option, Linux says Alt.</em>
</p>

::: {.callout .callout-note .card}
## On This Page
[Overview](#overview) · [Getting Started](#getting-started) · [Nomenclature](#nomenclature) · [The Window](#window) · [Files and Saving](#files)

**The rack —** [Rack Rows](#rows) · [Adding Plugins](#adding) · [Inputs and Filters](#inputs) · [MIDI Effects](#midifx) · [Audio Effects](#audiofx) · [Levels and Outputs](#levels) · [The Rig's Buses](#buses)

**Time and sources —** [Transport and Click](#transport) · [Count-in](#count-in) · [The Sources Dock](#dock) · [Sequences](#sequences) · [Loopers](#loopers)

**On stage —** [The Set and Its Songs](#setlists) · [The Perform View](#perform) · [Control Links](#control-links) · [Panic](#panic) · [DSP and Xruns](#dsp) · [Shortcuts](#shortcuts) · [Troubleshooting](#troubleshooting)
:::

::: {.callout .callout-note .card}
## Overview {#overview}
StageHand is a **live-performance host for CLAP plugins**. It holds a set of instruments ready to play from your keyboards and controllers, moves through the songs of a set without gaps, and keeps the band in time with a click, sequences and loopers.

**MIDI 1.0 and MIDI 2.0 are both first-class.** A MIDI 2.0 keyboard reaches a MIDI 2.0 plugin with its full resolution and per-note expression; MIDI 1.0 gear and plugins work as they always have, with StageHand translating between the two where they meet.

It's built for the stage first: large, high-contrast controls on a dark window; faders that move only when dragged, so a stray click changes nothing; song switches that let the last song's reverb ring out; and a Perform view with nothing on it to knock by accident.
:::

::: {.callout .callout-note .card}
## Getting Started {#getting-started}
1. **Add an instrument.** Right-click the empty space below the rows (or click the large **+** there) and choose an instrument. **+ Add plugin** in the toolbar lists every plugin.
2. **Choose what plays it.** The menu at the left of the row is its input: **All inputs**, one keyboard or controller, or StageHand's own inputs for other apps. Play, and the light beside it flickers.
3. **Set its level** with the fader on the right. Open the plugin's own window with **Editor**.
4. **Save** with Cmd-S. The first time, you name the set: it's saved as a `.setlist` package, with every song's rack and every plugin's settings in it.
5. **For more songs,** choose File → **New song (a copy of this one)**, or **Import a rack...** for one you made before (see [The Set and Its Songs](#setlists)).

Started with no arguments, StageHand reopens the last set at the song it was on, so after a crash or a restart you're back where you were. With no set saved before (or an untitled one last), it starts a new, untitled set of one empty song.
:::

::: {.callout .callout-note .card}
## Nomenclature {#nomenclature}
- **Set** (or setlist) — The one document StageHand opens and saves: its songs in order, each song's rack, the rig, and how to move between songs. Saved as a `.setlist` package (a folder that Finder shows as one file; on Linux, a folder).
- **Song** — One place in a set. It plays a rack of the set's own, and can give it a name of its own.
- **Rack** — Everything one song needs: its rows, sequences, tempo, time signature and click. It lives inside its set.
- **Row** — One plugin in a rack, with its input, filter, level, sends and output.
- **Rig** — What every song in a set shares: the two effect buses and the master level. It stays loaded through song switches, so effects never reload and their tails ring on.
- **Sequence** — A short loop of notes that plays into one or more rows, in time with the transport.
- **Looper** — Records what you play into rows and loops it back, driven by one footswitch.
- **Control Link** — A hardware knob, fader or pedal tied to a plugin parameter or a level.
:::

::: {.callout .callout-note .card}
## The Window {#window}
**At the top is the set's row** ([The Set and Its Songs](#setlists)): the **Unlikelyware logo** (it opens unlikelyware.com), the songs, the set's name, its MIDI button, and **?** for this page.

**The toolbar, below it, left to right:**
- **The rack's name**, with what Cmd-S would save under it: "unsaved changes", "3 songs unsaved", "unsaved rig changes" or "unsaved set changes".
- **Tempo**: drag up or down to change it (Shift for fine steps), use the wheel, or double-click for 120. It counts the beat the lights and the click count: in 6/8, 9/8 and 12/8 a dotted quarter (6/8 at 120 is two beats a bar, 120 a minute), in 7/8 an eighth, otherwise the time signature's note.
- **Tap**: tap the tempo in.
- **Start/Stop** (▶ / ■): the transport. Green while running.
- **Panic**: all notes off ([Panic](#panic)).
- **MIDI**: the transport's learned triggers, start on first note, and Panic's control.
- **Time signature**: 2/4 to 12/8.
- **Beat lights**: one per pulse of the bar; the downbeat in amber.
- **⋮**: what the lights count, the click, the count-in and the edge flash ([Transport and Click](#transport)).
- **Perform**, **+ Add plugin** and **File** (which also has **Help**, this page, and **About StageHand**: its version and links).

**Below the toolbar:** the rack's rows, then the rig's two buses, then the **Sources** dock (inputs, sequences and loopers), and the status bar at the bottom.

**The status bar** shows the sample rate and buffer size (click either to change it: [DSP and Xruns](#dsp)), the DSP load, xruns, the MIDI protocol (and "MIDI dropped" in amber if any MIDI was lost), where the set saves (or the latest notice), and the master fader and level.

Menus and panels open inside the window. A click outside one, or Escape, closes it.
:::

::: {.callout .callout-note .card}
## Files and Saving {#files}
**The set is the only document.** It holds its songs' racks and its rig inside it, so it never depends on files elsewhere. One set is open at a time.

The **File** menu, titled with the set's path ("Untitled set" until it's saved), has **New set** (Cmd-N), **Open...** (Cmd-O), **Save** (Cmd-S), **Save As...**, then **New song (a copy of this one)**, **Import a rack...**, **Check set**, **Set settings...**, **Control Links...** (Cmd-L), **Help** and **About StageHand**, which shows the version (a build off a release's tag adds its commit, as in 0.9.3+4-gabc1234) with links to the source, the downloads and Ko-fi; `stagehand --version` prints it ([The Set and Its Songs](#setlists)).
- **Cmd-S saves the whole set**: the song list, the rig, and every song's rack with changes, the current one's and those you switched away from. An untitled set asks for a name (Save As) instead. Shift-Cmd-S saves too.
- **Switching songs never saves.** A song you leave keeps its changes in memory until the set is saved; the toolbar counts the songs unsaved.
- **Save As** adds `.setlist` if you leave it out, and asks before replacing an existing set. The new package becomes the set's file.
- **New set** starts an untitled set of one empty song, with a copy of the rig in use.
- **Open** takes a set (`.setlist`). An older `.setlist` file, from before sets held their racks, or a lone `.rack` bundle opens as a new, untitled set made from it, and the old files are left alone. A set that doesn't load leaves the running one alone. On Linux, a set is a folder, and Open chooses a folder.
- **New, Open, Quit and closing the window ask first** when the set has unsaved changes: **Save** (or **Save As...** for an untitled set), **Discard the changes** (**Quit without saving**), or **Cancel**.

The status bar says where the set saves, or "Untitled set: File > Save As keeps it".

Started with `--no-save`, StageHand never saves: Save and Save As are disabled.
:::

::: {.callout .callout-note .card}
## Rack Rows {#rows}
Each row is one plugin, in three parts:
- **Input** (left): the input menu, the **MIDI FX** menu, a MIDI 1.0 / 2.0 badge, the key range bar, and the filter chip ([Inputs and Filters](#inputs), [MIDI Effects](#midifx)).
- **Plugin** (middle): the row's name and its share of the DSP load, the plugin and its maker, its **Control Links** button (the MIDI plug) and **Editor**, and under them the **FX** menu ([Audio Effects](#audiofx)).
- **Output** (right): **M** (mute), the two sends (**A** and **B**), the fader over a stereo meter, the clip light, the level, and the output pair ([Levels and Outputs](#levels)).

**Click the row's name** to type a new one (left empty, it's the plugin's name again). **Click the plugin's name** under it to replace the plugin: the row keeps its settings, MIDI and audio effects and what plays into it, and the new plugin starts from its defaults. This song's Control Links to the old plugin's parameters go.

**Editor** opens the plugin's own window. For a plugin without one, it opens StageHand's **generic editor** instead: a slider, switch or menu for each of its parameters, and the value as the plugin writes it (click it to type a number). Double-click a control for its default; Shift-drag a slider for finer steps. It only opens when you click Editor.

Each row has its own colour, as a stripe down its left edge and a tint across it. A sequence or looper that plays into a row takes the row's colour, so you can see what plays what.

**Removing a row:** the red X at its right end asks first. **Shift-click** the X to remove it at once.

A row whose plugin can't be found is kept as a placeholder, with the reason, so the song still plays. Install the plugin and open the set again.
:::

::: {.callout .callout-note .card}
## Adding Plugins {#adding}
StageHand finds CLAP plugins in the usual places: `~/Library/Audio/Plug-Ins/CLAP` and `/Library/Audio/Plug-Ins/CLAP` on the Mac, `~/.clap` and `/usr/lib/clap` on Linux, and anywhere `CLAP_PATH` names.
- **+ Add plugin** lists the instruments, then the note effects and the audio effects, greyed: note effects go in a row's MIDI FX menu, audio effects in a row's FX menu or on the rig's buses.
- **Right-click below the rows**, or click the **+** there, for the instruments alone.

The new row goes at the bottom. The first scan can take a moment; after that the list opens at once.

On Apple Silicon, a plugin built only for Intel can't be loaded: the scan skips it and says it's Intel only.
:::

::: {.callout .callout-note .card}
## Inputs and Filters {#inputs}
**The input menu** chooses what a row hears:
- **All inputs**: every keyboard and controller StageHand opened.
- **One device**, by name, with its protocol.
- **From other apps (MIDI 2.0)** and **From other apps (MIDI 1.0)**: StageHand's own inputs, which other apps (an on-screen keyboard, a DAW) can send to. Other apps see them as `MIDI 2.0 In` and `MIDI 1.0 In`; on Linux, under the clients `StageHand MIDI 2.0` and `StageHand` in the ALSA sequencer.
- **No live input**: for a row that only plays the sequences and loopers aimed at it.

A device that's unplugged shows in red, and the row hears it again when it's back.

**The key range bar** under the menu is the row's range of notes. Drag an end to move it, drag the middle to move the whole range, or click outside it to stretch the nearer end. Two rows with ranges side by side make a split; overlapping ranges make a layer.

**The filter chip** opens the filter panel: channels, groups (MIDI 2.0), the key and velocity ranges, and transpose, with Reset. Steppers take Shift for an octave or 10, and the wheel works too.

**An amber "!"** beside the badge means a MIDI 2.0 input feeds a MIDI 1.0 plugin, so per-note data is lost on the way.
:::

::: {.callout .callout-note .card}
## MIDI Effects {#midifx}
A row can run note effects (CLAP plugins that change MIDI, such as Retune) in front of its plugin. Everything the row hears goes through them, in order, then to the plugin. Their own audio isn't heard.

- **The MIDI FX menu**, beside the input menu, shows the first effect's name (and "+1" for each more), or "MIDI FX" when there are none. Its **Add a MIDI effect...** lists the note effects; a new one goes after the others.
- For each effect the menu has **Editor**, **Bypass** (the row hears its input directly), **Move up**, **Move down** and **Remove**. A bypassed effect's editor window says "(bypassed)" in its title, since the effect's own editor can't show it.
- With one effect, **E** beside the menu opens its editor.
- An effect that isn't installed shows in red. It's kept and saved with the rack, and the row's MIDI passes it by until it's back.
:::

::: {.callout .callout-note .card}
## Audio Effects {#audiofx}
A row can run audio effects (an amp, an EQ, a compressor, a phaser on this sound only) after its plugin. The plugin's sound goes through them, in order, then to the row's fader, its meter and its sends, so the buses hear them too.

- **The FX menu**, under **Editor**, works as the MIDI FX menu does: the first effect's name (and "+1" for each more), or "FX" when there are none; **Add an audio effect...**; and for each, **Editor**, **Bypass** (the sound goes around it), **Move up**, **Move down** and **Remove**. With one effect, **E** opens its editor.
- **They belong to the song,** saved in its rack, as the row's plugin is. Effects every song shares, whose tails should ring through a song switch, go on the [rig's buses](#buses).
- A row that's muted, or left behind by a song switch, rests only once its effects' tails have died away.
- An effect that isn't installed shows in red. It's kept and saved with the rack, and the row's sound passes it by until it's back.
:::

::: {.callout .callout-note .card}
## Levels and Outputs {#levels}
- **The fader** moves with your drag, not to where you click. **Shift** is finer, **double-click** returns to 0 dB, and the wheel moves half a dB. It stops at 0 dB on the way past.
- **M** mutes the row: its notes are released, new notes don't reach it, and once it's quiet the plugin rests, costing no DSP. A muted row is dimmed, except its M.
- **The sends, A and B,** feed the rig's buses, after the fader (before it, for a bus set to **Pre**: the send then shows "pre"). Drag up or down, use the wheel, or double-click to turn one on (0 dB) or off.
- **The clip light** latches red when the row's output clips. Click it to clear.
- **The output pair** ("out 1-2") is a menu when there are more than two outputs.
:::

::: {.callout .callout-note .card}
## The Rig's Buses {#buses}
The rig has **two effect buses**, A and B, between the rows and the dock. Each has two effect slots in series (a reverb, then an EQ, say), **M**, **Post / Pre**, a return fader with its meter, its output pair, and its Control Links. Either slot can be empty, and passes the audio on.
- Choose an effect from a slot's menu; **Edit** opens its window, and the MIDI plug beside it its [Control Links](#control-links).
- Rows feed a bus with their **send** of that letter.
- **Post / Pre**, under the rows' sends: where the rows' sends to this bus are taken. **Post** (the default): after each row's fader, so pulling a fader down pulls its send down too. **Pre**: before the fader, so the fader sets only the dry sound (fade a pad's dry sound out and leave its reverb). Either way, a muted row sends nothing.
- The return's Control Links button is at the strip's right end; the return fader takes a right-click too.
- The **master** fader, in the status bar, sets the level of everything on the main outputs. Double-click it, or a return fader, for 0 dB.

The rig is the same in every song of a set, so a song switch never reloads its effects. Each set keeps its own rig inside it; a new set starts with a copy of the rig in use.
:::

::: {.callout .callout-note .card}
## Transport and Click {#transport}
**Stopped**, the transport is at bar 1 and plugins see it stopped. **Running**, bar 1 beat 1 is the moment you pressed Start. Start and Stop from the toolbar, with **Space**, or from learned MIDI triggers.

**The MIDI button** beside Panic holds the transport's triggers (Learn Start/Stop, Learn Start, Learn Stop) and **Start on first note**: while stopped, the first note from the chosen input starts the transport, with beat 1 on that note.

**The ⋮ menu** after the beat lights. The count-in, the click and MIDI clock each open their own menu (▸), which shows what's chosen. **◂ Back** returns to the ⋮ menu.
- **What the lights count**: the beats (6/8 counts two, 7/8 seven), or every note.
- **Flash the window's edge on each beat**: the whole border flashes, brighter on the downbeat, readable from across the stage.
- **Count-in ▸** ([Count-in](#count-in)).
- **Click ▸**: off, or a level from -24 to 0 dB, and its output. The click has its own output, never mixed into the mains, so it can go to your in-ear mix while the PA gets the band. **Test the click** plays one blip, to check where it's heard.
- **MIDI clock ▸**: StageHand sends MIDI clock, so a drum machine, an arpeggiator or another app keeps time with it. Send it **to** a MIDI device or port, and/or tick **MIDI clock for other apps**, which makes a source named "StageHand Clock" for other programs to listen to. Like the click's output, this is the rig's choice, the same in every song.

The clock runs only while the transport runs: **Start** lands on bar 1 as you hear it (after any count-in), and after **Stop** nothing is sent until the next Start, unless you tick **MIDI clock while stopped** in the MIDI clock menu: then the clock keeps going at the tempo after Stop, so an arpeggiator or drum machine you start on its own (KeyboardEDO's Space, say) keeps StageHand's tempo. Start still comes just before the first clock when the transport starts. Choose a device that isn't plugged in and the clock goes there when it is. Set the receiver to follow external or MIDI clock.

The ⋮ turns amber when the click is on but its output isn't there, and the menu says why it's silent. On a Mac the click's device is joined to the main output's, which a Multi-Output or Aggregate Device can't be: put the mains on a single device.
:::

::: {.callout .callout-note .card}
## Count-in {#count-in}
Each song can count in before bar 1: **off, half a bar, 1 bar or 2 bars**, chosen in the ⋮ menu's **Count-in ▸** and saved with the rack.
- Start begins the count-in; **bar 1 lands right after it**, with everything that starts with the song.
- The count-in always clicks, even in a song whose click is off.
- The tempo shows "Count-in 2 … 1", and the beat lights turn amber.
- No count-in when the music is already going: a start on first note, or a song switch with the transport running.
- Stop during the count-in cancels it.
:::

::: {.callout .callout-note .card}
## The Sources Dock {#dock}
The dock at the bottom holds what makes notes besides your hands:
- **Inputs**: one chip per open MIDI input, lit as its messages arrive. A device that left is amber until it's back.
- **+ Sequence**, **+ Looper** and **Stop all** (which stops every sequence).
- **A row per sequence and per looper.**

The dock grows with its rows, up to a little over half the window, then scrolls.
:::

::: {.callout .callout-note .card}
## Sequences {#sequences}
A sequence is a loop of notes that plays into rows you choose, on top of their live input.
- **+ Sequence** asks for **MIDI 2.0 (EDO pitches)** or **MIDI 1.0 (note numbers)**, then where it plays: an existing row, a new row, or none yet. Then type its name.
- **Its row:** Play/Stop, its name (click to rename), where it plays (click to choose rows), **Edit**, a mini-map of its notes, **At Start**, **Rate** (units per beat, the tempo's beat: 4 is sixteenths in 4/4, 3 is eighths in 6/8), its length, **launch** (the next bar, the next beat, or at once), **Repeat**, and its MIDI triggers.
- **Play/Stop** waits for the launch point and blinks until then. Started while the transport is stopped, it starts the transport too, on beat 1.
- **At Start** sequences begin with the transport, however it's started: that's how a song's parts start together.
- **The MIDI button** learns a pad or pedal to start, stop or toggle it. One pad can drive several sequences.

Removing one asks first; **Shift-click** its X to remove it at once.
:::

<details class="disclosure">
<summary class="disclosure-title subtle">The sequence editor</summary>

::: disclosure-content
**Edit** (or a click on the mini-map) opens the sequence's own window. The strip on the left has Play/Stop, then sets the protocol (while it has no notes), the EDO and the note step 0 sounds at (MIDI 2.0), rate, length, launch, Repeat, the note-off offset, the **Swing** and **Slop** knobs, channel and group, and the length of new notes; then **Undo** and **Redo**, and a reminder of the gestures. The grid has one row per pitch, with the 12-tone black keys shaded so the familiar pattern shows at any EDO.

**Swing** delays every second unit of the loop: it is the share of a pair of units the first one takes, from 50% (straight) to 75%, and 67% is a triplet feel. **Slop** moves each note early or late at random, by up to 50 ms but never more than a quarter of a unit, and differently on every pass; the first note after Play is never moved. Neither changes the loop's length or the tempo. Drag a knob up or down (Shift: finer), or use the wheel; a double-click sets it back to 50% or 0 ms.

| Gesture | Where | Result |
|---|---|---|
| Click | empty cell | A new note |
| Click and drag right | empty cell | A new note, as long as the drag |
| Drag | a note | Move it (Shift locks to one direction) |
| Drag | a note's right edge | Change its length |
| Option-drag | a note | Copy it |
| Cmd-drag up or down | a note | Velocity |
| Right-click or double-click | a note | Delete it |
| Shift-drag | empty area | Select a rectangle of notes |
| Click, Shift-click | a note | Select it, add it to the selection |
| Delete, arrows | a selection | Delete, move by a unit or a step (Shift: a beat or an octave) |
| Cmd-A, Escape | | Select every note, clear the selection |
| Cmd-Z, Shift-Cmd-Z (or Cmd-Y) | | Undo, redo |

Notes sound as you add, click and move them, through the rows the sequence plays into. **Space** plays or stops it. The wheel scrolls up and down; Shift-wheel, or a sideways swipe on a trackpad (or a tilt wheel), scrolls sideways; Cmd-wheel zooms. Cmd-Q quits and Shift-Cmd-S saves the set from this window too.
:::

</details>

::: {.callout .callout-note .card}
## Loopers {#loopers}
A looper records the notes you play from one input into its rows, and loops them, in time.
- **+ Looper** asks what it records (an input) and which row it plays into, then its name.
- **Recording, no footswitch needed:** click the red **●** at the row's left. It blinks while it waits for the next bar (or beat), then records what you play. Click it again to end the loop (rounded up to the bar): it plays from the start at once. Click again to stop. A footswitch's tap does the same, and holding it while the loop plays records an overdub.
- **Its row:** the record/play button, its name, the bar, **● at Start**, **Undo** (the last pass), **Clear**, **Keep** (makes it a sequence, so it's saved), **Input**, **Q** (quantize), start (and stop) at the next **Bar** or **Beat**, its length (**Tap to end**: the next tap ends it, rounded up to the bar, or to the beat if you choose **Tap to end, rounded up to the beat**, shown as **Tap (beat)**; or 1 to 8, 12 or 16 bars, after which it loops by itself), and **Clean**, which skips the short wrong note a finger catches beside the right one.
- **● at Start** arms the looper by itself whenever its song comes in, so you can record a loop from the song's first bar without a tap. If the transport runs on through the song switch, recording starts on the new song's first bar; if it's stopped, the looper waits and records from when you start it (after any count-in). It never starts the transport itself. A tap, or the fixed length, ends the loop as usual. Turned on in the song you're in, it takes effect the next time the song comes in.
- **The bar beside its name** shows where the loop is while it plays (red while it records). A stopped loop that holds notes is filled dimly with its note count, so you can tell it from an empty one; **Clear** empties it.
- **Click a looper's row** to make it the current one: the one the footswitch drives, marked "(footswitch)" after its name.
- **What a looper records isn't saved**: each performance starts fresh. Keep it as a sequence to save it.
- Its red X removes it at once, without asking (nothing recorded is lost that would have been saved).
:::

<details class="disclosure">
<summary class="disclosure-title subtle">The looper footswitch</summary>

::: disclosure-content
One footswitch drives the current looper; it's optional. Learn it from the MIDI button in any looper's row (it's the same switch in every row and every song). A momentary switch (one that sends press and release) is needed for overdubs; a latching pedal gives taps only.

| State | Tap | Hold |
|---|---|---|
| Empty | arm: recording starts at the next beat or bar | |
| Armed | cancel | |
| Recording | end it (rounded up to the beat or bar) and play | |
| Playing | stop, at the next beat or bar | overdub while held |
| Stopped | play from the start, at the next beat or bar | |

A note played a little ahead of the downbeat is recorded on it. Stopping the transport stops every looper.
:::

</details>

::: {.callout .callout-note .card}
## The Set and Its Songs {#setlists}
A set puts racks in order, as songs, and moves between them without a gap. It always has at least one song: a new set starts with one empty song.
- **The set's row**, at the top of the window: the Unlikelyware logo, **|◀** and **▶|** for the previous and next song, where you are ("3/12"), the song's name (a menu of every song), "next: …" with a dot that's green once it's ready ("end of the set" after the last), the set's name, its MIDI button, and **?** for this page.
- **Adding songs:** File → **New song (a copy of this one)** adds a copy of the current song's rack after it, as a rack of its own ("So what 2"), and plays it, ready to change. **Import a rack...** copies a `.rack` you have into the set, after the current song.
- **The song menu** lists every song (a song with unsaved changes says so). Choose one to go to it. For the current song it also has: New song (a copy of this one), Add this rack again (a reprise: the same rack twice, so a change to one changes both), Move up, Move down, Rename in setlist..., and Remove from the set.... Removing asks first; the song's rack goes from the set when it's saved, unless another song uses it. The last song can't be removed.
- **Changes to the song list are part of the set**, saved with Cmd-S like everything else ([Files and Saving](#files)).
- **Set settings...** in the File menu chooses whether the transport keeps running across a switch (for medleys) or stops, whether a switch waits for the next bar or happens at once, and whether the old song rings out or is cut.
- **Check set** in the File menu reads and prepares every song in turn, without playing it, and lists what it finds (a plugin missing, a MIDI input not connected, a trigger that clashes) under the song in the song menu, in amber.

**Switches are instant.** The next and previous songs are prepared ahead, and the old song's reverb tails and held notes ring out. A note held across a switch keeps sounding until you let go.

**From MIDI:** the set's MIDI button learns Next, Previous and Program Change (program n goes to song n), so a foot controller can step through the set. They work in every song, and win over a song's own triggers on the same control.
:::

::: {.callout .callout-note .card}
## The Perform View {#perform}
**Perform** in the toolbar, or **Tab**, turns the window into what you want to see on stage, and Tab brings the rack back. Switching views never changes the sound.

It shows, large: the song and what's next, with big ◀ ▶ buttons; the beat, one box per pulse with the bar and beat in big digits; the count-in, very large, in amber; Start/Stop; the current looper; a large **Panic**; and the status bar. It hides the rows, the dock and everything that edits.

**Keys:** ← and → for the previous and next song, Space to start or stop, Tab (or the **Edit (Tab)** button) to go back. StageHand reopens in the view it was left in.
:::

::: {.callout .callout-note .card}
## Control Links {#control-links}
A Control Link ties a hardware control (a knob, a fader, an expression pedal) to a plugin parameter, a row's level, a send, a bus return or the master. One control with several targets is a macro.
- **Each row's Control Links button** (the MIDI plug beside Editor) opens its menu, with three ways to make one:
  - **Learn a Control Link from the editor...**: the plugin's window opens; touch a knob or slider there, then move the hardware control.
  - **Learn a Control Link from the list...**: pick the parameter from the plugin's list (type to filter it), or **Learn the row's gain** or a send; then move the hardware control.
  - **Make a Control Link, choosing its controller...**: pick the parameter (or the gain or a send), then the controller from a list (CC 1 Mod wheel, CC 11 Expression and so on), with no hardware needed. It starts on All inputs, channel 1; change those in the Control Link panel, which opens on it. A controller already in use is marked with what uses it.

  The status bar says what to do at each step.
- **Bus effects and bus returns** have a Control Links button of their own; **the bus return and master faders** also take a right-click.
- **All Control Links** (Cmd-L, the File menu, or the bottom of any Control Links menu) lists every link, this song's then all songs', with what each drives and whether it's waiting for pick-up, not connected or overridden. Click one to open it (**Done** comes back to the list), the red X removes it, and **+ New Control Link** makes one for anything: choose what it drives, then move the control or choose it from a list.
- **The Control Link panel:** **Listens to** shows the link's input, group, channel and controller as menus, to change any of them on screen (**Learn again** changes them by moving a control). Per target, a range (drag B, the control's bottom, and T, its top, either way round; Shift for fine) and a curve. Each link is **pick-up** (it waits until the control reaches the parameter, so the sound never leaps) or **jump**. **+ Add target** gives one control more to drive; **Remove** takes the link away.
- **Scope:** **This song** (saved in the rack) or **All songs** (saved in the rig: the mod wheel can drive a plugin's tremolo in every song that has that plugin). A row's links start as this song's, the buses' and master's as all songs'.
- A control used by a link goes nowhere else in that song's rows, unless the link passes it on (**Pass on too**). A control that a trigger uses (the transport's, a sequence's, the setlist's, the looper footswitch, Panic) can't be a link's too.

A level link works like a volume pedal after the fader: the fader doesn't move, and the two multiply.
:::

::: {.callout .callout-note .card}
## Panic {#panic}
**Panic** in the toolbar (and in the Perform view) stops stuck notes in every row: a note-off for every note StageHand knows is sounding, the pedals up, and All Notes Off on every channel.
- **Retuned keys go back in tune.** A key a MIDI 2.0 controller retuned (a per-note Pitch 7.25, as KeyboardEDO sends) is reset, so its next note sounds at its usual pitch. A note still ringing out keeps its pitch.
- **The transport, the click, sequences and loopers keep running**: a stuck note is no reason to lose the band's time.
- **Effect tails ring on.** **Press again within 2 seconds** to cut the sound too (All Sound Off, and every plugin and effect reset: the rows' instruments, their MIDI and audio effects, and the buses' effects), for runaway feedback or a plugin stuck making noise.
- **Learn a MIDI control** for it from the transport's MIDI button (Learn Panic). It's kept in the rig, the same in every song. There's no key for it, so a stray keypress can't cut the sound.
:::

::: {.callout .callout-note .card}
## DSP and Xruns {#dsp}
- **"DSP 23% · peak 41%"** in the status bar is the share of each audio period StageHand spends: the average and the worst block of the last second. It turns amber from 70% and red from 90%. At 100% the audio is late, which is an xrun.
- **Each row and bus** shows its own share, amber when one takes more than half the period.
- **Xruns** are counted since StageHand started, red for a few seconds after a new one. Click the count to reset it (after a soundcheck, say).

When the load runs high: mute rows you don't need in a song (a muted plugin rests), choose a larger buffer, or use lighter plugin settings.

**Buffer size and sample rate:** click either in the status bar for a menu. StageHand remembers the choice on this computer, for every set.
- **Buffer size** ("128 frames"): smaller plays with less delay but needs more DSP headroom. On a Mac it changes at once; on Linux it applies the next time StageHand starts (`--quantum` overrides it).
- **Sample rate** ("48000 Hz"): applies the next time StageHand starts, since the plugins run at the rate they were started at. Until then the status bar shows it in amber, for example "48000 Hz (88200 Hz next launch)". "The device's own" keeps whatever rate the output device is set to. On Linux, PipeWire sets the rate.
:::

::: {.callout .callout-note .card}
## Shortcuts {#shortcuts}
**In the rack window:**

| Key | Action |
|---|---|
| Space | Start or stop the transport |
| Tab | The Perform view, and back |
| Cmd-S, Shift-Cmd-S | Save the set (Save As for an untitled one) |
| Cmd-N | New set |
| Cmd-O | Open a set |
| Cmd-Q | Quit (asking first if the set has unsaved changes) |
| Cmd-L | All Control Links |
| Escape | Close a menu or panel; stop MIDI learn |

**In the Perform view:** ← → previous and next song, Space start or stop, Tab back.

**In plugin editor windows:** Cmd-Q quits and Shift-Cmd-S saves the set. Quitting from here, or with Ctrl-C in the terminal, doesn't ask: a saved set with changes is saved, and an untitled set's changes are lost.

**In the sequence editor:** see [The sequence editor](#sequences).

**With the mouse:** Shift for finer drags and bigger steps; double-click a fader for 0 dB; Shift-click a red X to remove without asking; right-click below the rows to add an instrument.
:::

::: {.callout .callout-note .card}
## Troubleshooting {#troubleshooting}
- **No sound:** check the row's meter moves when you play. If it doesn't, check its input menu and the light beside it, its key range and filter, and M. If the meter moves, check the output pair and the master.
- **An app's MIDI doesn't arrive:** send it to **From other apps (MIDI 2.0)** or **(MIDI 1.0)**, and choose that input in the row (or All inputs). From the command line, `--midi all` opens software and app sources too.
- **The click is silent:** open the ⋮ menu; it says why (no output chosen, the output isn't connected, its output can't be joined to the main output's, or the transport isn't running). On a Mac, "can't be joined" usually means the mains are on a Multi-Output or Aggregate Device: choose a single device for them.
- **A plugin is missing** (a placeholder row): install it, and open the set again. Its settings were kept. **Check set** finds every song with a missing plugin before the show.
- **Clicks and dropouts:** watch DSP and xruns in the status bar ([DSP and Xruns](#dsp)).
- **A stuck note:** [Panic](#panic).
- **A Control Link does nothing:** open it from **All Control Links** (Cmd-L). "Not connected" means its input isn't there: choose another under **Listens to**. "Waiting for pick-up" means the control hasn't reached the parameter yet: move it through the parameter's value, or set the link to **Jump**. "Off: this song has its own" means a This song link on the same control wins in this song.
- **Learning from the editor doesn't notice the knob:** a few plugins don't tell the host when a control is touched. Use **Learn a Control Link from the list...** instead.
- **The command line:** `stagehand --help` lists every option: `--list-plugins`, `--list-midi`, `--list-audio` (macOS), `--tone` to check the audio path, `--monitor` to see incoming MIDI, `--set` and `--rack` to open one, and `--no-save`.
:::
