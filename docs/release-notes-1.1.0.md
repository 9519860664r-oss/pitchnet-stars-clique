## PitchNet (by Stars Clique) 1.1.0

A neural vocal pitch editor for VST3 hosts, now with a second plug-in that finds the key of the beat.

### Download

| File | What |
|---|---|
| **PitchNet-StarsClique-1.1.0-Setup.exe** | Installer for Windows 10/11 64-bit: PitchNet and PitchNet Key (VST3), standalone app, neural models, manuals |
| **PitchNet-StarsClique-Manual-EN.pdf** | User manual, English |
| **PitchNet-StarsClique-Manual-RU.pdf** | Руководство пользователя, русский |

The installer is not signed, so Windows may show an unknown publisher. Check it against `SHA256SUMS.txt`.

Back up your projects, close your DAW, run the installer, then rescan plug-ins. The plug-in is now called **PitchNet (by Stars Clique)**. Projects made with the old name open with it.

**Prerelease.** Tested with automated tests and a test host, not yet in a live FL Studio or REAPER session. [What was tested](https://github.com/9519860664r-oss/pitchnet-stars-clique/blob/1.1.0/docs/QA-2026-12-29.md)

### New

- **PitchNet Key**: put it on the beat, press **Send to PitchNet**, and every PitchNet in the project has the key, the A4 tuning and the off-pitch notes. **Several keys** places each key change at its time.
- **Leveling** in its own window: pull loud notes down and quiet notes up between two lines. LUFS, RMS and peak are shown.
- **Zoom square** in the corner of the editor.
- A new look, after PitchNet Key.
- Playback with the window open takes much less of the processor: 6.8 % of one core instead of 36 % on a three-minute vocal.
- Many fixes in undo, sound, saving, REAPER and settings.

Full list of changes: [CHANGELOG.md](https://github.com/9519860664r-oss/pitchnet-stars-clique/blob/1.1.0/CHANGELOG.md)

### License

PitchNet was created by [Session Loops and contributors](https://github.com/SessionLoops/PitchNet) and is based on [HachiTune](https://github.com/KCKT0112/HachiTune). This edition is a modified version by Goth Angel (Stars Clique). Free software under the GNU AGPLv3: if you share this program or a modified version, share the source code too and keep the credits. See NOTICE.md and THIRD_PARTY_NOTICES.txt. The GAME and PC-NSF-HiFiGAN model weights keep their own license, CC BY-NC-SA 4.0: see THIRD_PARTY_MODELS.md.
