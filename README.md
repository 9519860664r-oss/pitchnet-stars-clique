<p align="center">
  <img src="docs/images/banner.png" alt="PitchNet Stars Clique Edition" width="100%">
</p>

<h1 align="center">PitchNet Stars Clique Edition</h1>

<p align="center">
  Free, open-source vocal pitch editor. Tune lead vocals and doubles together,<br>
  with natural phrasing and fully offline processing.
</p>

<p align="center">
  <a href="https://github.com/9519860664r-oss/pitchnet-stars-clique/releases/tag/2026.12.28-credits"><img alt="Version 1.0.0" src="https://img.shields.io/badge/Version-1.0.0-9B74E4?style=flat-square"></a>
  <img alt="Windows x64 VST3" src="https://img.shields.io/badge/Windows%20x64-VST3-C084FC?style=flat-square">
  <a href="LICENSE"><img alt="Code license AGPLv3" src="https://img.shields.io/badge/Code-AGPLv3-8098FF?style=flat-square"></a>
</p>

<p align="center">
  <b>Credits &amp; Memory Update · 28 December 2026</b><br>
  <sub>Plugin version 1.0.0 · Prerelease · FL Studio / REAPER</sub>
</p>

<p align="center">
  <a href="https://github.com/9519860664r-oss/pitchnet-stars-clique/releases/download/2026.12.28-credits/PitchNet-Credits-2026.12.28-Setup.exe"><img alt="Download for Windows" src="https://img.shields.io/badge/Download%20for%20Windows-EXE-8B5CF6?style=for-the-badge&logo=windows&logoColor=white"></a><br>
  <a href="https://github.com/9519860664r-oss/pitchnet-stars-clique/releases/download/2026.12.28-credits/PitchNet-StarsClique-Manual-EN.pdf"><b>User Manual (EN)</b></a> ·
  <a href="https://github.com/9519860664r-oss/pitchnet-stars-clique/releases/download/2026.12.28-credits/PitchNet-StarsClique-Manual-RU.pdf"><b>Руководство (RU)</b></a> ·
  <a href="#system-requirements">System requirements</a>
</p>

<p align="center">
  <sub>Based on <a href="https://github.com/SessionLoops/PitchNet">PitchNet</a> by Session Loops and contributors, derived from <a href="https://github.com/KCKT0112/HachiTune">HachiTune</a>. Modified by Goth Angel (Stars Clique) · <a href="https://t.me/GothAngelsss">Telegram</a>.</sub>
</p>

---

<p align="center">
  <img src="docs/images/stars-clique-notes.png" alt="Multitrack vocal editing in PitchNet Stars Clique Edition" width="100%">
</p>

## What you can do

- **Multitrack editing.** Work on several vocal takes in one window, with visible reference notes from other tracks.
- **Lead & doubles.** Align backing vocals to the lead with Unison and Timing, while retaining individual phrasing and vibrato.
- **Capture & edit.** Record straight from FL Studio, use ARA in REAPER, and adjust pitch, timing, formants, vibrato, drift and gain.
- **Natural vocal detail.** Control pitch transitions, consonants, breaths and sibilants.
- **Two processing modes.** Classic (PSOLA) on CPU or AI Resynthesis with the neural vocoder. No cloud processing.
- **Custom scales & two skins.** Choose your key, create key changes, and switch between Stars Clique and Classic.

<details>
<summary>See both interface themes</summary>

<table>
  <tr>
    <td width="50%"><img src="docs/images/stars-clique-main.png" alt="Stars Clique skin"></td>
    <td width="50%"><img src="docs/images/classic-skin.png" alt="Classic skin"></td>
  </tr>
  <tr><td align="center">Stars Clique</td><td align="center">Classic</td></tr>
</table>
</details>

## Download & install

**[PitchNet 1.0.0 — Credits & Memory Update (Windows x64)](https://github.com/9519860664r-oss/pitchnet-stars-clique/releases/download/2026.12.28-credits/PitchNet-Credits-2026.12.28-Setup.exe)** · ~154 MB · includes VST3, optional standalone application, models and both PDF manuals.

1. Close your DAW after backing up your projects.
2. Run the installer from your usual Windows account (administrator permission required).
3. Rescan plug-ins in the DAW and select **PitchNet (Stars Clique ver)**.

The installer is unsigned. [Verify SHA-256](https://github.com/9519860664r-oss/pitchnet-stars-clique/releases/download/2026.12.28-credits/SHA256SUMS.txt) · [Release notes](https://github.com/9519860664r-oss/pitchnet-stars-clique/releases/tag/2026.12.28-credits) · [Installation and compatibility guide](docs/FL-STUDIO-PROJECT-COMPATIBILITY.md).

> **Prerelease:** playback and package contents have been tested; a completely clean Windows-profile installation is not yet independently verified.

## System requirements

| | Requirements / recommendations |
|---|---|
| **OS** | Windows 10 or 11, x64 |
| **Host** | 64-bit VST3-compatible DAW, e.g. FL Studio or REAPER; standalone also included |
| **Storage** | About 400 MB installed, plus ~154 MB installer and space for project files |
| **Classic mode** | CPU-based; integrated graphics are sufficient for CPU processing |
| **AI Resynthesis** | DirectX 12 GPU with working DirectML and up-to-date drivers (Windows 10 1903+ or Windows 11) |

Suggested hardware for planning, not certified minimums:

| Session | CPU | RAM | AI GPU example |
|---|---|---|---|
| Light, 1–2 short takes | Core i3-10100 / i5-8400 | 8 GB | GTX 1650 (4 GB) |
| Typical multitrack | Ryzen 5 3600 or similar | 16 GB | GTX 1660 Super / RX 6600 |
| Heavy, 10+ long tracks | Ryzen 5 3600 or faster | 32 GB | RX 6600 / RTX 3060 |

Start with a DAW buffer of **128–256 samples** for mixing; actual performance depends on the project and hardware. [Technical tests and limitations](docs/QA-2026-12-27.md).

## Get started in FL Studio

1. Add PitchNet before reverb or delay on your vocal mixer inserts.
2. Click the pink **Transfer** ring to arm a take, or **Capture** to arm all eligible tracks. Play the vocals, then stop to analyse them.
3. Enable **Edit** for the tracks you want to tune. Use **Ghost** for reference tracks; select and group takes to use **Unison** and **Timing**.

For silent playback from captured takes, the installer configures PitchNet's FL Studio Smart Disable exception. Existing projects may need an adjustment as described in the [Smart Disable guide](docs/FL-STUDIO-SMART-DISABLE.md).

## User Manual / Руководство

| Language | Full illustrated manual | Quick start |
|---|---|---|
| English | [Read / download PDF](https://github.com/9519860664r-oss/pitchnet-stars-clique/releases/download/2026.12.28-credits/PitchNet-StarsClique-Manual-EN.pdf) | [Quick start](docs/GUIDE.md) |
| Русский | [Читать / скачать PDF](https://github.com/9519860664r-oss/pitchnet-stars-clique/releases/download/2026.12.28-credits/PitchNet-StarsClique-Manual-RU.pdf) | [Быстрый старт](docs/GUIDE.ru.md) |

Each manual has 27 pages covering installation, interface, capture, editing, lead and doubles, project compatibility and troubleshooting.

## What's new in this build

- Compact lossless storage for captured vocals.
- Reduced redundant memory copies and deferred spectral processing.
- Improved restoration of rendered Unison targets after reopening.

The December 28 build adds blue clickable resource names, Stars Clique first in Credits, and updated visual manuals. [December 28 QA](docs/QA-2026-12-28.md). The previous memory-update engine and model weights are unchanged. [Detailed changes](docs/RELEASE-2026-12-27-MEMORY.md) · [Technical QA report](docs/QA-2026-12-27.md).

## Developers

<details>
<summary>Build from source (Windows)</summary>

Use Git and Visual Studio with **Desktop development with C++**. The tested Windows build used CMake 4.2 and Visual Studio 2026. With Visual Studio 2022, use CMake 3.22 or newer and substitute `"Visual Studio 17 2022"` for the generator below. 

```powershell
git clone --recurse-submodules https://github.com/9519860664r-oss/pitchnet-stars-clique.git
Set-Location pitchnet-stars-clique
cmake -S . -B build -G "Visual Studio 18 2026" -A x64 -DPITCHNET_BUILD_TESTS=ON
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

CMake downloads ONNX Runtime and missing GAME models during configuration. DirectML is on by default. The VST3 uses the DAW’s audio device. Standalone ASIO support defaults to off.

The VST3 is in `build/PitchNetPlugin_artefacts/Release/VST3/` and the standalone app is in `build/PitchNet_artefacts/Release/`. To package both, compile [PitchNetStarsClique.iss](packaging/windows/PitchNetStarsClique.iss) with [Inno Setup 6](https://jrsoftware.org/isinfo.php). The script uses the .NET Framework 4 C# compiler to build the FLP utility and writes Setup to `Output/`. To refresh the manuals and installer artwork, run `python tools/docs/build.py` with Microsoft Edge installed. To rebuild only the PDFs, run `python tools/docs/build.py en ru`.

</details>

## License & acknowledgements

The source code is free and open under [GNU AGPLv3](LICENSE), like the upstream projects. Preserve copyright, licensing and attribution notices when distributing the code or modified versions; see [NOTICE](NOTICE.md).

The third-party model weights have **separate licenses**. GAME and PC-NSF-HiFiGAN retain [CC BY-NC-SA 4.0](CC-BY-NC-SA-4.0.txt), with attribution to OpenVPI / DiffSinger Community. The package is distributed free of charge. See [model licensing and provenance](THIRD_PARTY_MODELS.md) and [third-party notices](THIRD_PARTY_NOTICES.txt) for the applicable terms.

<details>
<summary>Full credits</summary>

- **Stars Clique Edition** (modifications): Goth Angel (Mikhail Mikhalchenko), Stars Clique. [Telegram](https://t.me/GothAngelsss).
- **PitchNet** (original authors): Session Loops and contributors: Jie Chen, 一支粉笔, KRKT, hrukalive, Steven Cooper, hyperrealist, 暗雨冥 ([SessionLoops/PitchNet](https://github.com/SessionLoops/PitchNet)).
- **HachiTune**: the HachiTune contributors ([KCKT0112/HachiTune](https://github.com/KCKT0112/HachiTune)), the project PitchNet is derived from.
- **Models**: [GAME](https://github.com/openvpi/GAME) and [PC-NSF-HiFiGAN](https://github.com/openvpi/vocoders) by Team OpenVPI, [FCPE](https://github.com/CNChTu/FCPE) by CN_ChiTu, [RMVPE](https://github.com/yxlllc/RMVPE) by yxlllc.
- **Libraries**: [JUCE](https://juce.com), [ONNX Runtime](https://onnxruntime.ai), [r8brain-free-src](https://github.com/avaneev/r8brain-free-src) by Aleksey Vaneev, the ARA SDK by Celemony Software GmbH and contributors.

</details>
