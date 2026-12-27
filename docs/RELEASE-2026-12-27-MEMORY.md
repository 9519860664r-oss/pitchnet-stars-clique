# Memory and Smart Disable update — 2026-12-27

Public source snapshot of `ac606791d46ddedd90acbd308d7476de90b2ce7a`. The DSP, editor, project serialization, tests and installer source match that development revision; the public branch retains existing licensing/provenance notices. Previous public releases remain available. The matching local installer is verified against its manifest (SHA-256 `B80AF7D6A5DA606CFA772521C8E7DF404485BDB39E465342BF5FBD7A571730D5`; unsigned). The refreshed R2 installer has SHA-256 `F0D0554E6889B0FDF5B272182ACA2D7F841FA0F10D2A21311FB2ADA860A139F4` and contains the updated PDF manuals. Neither installer is attached to this public source release yet. The R2 installer passed compilation; a separate file-only payload fixture verified 37/37 plug-in-type files and 39/39 full-type files. No fresh administrator installation has been executed. Do not mistake the previous installer for this revision.

## What's new / Что нового

- Lossless PCM packing of silent/repeated blocks where it actually reduces size; automatic choice between v10 and v11 per capture. Deferred spectral-data preparation; less redundant copying and render-buffer retention; preserve rendered unison pitch targets on reload.
- Упаковка тишины и повторяющихся блоков PCM без потерь, выбор v10/v11 только при выигрыше в размере. Ленивый расчёт спектральных данных, переиспользование буферов и сохранение цели Unison при повторном открытии. Алгоритм тюнинга и внешний вид не менялись в этом обновлении.
- Windows installation includes the PitchNet-specific Smart Disable profile mechanism; the global setting and other effects are not intentionally modified. Existing FLP files can retain a per-instance setting. Refer to [Smart Disable](FL-STUDIO-SMART-DISABLE.md).

## Reported validation / Отчёт о проверке

Prior developer verification on a duplicate 14-track FL Studio session with enabled effects, not a new run of this public snapshot. Numbers are specific to that project and machine.

| Metric | Previous | Optimised |
|---|---:|---:|
| FLP size | 954.8 MB | 218.6 MB |
| FL committed memory | 12.52 GiB | 11.07 GiB |
| Test-host memory peak | 2907 MiB | 1770 MiB |
| Whole FL average CPU | 13.07% | 12.70% |

The actual physical memory of the complete FL process rose by 298 MiB during that comparison. Plugin/test-host memory improved; do not promise an equivalent decrease in every FL session. The report records 39/39 automated tests, 430.42 seconds of live playback, and 76/76 checked windows without timing displacement. Maximum sample difference in live FL was 1.79 × 10⁻⁷ normalized amplitude; a separate stereo VST3 test was bit-identical. The profile helper passed 37 isolated checks, and the FLP helper passed 31 invocation checks. The reported Smart Disable exclusion survived the macro. Older-project/v10 rollback was tested. A fully clean-profile first-install run is not established by these figures alone.

В отчёте: 39/39 автотестов, 430 секунд живого воспроизведения, 76/76 контрольных фрагментов без сдвига. Физическая память всей FL в одном проходе выросла на 298 МиБ, несмотря на уменьшение памяти тестового хоста. Это не универсальная гарантия стабильности или снижения RAM. На 32 сэмплах отмечены редкие задержки у обеих версий; для тяжёлого сведения ориентир 128–256 сэмплов.

## System requirements / Системные требования

Windows 10/11 x64, 64-bit VST3 host; DirectML acceleration requires DirectX 12-compatible graphics and working DirectML; the system component is available on Windows 10 version 1903 or later and Windows 11 ([Microsoft documentation](https://learn.microsoft.com/en-us/windows/ai/directml)). Allow about 400 MB for the full Windows installation plus host/project space. Practical starting points, not certified minimums: light Classic projects, 4-core CPU/8 GB RAM; AI on one or two tracks, 4-core CPU/8–16 GB RAM and 4 GB VRAM as an initial sizing target; 10+ long AI tracks, 6–8 cores, 32 GB RAM, 6–8 GB VRAM recommended. CPU analysis and Classic are supported; this Windows AI Resynthesis build requires DirectML with a hardware graphics adapter. Performance depends on session length, other plug-ins, buffer and device. No guarantee for a particular hardware configuration.

Windows 10/11 x64 и VST3-хост x64; для DirectML видеокарта с DirectX 12 и работающий системный DirectML (Windows 10 версии 1903 или новее, Windows 11). Около 400 МБ под полную установку плюс место под проекты и копии. AI Resynthesis в этой Windows-сборке требует DirectML и аппаратный графический адаптер. Для лёгкого Classic ориентир 4 ядра/8 ГБ ОЗУ; для AI на 1–2 дорожках 4 ядра/8–16 ГБ ОЗУ и от 4 ГБ VRAM как стартовая оценка; для 10+ длинных AI-дорожек рекомендуются 6–8 ядер/32 ГБ ОЗУ/6–8 ГБ VRAM. Это ориентиры, а не проверенные минимумы.

## Upgrade and downgrade / Обновление и откат

Save As before upgrading; keep all external samples. A v10-only plug-in will not read v11 captures. Prior to downgrading use the new build's session-specific legacy save helper and **Ctrl+S in the copy**, close FL, then restore the previous plug-in. See [the step-by-step guide](FL-STUDIO-PROJECT-COMPATIBILITY.md). Never use the original session as a migration test. Copying the VST3 alone is not equivalent to running the matching installer with FL closed.

## Manuals / Руководства

- [English quick start](GUIDE.md) · [Русский быстрый старт](GUIDE.ru.md)
- [FL Studio Smart Disable / инструкция](FL-STUDIO-SMART-DISABLE.md)
- [v10/v11 compatibility / откат](FL-STUDIO-PROJECT-COMPATIBILITY.md)
- [Updated full manual EN (PDF)](PitchNet-StarsClique-Manual-EN.pdf) · [Актуальное руководство RU (PDF)](PitchNet-StarsClique-Manual-RU.pdf)
- Full manual HTML source is in `tools/docs/manual-en.html` and `tools/docs/manual-ru.html`. Both PDFs were rebuilt and all 42 rendered pages checked; revised chapters 2 and 14 clarify DirectML, the first-install test limitation, public links and separate model terms. The original local installer contains earlier manuals.

## Attribution and distribution

Retain [LICENSE](../LICENSE), [NOTICE](../NOTICE.md), [third-party notices](../THIRD_PARTY_NOTICES.txt), and [separate model provenance](../THIRD_PARTY_MODELS.md). Model weights are not automatically licensed under the code's AGPLv3; this snapshot adds no model weight changes. Verify the exact model inventory and redistribution rights before uploading a new installer. The released candidate should have a verified binary hash and correspond to this audited source.
