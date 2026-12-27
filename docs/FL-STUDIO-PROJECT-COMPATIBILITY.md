# PitchNet project compatibility in FL Studio

## Сохранение и откат

При первом открытии старого проекта сохраните его под новым именем. PitchNet читает прежние захваты. При сохранении обычного VST3-проекта плагин выбирает формат для каждой дорожки отдельно. Если в записи много тишины или одинаковых фрагментов, формат v11 уменьшает файл без потери аудиоданных. В остальных случаях плагин сохраняет v10. При следующем открытии компактной копии FL Studio может потребоваться меньше памяти.

**Старые сборки с поддержкой только v10 не смогут восстановить захваты v11.** Если у вас уже есть подходящая копия до обновления, оставьте её для отката. Чтобы перенести новые правки в прежнюю версию, сделайте следующее до замены плагина.

1. Сохраните проект, проверьте наличие файлов сэмплов и закройте FL Studio. Предусмотрите место под копию и полноразмерные захваты.
2. Откройте PowerShell в папке установки PitchNet (по умолчанию `C:\Program Files\Stars Clique\PitchNet`) или в корне репозитория. Запустите [Open-FLCopyForV10Save.ps1](../tools/Open-FLCopyForV10Save.ps1) по примеру ниже, указав пути к своему FLP и FL64.exe. Если Windows блокирует скрипты, используйте [способ без скрипта](#cmd).
3. Скрипт создаст рядом файл с окончанием ` - PitchNet v10.flp` и откроет его в отдельном сеансе FL. Если такая копия уже есть, скрипт остановится. Проверьте имя открытого проекта, дождитесь загрузки всех плагинов и проверьте захваты.
4. **Нажмите Ctrl+S в этой копии и дождитесь окончания сохранения.** До этого шага созданный файл остаётся копией исходного проекта. Закройте FL, затем верните прежнюю сборку и открывайте только совместимую копию.

## Saving for an earlier build

Use **Save as** to keep the original when upgrading. On each ordinary VST3 insert, PitchNet uses compact v11 storage only when it reduces the size of the waveform pair. It otherwise writes v10. Both layouts preserve the captured and processed samples. The choice affects the stored PitchNet state inside the project. It does not bundle external sample files.

**A v10-only build cannot restore v11 captures.** To keep recent edits when downgrading, use the current build to save a v10 copy before replacing the plug-in. Save your work, verify that your samples are available and close FL Studio. Allow enough disk space for the duplicate and the full-size captures. Open PowerShell in the PitchNet installation folder (by default `C:\Program Files\Stars Clique\PitchNet`) or at the repository root and substitute your own paths.

```powershell
.\tools\Open-FLCopyForV10Save.ps1 -Project 'D:\Music\Song.flp' -FLStudioPath 'C:\Program Files\Image-Line\FL Studio 2026\FL64.exe'
```

The helper opens a fresh FL session with a sibling copy named `Song - PitchNet v10.flp`. An existing copy with that name is left untouched. Confirm the title, let the plug-ins load and verify the captures. **Press Ctrl+S in that session and wait for the save to finish.** This save writes the compatible state. Close FL before reverting the plug-in. Use the compatible copy with the earlier build.

The compatibility setting applies to projects saved in the FL process started by the helper. A normal launch uses automatic format selection again. The helper handles local FLP files. It leaves the installed VST3 and FL Studio settings in place.

<a id="cmd"></a>
## Без скрипта / Without a script

Если Windows блокирует скрипты, закройте FL Studio и создайте **отдельную копию FLP** в Проводнике рядом с оригиналом. Откройте новое окно командной строки (`cmd.exe`). Введите команды ниже, подставив свои пути к FL Studio и **копии**. Закройте окно командной строки. Убедитесь, что FL открыла копию, проверьте захваты, нажмите **Ctrl+S**, дождитесь сохранения и закройте FL Studio. Только после этого можно вернуть старую сборку. При следующем обычном запуске FL режим совместимости выключится.

If Windows blocks scripts, close FL Studio and use File Explorer to make a **separate FLP copy** beside the original. Open a new Command Prompt (`cmd.exe`). Run these two commands with your paths to FL Studio and the **copy**. Close the Command Prompt. Check the project title and captures in FL, press **Ctrl+S** and wait for the save to finish. Close FL before reverting the plug-in. Launching FL normally restores automatic format selection.

```bat
set "PITCHNET_SAVE_LEGACY_V10=1"
"C:\Program Files\Image-Line\FL Studio 2026\FL64.exe" "D:\Music\Song - PitchNet v10.flp"
```
