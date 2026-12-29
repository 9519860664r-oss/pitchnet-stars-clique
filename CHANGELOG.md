# Changelog

## 1.1.0

- **PitchNet Key**, a new plug-in in the same installer. Put it on the beat: it finds the key, the A4 tuning and the notes that are off pitch, and sends them to every PitchNet in the project. Any key can also be chosen by hand.
- **Several keys** in PitchNet Key: it finds where the key of a song changes and puts every key at its time in PitchNet.
- The key is found by a small neural network trained on beats and whole songs. It runs on the processor, inside the plug-in.
- **Leveling** has its own toolbar button and a new window: every note at its loudness between two lines. The upper one lowers loud notes, the lower one raises quiet notes, and where they meet all notes are equally loud. It shows how much the notes change and the loudness of the whole recording (LUFS, RMS, peak).
- The loudness of the track can stay on screen, in the corner of the editor: LUFS (click it for RMS) and peak. Off by default: click the PitchNet logo, **Show LUFS and Peak on screen**.
- **Zoom square** in the bottom right corner, after the one in FL Studio, instead of two sliders and a button. Drag up or down for the height of the notes, left or right for time, across for both. The right button moves the view, a double-click shows everything and the next one goes back.
- New look, after PitchNet Key: panels differ by tone, without outlines. It is the only one now, and the choice of skins is gone.
- Fixed: Leveling was heard only after the next edit. Its preview now also moves the notes while you drag.
- The plug-in is now called **PitchNet (by Stars Clique)**. Its internal plug-in ID is unchanged. Setup removes the copy with the old name.
- A key set before anything is recorded is now saved with the project.
- New icon.

### Fixed
- **Projects.** The standalone app asks about unsaved changes before it closes or opens another project. A failed save no longer damages the previous file, and exports are written whole or not at all. In a DAW, `Ctrl+S` and `Ctrl+O` belong to the DAW again.
- **Undo.** Steps made before a split, merge, paste or reopened window work on the right notes. Undoing a drag gives Correct Pitch back the sung pitch. Add Random Deviations is one step. Merging no longer takes out another note that starts at the same place.
- **Sound.** Output Gain and Dry/Wet move without clicks. Peaks above 0 dBFS reach the mixer unclipped in REAPER. The end of a take no longer cuts the track to silence. Releasing one note and dragging the next no longer plays the first.
- **Long recordings.** RMVPE pitch no longer runs late, a little more with every chunk.
- **REAPER.** Audio changed in the project is read again without reopening it. A clip keeps the key chosen for it. A track that cannot be analysed no longer holds up the others.
- **Quantize Time** follows the bars of the song, keeps notes joined when the second starts with a sibilant, does not squash two notes that land on one line, and can move its own notes again.
- **The key of a take** depends less on chance when a note lies between two semitones, and is right more often. For the key of the beat, use PitchNet Key.
- **Snapping** follows key changes, also when notes of several tracks are dragged together.
- **Note Inspector** names notes by the project's A4. Note Off, clicked again, brings notes back at their level.
- **Settings.** Two open windows no longer undo each other's settings. Brightness and the size of the standalone window are kept. Opening Settings no longer picks another graphics device.
- **Toolbar.** A long key name no longer covers the tools. The window cannot be made too narrow for them.
- Spanish, Japanese, Korean and Chinese translations are complete.
- If the old plug-in is in use during setup, setup says so.

## Credits and links (2026-12-28)

- Stars Clique appears first in Credits. Open the [Telegram channel](https://t.me/GothAngelsss) from Settings, Credits or the standalone About window.
- Blue resource names in Credits, third-party notices and update notes open in the default browser. Hover for the address or use Tab and Enter to open the link from the keyboard.
- Updated both 27-page manuals with visual controls, key and tuning, note editing and lead/doubles. Model-license notices remain included.

## Free distribution packaging R3 (2026-12-27)

- Published the tested ac60679 Windows binary in a repackaged installer with both updated manuals, upstream model attribution, and the complete CC BY-NC-SA 4.0 text. No audio-engine, weights, VST3 or standalone binary changes.

## Documentation and installer R2 (2026-12-27)

- Updated both EN/RU manuals, requirements, compatibility and public links. R2 installer repackages the same verified ac60679 VST3 and standalone modules; no DSP changes.
- Add separate model provenance to installer source and clarify clean-profile validation limits. Isolated file-only payload fixture: 37/37 VST3-type and 39/39 full-type files verified.

## Windows memory update (2026-12-27)

PitchNet Stars Clique Edition 1.0.0 · Windows x64 · [`ac60679`](https://github.com/9519860664r-oss/pitchnet-stars-clique/tree/perf/memory-20261227)

- Smaller VST3 saves use lossless storage for silence and repeated audio blocks. Projects keep their captured and rendered samples. The plug-in reads existing captures and skips compression when it would increase the file size.
- Editing now prepares spectral data when needed, reuses unchanged waveform data for undo, and frees the outgoing render after the transition. Full-wet playback skips an extra copy when the render covers the entire block.
- Reopening a saved project preserves the pitch target of an already rendered unison edit. This avoids unnecessary renders caused by rounding.
- **Keep your original project.** Before switching to an earlier v10-only build, [save a compatible FL Studio copy](docs/FL-STUDIO-PROJECT-COMPATIBILITY.md) with the current plug-in.

## Earlier Windows updates

- **FL Studio Smart Disable.** Setup turns off **Allow smart disable** for new PitchNet instances in the installing user’s profile. For existing FL Studio 26.2.1.5875 projects, the [FLP utility](docs/FL-STUDIO-SMART-DISABLE.md) creates a corrected copy and leaves the original intact.
- **Capture.** The toolbar **Capture** button arms all eligible tracks. **Transfer** can redo just a phrase. Right-click **Capture** and choose **Re-record** to replace a single take on the current track. Cancelling or failing analysis keeps the previous take.
- **Pitch editing.** Drag a note’s diamond handles to set the edge zones. **Shift + wheel** over a diamond changes the transition width. Reopening a project preserves manually drawn pitch curves and linked edits on doubles.
- **Analysis and playback.** PitchNet skips digital silence during analysis, limits background work according to memory and CPU count, and keeps captured vocals playing through silent inputs when the host continues processing. The Windows VST3 bundle includes its models.

## 1.0.0 — Stars Clique Edition (2026-10-29)

The first release of PitchNet Stars Clique Edition: changes by Goth Angel (Stars Clique) on top of
[PitchNet](https://github.com/SessionLoops/PitchNet) 0.7.2 by Session Loops and contributors, which is
based on [HachiTune](https://github.com/KCKT0112/HachiTune). Everything below is new in this edition;
the pitch detection, note segmentation, vocoder and editor they are built on are the original authors' work.

### Tracks and multitrack editing
- REAPER: Edit on any track edits it together with the active one; its clips appear on the timeline as editable windows (the view switches to Track).
- REAPER: the track the window shows can be switched off or made a ghost too, as in hosts without ARA. Group and Unison/Timing changes are saved into the REAPER project once they stop, not on every slider step.
- The Up/Down arrow keys move the selected notes of every track being edited, not only this window's.
- Track list in every window: a window mark for this window's track, blue **Edit** pill, white **Ghost** pill, pink **Transfer** ring. Open by default.
- Edit is an on/off switch: any number of tracks can be edited at once. The window's own track can be switched off or made a ghost.
- Select tracks like in a DAW: click, Ctrl+click to add or remove, Shift+click for a range. Edit, Ghost and Transfer on a selected track change every selected track at once.
- Edit another track while its own window is open; changes appear in every window at once.
- Ghost notes are grey waveform blobs, lighter the closer they are to the key. Double-click a ghost note to swap the two tracks' roles.
- Highlight track affiliation: other tracks turn grey while you click a note.
- Editing Mix fader, Spread Unison Tracks, Use DAW Track Color.

### Lead and doubles
- Groups of a lead and its doubles: select the tracks and press Group selected (click a D to make that track the lead), or Find doubles suggests groups from the tracks' notes. Ungroup takes every selected track out. The lead has a star, doubles a "D", each group its own colour.
- Unison switch per group: the doubles take the lead's notes, by a strength of 0-100 %, live, even with their windows closed. Each double keeps what makes it a separate singer: its own vibrato, jitter, slides and note transitions. It takes only where the lead's notes sit and how they drift, and the lead and double are compared at the moments they sing the same sound (as Timing finds it), so a double sung a little early or late still gets the right note. The correction changes smoothly from note to note, at the double's own transitions: no jumps, spikes or clicks between notes. Octave doubles stay in their octave. The last few cents stay the double's own, so stacked doubles sound like people, not copies. The lead's sibilants (an "s", the "th" of "the") never set a double's pitch. Where the lead is silent, or a double note is more than about 3.5 semitones from it (another syllable, not a missed note), the double is left alone. Off, or out of the group: back to their own pitch.
- This window's own track is now marked with a small window instead of the star.
- Timing switch per group: the doubles line up with the lead syllable by syllable. They are matched by the shape of the sound (spectrum, loudness, onsets), not just by note starts, and the sound warps inside a note where a syllable is longer or shorter than the lead's. Differences under about 23 ms stay, so the doubles still sound sung. Strength 0-100 %, at most 300 ms of shift, live, even with their windows closed; sibilants move without stretching. Timing is lined up first, then the pitch. Off puts every note back on its own timing.
- REAPER (ARA) has the same lead and doubles as hosts without ARA: groups (Group selected, Find doubles, Ungroup, make lead), Unison and Timing across tracks, live, saved with the REAPER project. The group's clips are analysed by themselves once REAPER allows reading them (after the song has played once).
- Rendering uses the fast GPU: unless you picked a device yourself (parameters panel), every track renders on the GPU Windows treats as high-performance (the CPU when there is no discrete GPU). The editor window used to render on the CPU, or on a laptop's integrated graphics, while closed tracks used the fast GPU: a whole-song render of the lead took 30 s instead of 14 s, and rendering on the graphics chip that draws the screen froze the window for a second at a time.
- Doubles follow the lead much sooner: they start rendering about 0.2 s after a lead edit, together with the lead, instead of after its render. Editing in a group no longer freezes the window while whole projects are copied, and memory no longer grows with every edit of a lead in unison.

### Classic engine (PSOLA)
- Classic now renders every track: tracks whose window is closed, doubles following their lead and REAPER clips used to render with AI whatever was chosen. One engine choice for all tracks, kept in the settings.
- Switching AI / Classic renders the edited notes of every track again with the new engine (windows open or closed, doubles, REAPER clips): before, what was already rendered kept the old engine, and a later edit mixed both engines in one track.
- Classic no longer needs the AI model: it renders even when the model is missing or failed to load, and the model is not loaded at all while Classic is chosen.
- After a Transfer take, or when loading audio, a model that failed to load no longer stops the analysis half-way (progress stuck, notes not shown); with AI it now loads in the background.

### Sibilants
- Sibilants (s, sh, f, t, k and breaths) are found at the start and end of every note and drawn hatched (Show Sibilants). A breath can be a hatched note of its own.
- A note moves with its sibilants, but they keep their original sound when the pitch changes (short t and k too) and their length when the note is moved or stretched: "sweet" stretched sounds s-weeee-t.
- Quantize Time and Align to Reference place a note's musical start after its sibilant, not at the "s".
- Right-click the editor, Sibilants: Show Sibilants, find them again, set a sibilant from the note start to the click or from the click to the note end, remove them (they are then pitch-shifted too), and Sibilant Balance from -100 % (sibilants muted) to +100 % (only sibilants).

### Recording (Transfer) in hosts without ARA
- Arm any number of tracks from one window and record them all in one pass.
- Pause or stop finishes every armed take; the jump back at a loop end finishes the take too.
- Punch in/out during playback; re-recording from any point replaces only that section.
- Replace Ranges on the time ruler: show, drag the edges, set to notes, reset.

### Editing
- Pitch Modulation (Note Inspector, Modulation) scales only the vibrato and jitter of a note: 0 % removes them and keeps the note's slow drift (that is Drift). The first and last frames keep their pitch, so a note with more or less modulation never steps against its neighbour.
- Main tool: axis locked by the first movement, double-click snaps to the scale (Alt keeps the offset), Alt drags without the grid; moving to another beat keeps the offset from the beat.
- Note Inspector: pitch as a note name, cents or Hz, modulation, drift, formant, amplitude and Note Off; "–" when the selected notes differ.
- Note Inspector: two more fields, Slope L and Slope R, for the slope of a note's start and end in semitones. A double-click on a field's name puts that value back to its default.
- Every selected note has a thin white frame, a single clicked note too (before, one selected note looked like any other).
- The six buttons around the note under the pointer: pointing at one shows its name and the note's value above the note (for example "Modulation 100 %"), and a drag shows the value in the same place. A double-click on a button puts its value back to the default. A click that changes nothing no longer leaves an undo step.
- Muted notes show only their outline.
- Copy, cut and paste notes with their audio, inside a track and between tracks.
- Selection: Ctrl+click, Shift+click range, Ctrl+Shift box, by pitch on the keyboard (double-click for every octave), Invert, Restore Last Selection, Select Special.
- Pitches selected on the keyboard are shown as a band across the whole timeline, drawn like the selection box, until the selection changes.
- Ctrl + right-drag over the keyboard or the notes, from one pitch to another, selects every note in that range of pitches.
- Pitch drawing: the curve runs smoothly through every point; it is level only at a peak, a dip and the two ends, so a point on a slope no longer makes a step. At the first and last point the old curve bends into the drawn one over about 70 ms instead of jumping to it. Undo while drawing takes back the last point; before, it cancelled the whole drawing and also undid the edit made before it.
- Selection on the keyboard: drag along the keyboard to select a range of pitches (Shift adds, Ctrl removes), Ctrl+click a key to add or remove its pitch, and with the cycle on only notes inside it. Select Special adds Same Pitch in All Octaves, Fifths Above and Below in All Octaves, Same Beat in All Bars, Notes in Cycle and Notes Outside the Key. Select All, Invert, the keyboard and Select Special work on every track open for editing.
- Restore Original by category, Whole Track: Undo All Changes, Add Random Deviations.
- Soft and hard note boundaries; Pitch Lines background.
- Arrow keys move notes by a semitone, Shift+arrows by an octave.

### Macros
- Correct Pitch with "don't touch manual edits" and remembered values per note.
- Correct Pitch opens with the value applied to the selected notes, or 0 when none was applied: cancelling, undo and Restore Original no longer leave 100 behind.
- Correct Pitch: with Snap to Scale on, notes go to the nearest note of the key in force at each note (key changes, custom scales with cents); off, to the nearest semitone. Both follow the A4 reference pitch.
- Quantize Time: groove reference Auto, 1/1 to 1/32 with triplets, or another track.
- Align to Reference: line backing vocals up with the lead (timing, optionally pitch and level) and tune to it in unison or an interval.
- Leveling.

### Key and tuning
- Rows follow the key: notes of the key are light rows, the rest dark (like a scale highlight in a DAW piano roll), key changes included. Custom scales show a dashed line at each detuned note.
- Note colour shows how well a note hits the key: blue exactly on a note of the key, through violet and pink to red half a semitone or more away; a note outside the key is red. The overview strip uses the same colours.
- One key shared by every track and window.
- Key-change markers on the time ruler.
- Reference pitch A4 from 400 to 480 Hz.
- Custom scales: choose notes, detune each in cents, name and save them, use them for snapping and Correct Pitch.

### Navigation
- Wheel scrolls vertically, Shift+wheel horizontally, Ctrl+Alt+wheel or pinch zooms both axes.
- Ctrl+Shift+drag hand, Ctrl+Alt+drag zoom tool, drag the ruler to zoom time.
- Double-click a scroll bar to fit all; Ctrl+Shift+double-click a note to zoom to it; Ctrl+Alt+double-click for the previous zoom.
- Wider zoom range on both axes. Auto-scroll pauses while notes are selected or after manual scrolling.

### Look
- New **Stars Clique** skin: deep violet glass, vector icons, piano-style rows shaded by key. The **Classic** skin is still available.
- Logo menu: change skin (remembered), export MIDI, user manual and releases, credits.
- Multi-track MIDI export (one channel per track).

### Speed
- The editor draws much faster with several tracks open. Before, with six tracks a full redraw took 150-175 ms (about six frames a second) and every playhead step 12 ms; now the playhead costs under 2 ms, scrolling only moves ready images, and zooming stretches them until it stops.
- Only notes in the redrawn area are drawn, and each note's waveform shape is kept instead of being rebuilt on every redraw.
- The background waveform no longer rebuilds on every pitch drag or edit of another track, and builds about five times faster.

### Sound and fixes
- The two buttons under a hovered note (audition and restore) were drawn as blank squares in the Stars Clique skin; they are round icon buttons now.
- Saving: a project saved again with nothing changed since the previous save (an autosave counts) stored an empty plug-in, which reopened with no audio and no notes. The state is now stored in full on every save.
- Fixed a resynthesis timing offset of about 11 ms.
- Breaths, rasp and other unpitched sounds stay as in the original.
- Fewer octave errors on rough voice.
- FL Studio: every PitchNet instance is listed with its mixer channel name.

### Other
- The standalone app checks this repository's GitHub releases for updates.
- Credits window with a link to the releases page.
- User manuals in English and Russian (PDF).
