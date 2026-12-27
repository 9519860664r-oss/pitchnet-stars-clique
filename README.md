<p align="center">
  <img src="docs/images/banner.png" alt="PitchNet Stars Clique Edition" width="100%">
</p>

<p align="center">
  <img alt="Platform" src="https://img.shields.io/badge/Windows-VST3-C084FC?style=for-the-badge">
  <a href="LICENSE"><img alt="License" src="https://img.shields.io/badge/license-AGPLv3-8098FF?style=for-the-badge"></a>
</p>

<p align="center">
  <b>PitchNet Stars Clique Edition · 1.0.0</b><br>
  Windows build <a href="https://github.com/9519860664r-oss/pitchnet-stars-clique/tree/perf/memory-20261227"><code>ac60679</code></a> · 2026-12-27<br>
  Edit vocal pitch and timing across tracks in FL&nbsp;Studio and REAPER. Match doubles to a lead while preserving each take’s vibrato and phrasing.
</p>

<p align="center">
  <sub>Based on <a href="https://github.com/SessionLoops/PitchNet">PitchNet</a> by Session Loops and contributors, which is based on <a href="https://github.com/KCKT0112/HachiTune">HachiTune</a>. Modified by Goth Angel (Stars Clique).</sub>
</p>

<p align="center">
  <a href="docs/GUIDE.md"><b>Quick start</b></a> ·
  <a href="docs/GUIDE.ru.md"><b>Быстрый старт</b></a> ·
  <a href="docs/PitchNet-StarsClique-Manual-EN.pdf">Manual (PDF)</a> ·
  <a href="docs/PitchNet-StarsClique-Manual-RU.pdf">Руководство (PDF)</a><br>
  <a href="#system-requirements">System requirements</a> ·
  <a href="#install">Install</a> ·
  <a href="CHANGELOG.md">What's new</a>
</p>

---

## About

**PitchNet** was created by **[Session Loops](https://github.com/SessionLoops/PitchNet) and contributors** (Jie Chen, 一支粉笔, KRKT, hrukalive, Steven Cooper, hyperrealist, 暗雨冥), building on **[HachiTune](https://github.com/KCKT0112/HachiTune)** by the HachiTune contributors. Their editor detects notes in vocal recordings and lets you move, stretch and tune them on a piano roll.

**The Stars Clique Edition** by **Goth Angel (Mikhail Mikhalchenko)**, Stars Clique, adds multitrack editing, capture from hosts without ARA, tools for backing vocals and the Stars Clique skin.

<p align="center">
  <img src="docs/images/stars-clique-notes.png" alt="PitchNet Stars Clique Edition" width="92%">
</p>

## Features

| Tool | What you can do |
|---|---|
| **Track list** | Edit several vocals together and show reference tracks as grey ghost notes. Capture from FL Studio or read audio directly through ARA in REAPER. |
| **Lead and doubles** | Adjust how closely doubles follow the lead’s pitch and timing, even with their editors closed. |
| **Note Inspector** | Enter a pitch such as `F#4 +10` or adjust vibrato, drift, formant and level. Shape pitch transitions at either end of a note. |
| **Sibilants** | Keep consonants and breaths natural when tuning or stretching notes. Adjust their balance per note. |
| **Keys and tuning** | Set a shared key, add key changes on the ruler or define a custom scale. Set A4 between 400 and 480 Hz. |
| **Local processing** | Detect pitch with FCPE, segment notes with GAME and render edits with Classic (PSOLA) or AI Resynthesis (PC-NSF-HiFiGAN). Audio stays on your computer. |

<table>
  <tr>
    <td width="50%"><img src="docs/images/stars-clique-main.png" alt="Stars Clique skin with a key change"></td>
    <td width="50%"><img src="docs/images/classic-skin.png" alt="Classic skin"></td>
  </tr>
  <tr>
    <td align="center"><sub>Stars Clique skin, with a key change on the ruler</sub></td>
    <td align="center"><sub>Classic skin</sub></td>
  </tr>
</table>

## Install

**Free Memory Update (R3, 27 December 2026).** [Download Windows x64 installer and EN/RU manuals](https://github.com/9519860664r-oss/pitchnet-stars-clique/releases/tag/2026.12.27-memory-r3). Source/audio engine is the tested ac60679 revision; R3 repackages the same VST3 and standalone with completed manuals and full model-license text. Read [release notes and QA](docs/QA-2026-12-27.md). Previous releases are distinct.

The R3 installer is unsigned. It contains the current English and Russian PDFs, separate model notices and the official CC BY-NC-SA 4.0 license. The VST3 and standalone are byte-identical to ac60679. Verify Setup against the release SHA256SUMS.txt:

```text
9957C1486EFF4C9221F655A8EC2046A764F568540E2C2AC72E14D273F553BA21
```

R3 compiled successfully. The isolated verification of matching file payloads passed **38/38** for VST3-only and **40/40** for full install. A new administrator install on a completely clean Windows profile has not yet been tested. See [QA audit](docs/QA-2026-12-27.md).

1. Save a separate copy of your project and close your DAW. Run `PitchNet-Memory-2026.12.27-Setup.exe` supplied with this build from the account you use for FL Studio. Setup needs administrator permission.
2. Keep **VST3 plug-in** selected. The installer includes the neural models. Select the standalone app if you also want to work outside a DAW.
3. Rescan plug-ins and add **PitchNet (Stars Clique ver)** by **Session Loops**.

**FL Studio Smart Disable.** PitchNet may need to play a captured vocal while the input is silent. Setup turns off **Wrapper → Processing → Allow smart disable** for new PitchNet instances in your Windows profile. It leaves other plug-ins and FL Studio’s global setting alone. Copying the VST3 folder skips this step. A fully clean Windows-profile first installation has not yet been verified; the profile mechanism and a real FL session with the global macro were tested.

Older FLPs can restore their own settings. Turn off **Allow smart disable** on each PitchNet instance and save a copy. For FL Studio **26.2.1.5875** FLPs, the [Smart Disable utility](docs/FL-STUDIO-SMART-DISABLE.md) can create that copy for you.

**Before downgrading or sharing with a v10 user**, [save a v10 copy in FL Studio](docs/FL-STUDIO-PROJECT-COMPATIBILITY.md) while this build is still installed. It reads older captures and can save them in a smaller, lossless v11 format. A v10-only build cannot restore v11 captures. Duplicating the FLP leaves its format unchanged.

## System requirements

- **Windows 10 or 11 x64.** The plug-in needs a 64-bit VST3 host such as FL Studio or REAPER. The standalone app runs without a DAW.
- **Storage.** Allow about 400 MB for a full installation, plus space for the installer, DAW, projects and backups. A Smart Disable copy needs the original FLP’s size again. A v10 copy can be considerably larger.
- **CPU and graphics.** Pitch and note analysis can run on the CPU. Classic (PSOLA) renders on the CPU. To enable AI Resynthesis in this Windows build, PitchNet must detect DirectML and a hardware graphics adapter. Use a [DirectX 12-compatible GPU](https://learn.microsoft.com/en-us/windows/ai/directml) with a current driver. The system DirectML runtime is available from Windows 10 version 1903 onward (or Windows 11); this does not establish an independently tested minimum OS build for PitchNet.

These are planning estimates. We have not benchmarked every configuration or established a minimum CPU, RAM or VRAM requirement.

| Vocal session | CPU example | RAM | Graphics example |
|---|---|---|---|
| Classic, 1–2 short takes | Core i3-10100 or i5-8400 | 8 GB | Integrated graphics with CPU analysis |
| AI Resynthesis, 1–2 short takes | Core i3-10100 or i5-8400 | 8 GB | GeForce GTX 1650 4 GB or GTX 1660 Super 6 GB |
| Typical multitrack session | Ryzen 5 3600 or similar six-core CPU | 16 GB | GeForce GTX 1660 Super 6 GB or Radeon RX 6600 8 GB for AI |
| 10+ long vocal tracks, stacked doubles and AI | Ryzen 5 3600 or faster | 32 GB | Radeon RX 6600 8 GB or GeForce RTX 3060 12 GB |

PitchNet limits background analysis and rendering to one job below 12 GiB of RAM or with four or fewer logical CPUs. It allows up to three jobs with at least 28 GiB and 12 logical CPUs, and up to two otherwise.

**DAW buffer.** For mixing, start at **128 samples** and try **256** if audio breaks up. We tested 14 instances in FL Studio 26.2.1.5875 x64 at 48 kHz. A separate 14-instance VST3 timing test saw occasional overruns at 32 samples and none at 64–512 in paired runs. That test excluded other instruments and did not measure ASIO dropouts.

**Measured in one FL Studio project.** After saving and reopening a copy with 14 PitchNet instances, the FLP went from 954.8 MB to 218.6 MB. Median private memory committed to the whole FL process fell by 1.45 GiB, while its resident working set grew by 298 MiB. These measurements come from separate sessions. A smaller file does not guarantee lower physical RAM use.

## Quick start in FL Studio

1. Add PitchNet to each vocal mixer insert before reverb and delay. Enable the mixer effects chain and the slot. Open one PitchNet window.
2. Click the pink **Transfer** ring to arm a track or a selection. The toolbar **Capture** button arms all eligible tracks (**Capture All**). Play the passage in FL Studio, then stop and wait for the notes to appear.
3. Enable **Edit** for tracks you want to change and **Ghost** for references. With the Main Tool, select a note on the current track. Drag a diamond horizontally to set how far the left or right pitch slope extends into the note. **Shift + wheel** over the diamond adjusts the fade. Over the piano roll background it scrolls sideways.
4. Select the lead and its doubles, then click **Group selected**. The star marks the lead. Click a track’s **D** to make it the lead. Adjust **Unison** for pitch and **Timing** for syllable alignment. To adjust just one double, leave **Edit** enabled only on its track and use **Ghost** for the lead.

**Save a copy before recording over a take.** Both methods clear PitchNet’s undo history on success.

- **Redo a phrase.** Arm **Transfer** again and play just that passage.
- **Replace the entire take.** On the current track, right-click **Capture** and choose **Re-record**. Play the full new take and stop. This option requires a single take with one replace range and no pending analysis or render.

## Build from source

Use Git and Visual Studio with **Desktop development with C++**. The tested Windows build used CMake 4.2 and Visual Studio 2026. With Visual Studio 2022, use CMake 3.22 or newer and substitute `"Visual Studio 17 2022"` for the generator below. Use the [public source branch](https://github.com/9519860664r-oss/pitchnet-stars-clique/tree/perf/memory-20261227).

```powershell
git clone --branch perf/memory-20261227 --recurse-submodules https://github.com/9519860664r-oss/pitchnet-stars-clique.git
Set-Location pitchnet-stars-clique
cmake -S . -B build -G "Visual Studio 18 2026" -A x64 -DPITCHNET_BUILD_TESTS=ON
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

CMake downloads ONNX Runtime and missing GAME models during configuration. DirectML is on by default. The VST3 uses the DAW’s audio device. Standalone ASIO support defaults to off.

The VST3 is in `build/PitchNetPlugin_artefacts/Release/VST3/` and the standalone app is in `build/PitchNet_artefacts/Release/`. To package both, compile [PitchNetStarsClique.iss](packaging/windows/PitchNetStarsClique.iss) with [Inno Setup 6](https://jrsoftware.org/isinfo.php). The script uses the .NET Framework 4 C# compiler to build the FLP utility and writes Setup to `Output/`. To refresh the manuals and installer artwork, run `python tools/docs/build.py` with Microsoft Edge installed. To rebuild only the PDFs, run `python tools/docs/build.py en ru`.

## Credits

- **PitchNet** (original authors): Session Loops and contributors: Jie Chen, 一支粉笔, KRKT, hrukalive, Steven Cooper, hyperrealist, 暗雨冥 ([SessionLoops/PitchNet](https://github.com/SessionLoops/PitchNet)).
- **HachiTune**: the HachiTune contributors ([KCKT0112/HachiTune](https://github.com/KCKT0112/HachiTune)), the project PitchNet is derived from.
- **Stars Clique Edition** (modifications): Goth Angel (Mikhail Mikhalchenko), Stars Clique.
- **Models**: [GAME](https://github.com/openvpi/GAME) and [PC-NSF-HiFiGAN](https://github.com/openvpi/vocoders) by Team OpenVPI, [FCPE](https://github.com/CNChTu/FCPE) by CN_ChiTu, [RMVPE](https://github.com/yxlllc/RMVPE) by yxlllc.
- **Libraries**: [JUCE](https://juce.com), [ONNX Runtime](https://onnxruntime.ai), [r8brain-free-src](https://github.com/avaneev/r8brain-free-src) by Aleksey Vaneev, the ARA SDK by Celemony Software GmbH and contributors.

## License

PitchNet Stars Clique Edition is free software under the [GNU Affero General Public License v3](LICENSE) (AGPLv3), like the PitchNet and HachiTune code it is derived from. You may use, study, change and share it. If you convey it or a modified version, you must provide the complete corresponding source under the same license and keep all copyright, license and attribution notices, **including the in-app Credits window**. See [NOTICE.md](NOTICE.md) for the attribution terms and [THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt) for third-party licenses.

Third-party pretrained model weights have separate terms and are not automatically covered by the code’s AGPLv3 license. GAME and PC-NSF-HiFiGAN retain [CC BY-NC-SA 4.0](CC-BY-NC-SA-4.0.txt), with attribution to OpenVPI / DiffSinger Community. The package is distributed free; no model weights are sold. This is not a claim of additional commercial redistribution rights. See [THIRD_PARTY_MODELS.md](THIRD_PARTY_MODELS.md).

This repository does not claim sole authorship of the derived work.
