# PitchNet Stars Clique Edition · Quick start

**English** · [Русский](GUIDE.ru.md) · [Manual (EN)](PitchNet-StarsClique-Manual-EN.pdf) · [Руководство (RU)](PitchNet-StarsClique-Manual-RU.pdf)

Windows 1.1.0

**Stars Clique · Goth Angel** · [Telegram](https://t.me/GothAngelsss)

Open **Settings** or click the PitchNet logo and select **Credits**. In the standalone app, you can also use **File → About**. Click a link or select it with **Tab** and press **Enter**.

## 1. Install

- Use **Windows 10 or 11 x64**. The plug-in needs a 64-bit VST3 host. The standalone app runs without a DAW. Allow about **400 MB** for a full install, plus space for the installer, projects and backups.
- Check the [hardware guidance and measurements](../README.md#system-requirements) for a full DAW session. A smaller FLP does not guarantee lower physical RAM usage.
- DirectML acceleration for AI Resynthesis needs a **DirectX 12** GPU. Try a buffer of **128–256 samples** and increase it if playback crackles.

| Workload | Example CPU | Graphics |
|---|---|---|
| 1–2 short takes, 8 GB | Core i3-10100 or i5-8400 | Integrated for Classic, GTX 1650 4 GB for AI |
| Typical session, 16 GB | Ryzen 5 3600 or similar | GTX 1660 Super 6 GB or RX 6600 8 GB for AI |
| 10+ long tracks with AI, 32 GB | Six cores or more, Ryzen 5 3600 class | RX 6600 8 GB or RTX 3060 12 GB |

These are estimates. We have not measured a hardware minimum on these models. Analysis and Classic can use the CPU. Keep the bundled models installed.

1. Close your DAW. Setup is unsigned. Use a trusted copy and check its SHA-256 against `SHA256SUMS.txt`. Run `PitchNet-StarsClique-1.1.0-Setup.exe` from the account you use for FL Studio. Keep **VST3 plug-in** selected.
2. Rescan plug-ins in the DAW and add **PitchNet (by Stars Clique)** by **Session Loops**.
3. In FL Studio, check that **Wrapper → Processing → Allow smart disable** is off for PitchNet. Setup configures new inserts for this user without changing the global setting. Copying the VST3 folder skips this step.

| Component | Default location |
|---|---|
| VST3 bundle | `C:\Program Files\Common Files\VST3\Stars Clique\PitchNet (by Stars Clique).vst3\` |
| Models inside the bundle | `Contents\Resources\models\` |
| Shared models | `%ProgramData%\Session Loops\PitchNet\models\` |
| Standalone app and tools | `C:\Program Files\Stars Clique\PitchNet\` |
| Settings and custom scales | `%APPDATA%\PitchNet\` |

## 2. Capture vocals

**FL Studio and other hosts without ARA**

1. Insert PitchNet on each vocal channel before reverb and delay. Enable the mixer effects chain and slot. Open one PitchNet window.
2. Click the pink **Transfer** ring beside a track. On a selected track the ring toggles capture for the entire selection. The toolbar **Capture** button controls all eligible tracks.
3. Play the passage in the DAW, then stop or pause and wait for notes to appear. A loop jumping back also ends the take. To finish while playback continues, click **Transfer** again. Allow 0.5 seconds to 5 minutes per take.

**Save a project copy first.** Moving a clip leaves the original timing in PitchNet. Capturing only at the new position can leave the old phrase behind.

**To redo a phrase**, arm **Transfer** again and play only that section. The new capture replaces the overlapping passage. Ordinary playback leaves your take intact.

**To replace the entire take**, open the current track, right-click **Capture** and choose **Re-record**. This requires a single take with one replace range and no pending analysis or render. Play the new take continuously and stop. Cancelling or a failed analysis keeps the previous take. Both capture methods clear PitchNet’s undo history on success.

**REAPER with ARA** reads audio directly from an item or track. Add PitchNet as an ARA effect. If you see *Press Play once*, start playback briefly to let PitchNet read the other tracks.

## 3. Edit and match doubles

| Action | Result |
|---|---|
| Enable blue **Edit** or white **Ghost** beside a track | Edit multiple tracks together or show grey reference notes |
| Drag a note up/down or sideways with the Main Tool (`1`) | Change pitch or timing. The first movement locks the axis. Hold `Alt` to bypass the grid |
| Double-click a note | Snap to the nearest semitone or scale note, depending on the pitch grid |
| Enter a value in **Note Inspector** | Set pitch (`C3`, `+2`, `-30 ct`), modulation, drift, formant or level |
| Adjust **Slope L** or **Slope R** | Scale pitch variation at the start or end of the note. 100% preserves the original shape |
| Drag a diamond horizontally on the current track with the Main Tool | Set the area affected by that slope. Use `Shift` + wheel over the diamond or while dragging it to adjust **Fade** in ms for that note |
| Right-click the editor | Quantize Time, Align to Reference, Sibilants, Restore Original or Select Special |
| Click or drag across piano keys | Select all notes at one pitch or in a pitch range |
| Right-click the time ruler | Add a key change or show replace ranges for transferred audio |
| Put **PitchNet Key** on the beat, play it and press **Send to PitchNet** | Find the key of the beat and set it in every PitchNet of the project. Two switches add its A4 and its off-pitch notes |
| Turn on **Several keys** in PitchNet Key, play the song through or drop its file | It marks where the key changes. Send puts each key at its time on the ruler in PitchNet. Click a block to see its key. A dropped file counts from the start of the project |
| Press the button with bars in the toolbar | **Leveling**: pull the upper line down to lower loud notes, the lower line up to raise quiet ones. Where the lines meet, all notes are equally loud. A double-click resets it. Below: how much the notes change, LUFS or RMS, and peak |
| Click the PitchNet logo, **Show LUFS and Peak on screen** | Loudness of the track in the lower left corner of the editor. Click it to see RMS |
| Open the key menu | Choose a key, custom scale or A4 reference (400–480 Hz) |

Select the **lead and doubles** with `Ctrl` + click, then choose **Group selected**. The star marks the lead. Click a **D** to make that double the lead instead. Enable **Timing** to align syllables and **Unison** to follow the lead’s pitch while keeping each double’s vibrato. Set each strength independently. **Find doubles** suggests groups from analysed tracks.

To adjust one double by hand, leave **Edit** enabled only for that track. Show the lead with **Ghost**, then edit the pitch or curve of the note. Even at 100% Unison, each double keeps its own transitions and small differences in pitch.

## 4. Navigate and use shortcuts

| Input | Result |
|---|---|
| Wheel or `Shift` + wheel over the grid away from the diamonds | Scroll vertically or horizontally |
| `Ctrl` + wheel, `Ctrl+Alt` + wheel or pinch | Zoom both axes |
| `Ctrl+Shift` + drag / `Ctrl+Alt` + drag | Pan / zoom |
| Wheel over the time ruler or drag it up/down | Zoom time |
| Drag the square in the bottom right corner | Up / down: height of the notes; left / right: time. Right button: pan. Double-click: show everything, again: back |
| Double-click a scroll bar | Fit all or the loop range |

`1`–`4` tools · `Ctrl+Z` / `Ctrl+Y` undo/redo · `Ctrl+A` select all · `Ctrl+C` / `Ctrl+X` / `Ctrl+V` copy/cut/paste notes · `↑` / `↓` semitone, add `Shift` for an octave · `Delete` mute notes

Use the DAW transport in the plug-in. In the standalone app, `Space` plays or pauses and `Esc` stops. Click the logo for the loudness on screen, MIDI export and credits. **User manual and releases** opens GitHub. For this build’s PDFs, use the links above.

## 5. Save and reopen in FL Studio

Use **Save as** to keep the original FLP. Each VST3 insert saves lossless v11 audio only when smaller, otherwise v10. Keep external sample files with the project.

**Older v10-only builds cannot restore v11 captures.** Before downgrading, save your work, close FL Studio and [open a separate v10 copy](FL-STUDIO-PROJECT-COMPATIBILITY.md) with `Open-FLCopyForV10Save.ps1`. Check the filename and takes in the new session. **Press Ctrl+S and wait for the save to finish** to write v10. Close FL Studio before changing builds.

## 6. Troubleshooting

- **Audio drops out after silence.** Check the mixer slot and effects chain. An older FLP can restore its own [Smart Disable setting](FL-STUDIO-SMART-DISABLE.md). Close the project and run **PitchNet - FL Studio Smart Disable** from Start to create a protected copy for FL Studio **26.2.1.5875** FLPs. For ZIPs or other versions, disable **Allow smart disable** on each PitchNet instance manually and save a copy.
- **The export has an unfinished edit.** Wait until **Synthesizing** disappears before you render the song in the DAW.
- **No notes or only the original audio.** Check vocal routing and the **Transfer** ring. Right-click the time ruler and choose **Show Replace Ranges**. Outside these ranges, the DAW audio plays.
- **Missing models or GPU errors.** Close the DAW and rerun Setup to restore the complete bundle and shared models. If GPU inference fails, try CPU analysis and **Classic** resynthesis.
