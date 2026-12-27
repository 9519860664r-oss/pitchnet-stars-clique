# FL Studio Smart Disable

## Настройка в Windows

Закройте FL Studio и запустите установщик с поддержкой Smart Disable от имени пользователя, который работает в FL. Выберите компонент VST3. При первом запуске просканируйте плагины и добавьте **PitchNet (Stars Clique ver)** на канал микшера.

Установщик выключает **Wrapper → Processing → Allow smart disable** для этой версии PitchNet в текущем профиле Windows. У остальных плагинов и общей настройки **F10 → Audio → Smart disable** значения сохраняются. Обычное копирование папки VST3 пропускает настройку. Чистая установка на совершенно новом профиле Windows пока не проверена; механизм настройки, макрос и живое воспроизведение проверены в существующем профиле. Пока играет песня, PitchNet может выдавать обработанный вокал даже при тишине на входе.

Для проверки откройте меню слота в микшере. Пункт **Smart disable** должен быть недоступен и без галочки, в том числе после **Tools → Macros → Switch smart disable for all plugins**. Цепочка эффектов на канале и сам слот должны быть включены.

При первой установке сохраняется исходное состояние настройки. Если потом вы или FL снова разрешите Smart Disable, при обновлении появится запрос. «Да» вернёт защиту для новых экземпляров. «Нет» сохранит текущий выбор. Удаляйте плагин из той же учётной записи Windows.

### Ранее сохранённые проекты

Старый FLP может хранить своё разрешение Smart Disable и вернуть его для следующих вставок при закрытии проекта.

1. Сохраните работу и закройте старый проект.
2. Запустите **PitchNet - FL Studio Smart Disable** из меню «Пуск» или перетащите файл на `PitchNetFLProject.exe`.
3. Откройте созданную рядом копию с окончанием `- PitchNet Smart Disable OFF.flp`. Исходник остаётся на месте. Для копии нужно свободное место размером с проект. Если все экземпляры уже защищены, новая копия не создаётся.

Утилита проверена для FLP из **FL Studio 26.2.1.5875**. ZIP и другие версии она отклоняет. Для таких проектов сохраните отдельную копию в поддерживаемой версии или отключите **Allow smart disable** у старых экземпляров в обёртке и сохраните копию средствами FL. Если у новой вставки защита пропала, закройте FL и повторно запустите установщик. При запросе о восстановлении выберите «Да».

## Windows setup

Close FL Studio and run this build of Setup from the Windows account that runs FL. Select the VST3 component. Rescan and insert **PitchNet (Stars Clique ver)**. Setup turns off **Wrapper → Processing → Allow smart disable** for this VST3 processor in the installing user's profile. It leaves global Smart Disable and other plugins alone. Copying a VST3 folder skips this setup step. First installation on a completely clean Windows profile has not yet been validated. The configuration mechanism, macro and live playback were checked in an existing profile.

With the mixer's effect chain and slot enabled, the slot's **Smart disable** entry should stay greyed out and unchecked after **Tools → Macros → Switch smart disable for all plugins**. A silent input can still require playback of a captured take.

### Existing sessions

An older project can bring back its own wrapper setting and FL can remember that choice on unload. Close the old project and use **PitchNet - FL Studio Smart Disable** from Start, or drop one FLP onto `PitchNetFLProject.exe`. Open the new sibling copy. The tool leaves the original file intact. It requires space for one copy and skips protected projects in interactive mode.

The copy tool accepts only the verified **FL Studio 26.2.1.5875** FLP layout. For ZIPs or other builds, save a separate FLP in that version or disable **Allow smart disable** on the existing instances inside FL and save a copy. If new inserts are affected again, close FL and rerun Setup. Confirm the repair prompt if shown.

## Compatibility and verification

- The installer checks the processor identity against the installed module manifest. The project tool requires both the exact processor ID and the Stars Clique plugin name in a mixer slot. It changes two wrapper flags and verifies the resulting copy before publishing it. It does not decode plugin state.
- FL may save a slot request after its macro even when the wrapper disallows Smart Disable. The wrapper permission determines whether a project needs repair.
- Setup records the original setting, including an already disabled preference. If FL or the user later enables Smart Disable, an upgrade asks before turning it off again. A suppressed or declined repair returns setup exit code `22`. Profile configuration failure returns `21`. Uninstall restores a setting changed by Setup only if it is still off. Use the same Windows account for removal. An uninstaller elevated under a different administrator account cannot restore the original user's preference.
- Run `PitchNetFLProject.exe --check project.flp`. Exit codes are `0` for protected, `10` for permission enabled, `11` for no matching mixer insert, `12` for an unrecognized project or layout and `13` for I/O or other failures. Use `--copy source.flp new.flp` to write a new file with both flags cleared. An existing destination is never overwritten.
- For regression tests, run `packaging/windows/Test-FLProject.ps1` and `packaging/windows/Test-FLProfile.ps1` in Windows PowerShell. The profile tests need the installed bundle, a closed FL Studio and a temporary isolated test key. Check real-time host playback after a silent interval and a loop, with Smart Disable on globally. A rendered file alone cannot verify host scheduling during playback.

[FL Studio wrapper settings](https://www.image-line.com/fl-studio-learning/fl-studio-online-manual/html/plugins/wrapper.htm) · [FL Studio audio settings](https://www.image-line.com/fl-studio-learning/fl-studio-online-manual/html/envsettings_audio.htm)
