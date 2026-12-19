# StageHand milestones

## Tests
- all: ninja -C build && ctest --test-dir build --output-on-failure

## M1: Linux platform
- [x] Engine: JACK audio (PipeWire), ALSA sequencer MIDI input (UMP mode, MIDI 1.0 and 2.0)
- [x] CLAP plugin hosting: load, activate, RT process, editor windows (X11)
- [x] Rack, setlist and rig files; sequences and looper
- [x] DGL rack view, sequence editor, file dialogs (zenity/kdialog)
- [x] Test suites: engine, session, rack/rig/setlist files, sequences, looper, beat-now

## M2: macOS port
- [x] Libraries and test suites build on macOS (no Linux deps, CI on both platforms)
- [x] Clock (`nowNanoseconds`) and app paths on both platforms
- [x] CoreMIDI input: two ports, hotplug, ids in ALSA shape, devices by name
- [x] CoreAudio backend: HAL IOProc, `--quantum`, click on aggregate device, device memory
- [x] CLAP bundle loader, plugin scan, editor windows (NSView in plain NSWindow)
- [x] Rack window on macOS: DGL on both platforms, Cmd shortcuts, DPF file dialogs
- [x] App bundle: `StageHand.app`, `Info.plist`, `.rack` as a package type
- [x] Click on macOS: say plainly when a click can't be joined to the main output. A main output that is already an aggregate (a Multi-Output Device from Audio MIDI Setup), or that already contains the click's device, can't be joined. Today the only message is "the joined device for the click didn't come up" (uw-core `CoreAudioBackend::makeAggregate`). Seen 2026-12-14: mains on a Multi-Output Device (BlackHole 2ch + MacBook Pro Speakers), click on MacBook Pro Speakers Done 2026-12-17, without detecting the device's kind: a failed join's notice names the mains' device and says a Multi-Output or Aggregate Device can't take the click, to put the mains on a single device; the ⋮ menu says "Silent: can't join its output to the main output's" (`clickJoinFailed`); help's Transport and Troubleshooting say the same. Making the click work with a Multi-Output Device as the mains isn't planned: rare on stage, and the click's own output already does that job
- [x] Click on macOS: stop the retry loop after a failed connect. Every device-list change retries, and making and destroying the private aggregate is itself a change, so it loops: repeated console lines, the main thread held up to 0.5 s each time, the IOProc restarted. Retry only when the list of devices really differs (`RackController::routeClick`) Done 2026-12-17: after a failed connect, a device-list change retries only if the devices, their ports or the mains' device differ (`testClickRetryAfterFailure`); choosing the output again always retries. Checked by hand 2026-12-17: mains on the Multi-Output Device, click on MacBook Pro Speakers: the message once, no stalls or dropouts, and a real change or choosing the output again retries once; mains on MacBook Pro Speakers, click on headphones, plays
- [ ] Signing, notarization, Developer ID entitlement for plugin loading
- [x] Icon (`resources/StageHand.icon`, compiled by actool)
- [x] Open-documents event (rack/setlist double-clicked in Finder). Setlist checked by hand on 2026-11-09
- [ ] DPF portal file dialog on Linux (replaces zenity/kdialog)

## M3: Performance features
- [x] Count-in per song; Perform view with large beat display
- [x] Panic: all notes off and pedals up, button and learned trigger; CPU and xrun display
- [x] Panic clears retuned keys: track keys sent Pitch 7.25, send Per-Note Management Reset to those only
- [x] Take the uw-core pin with Pitch 7.25 transpose (value moves with the key)
- [x] MIDI controllers to plugin parameters (knobs, faders, expression pedal), learned per rack or global (Control Links, learned from a hardware control)
- [x] Control Links made and edited graphically, not only learned from a hardware control: pick a controller and a parameter on screen, edit or delete an existing link, per rack or global. Before the 0.9.0 preview
- [ ] Velocity curves per row, or fixed velocity. After the 0.9.0 preview (a known gap in the README)
- [x] MIDI effects per row: plugin note/MIDI output (uw-core), the chain in the engine, Retune → StruckSynth test (docs/midi-effects.md)
- [x] MIDI effects in the rack file and the row's input side: MIDI FX menu, editors, bypass (docs/midi-effects.md, section 3)
- [x] MIDI clock out: to a destination and/or a published "StageHand Clock" source, Start/Stop with the transport, Song Position when joining (docs/sequences.md, section 8)
- [ ] MIDI out: program changes at song switch, click as MIDI notes
- [ ] Looper: controllers (sustain pedal) and pitch bend in loops
- [x] Pre-fader buses: a Pre / Post switch per bus, sends still after mute (docs/rig.md, "Pre-fader buses")
- [x] Audio effects on a row, after its plugin: an FX dropdown, saved in the rack (docs/rig.md, "Audio effects on a row")

## M4: Editor and later
- [x] House look and feel in the rack view: brand, house slider, dropdowns, sections (docs/look.md)
- [ ] House look in the Perform view and panels; knobs in the generic editor
- [x] Generic editor, first version: sliders, switches and menus for plugins with no editor of their own, opened only when chosen (docs/generic-editor.md)
- [ ] Generic editor: groups, search, typed text the plugin parses, rescan
- [ ] Reorganize the MIDI plugins UI: how a row shows and edits its MIDI effects (the MIDI FX menu, E, the generic editor)
- [ ] Backing tracks: an audio file per song, in time with the transport
- [ ] Song notes in the Perform view
- [ ] Undo for rack edits. After the 0.9.0 preview (a known gap in the README)
- [x] Sequence editor: horizontal scrolling by a trackpad's sideways swipe too, not only Shift+wheel, as Umpire's grid
- [x] Buffer size and sample rate menus in the status bar, kept per machine in audio.json: the buffer applies at once on macOS (next launch on Linux), the rate at the next launch, shown in amber until then (ReleaseUMP R2-20; checked by hand on the Mac 2026-11-09)
- [x] Buffer size menu checked on Linux (applies at the next launch through node.force-quantum; checked by hand 2026-12-17: the status bar, pw-top's QUANT and `--quantum` agree)
- [x] The 0.9.3 changes checked on Linux (2026-12-17, Ubuntu 24.04 under `pw-jack`): audio effects on a row, Pre-fader buses, the tempo in compound meters (a synced LSP delay reads 180 in 6/8 at 120) and the looper pass. Two left open, below
- [x] The 0.9.3 changes checked on the Mac, and MIDI clock out (to a device, "StageHand Clock", while stopped) and the ⋮ submenus on both Linux and the Mac (2026-12-18), with KeyboardEDO's arpeggiator following the clock
- [ ] A second Panic cutting a row effect's tail: DragonflyPlateReverb's tail rings on through a quick second Panic. Check with an effect of our own before deciding whether it's StageHand or the effect
- [ ] The click on a second output on Linux: untested, for want of a second device (a null sink isn't offered, as only physical ports are listed). Check with a USB audio adapter: playing there and not on the mains, then unplugging (amber ⋮, "Silent: its output isn't connected", no repeated messages) and plugging back in
- [ ] Control Links for a row's MIDI and audio effects (EDOSpread12's EDO, Retune's Steps): a link target, Learn from its editor, and the dialog. After the 0.9.0 preview (EDOSpread12 M4, 2026-11-09)
