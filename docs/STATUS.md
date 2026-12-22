# Scrapland on Nintendo Switch — hardware tests

[Switch scene profiles / Профили сцен Switch](SCENE_PROFILES.md)

[README](../README.md) · [Русский](#русский) · [Workspace](WORKSPACE.md)

## English

### Current playability blocker: incomplete shader coverage

**22 December 2026 · clean public main at ea212b8.** A clean checkout built the NRO and its initial shader library entirely from the owner's original Xbox data and the documented tools. The automated Windows host reached early Orbit, passed the 128-frame DSP replay, and compiled 23 distinct shader programs from scratch. This new build has not yet been run on Switch.

The library does not cover the full campaign. The current Switch renderer stops on a missing shader and requires transferring an NVPC record to Windows, regenerating the library and copying it back to the SD card. This is a release-blocking usability limitation, independent of the frame-rate improvements documented below. The project is experimental and not recommended for a normal playthrough until missing shaders can be handled without manual PC intervention.

### Source-independent build: startup smoke test

**21 December 2026 · NRO SHA-256 prefix f1b326f1249a.** The full game NRO linked in an isolated source copy without donor checkouts (GP AOT and native XMV ON). On Switch Lite the installed hash matched; the intro played, the game loaded into a ship scene, and opening pause worked. The test did not verify audio quality, sustained frame rate or campaign completion.

### Earlier profiles24 measurements

**December 2026 · profiles24.** On the same Parking spawn view, the on-screen counter went from 19.6 to 30.4 FPS and from 750 to 318 draws after restoring hangar visibility rules. The profiles24 snapshot was taken with CPU at 1326 MHz, GPU at 307.2 MHz and memory at 2133 MHz. In Orbit, a view facing a closed door showed 30.4 FPS and 435 total draws. The engine's portal list contained the player's room and one adjacent corridor. Draws are counted for the whole frame. These are snapshots of individual views. Club performance on profiles24 still needs a hardware check.

### Earlier hardware tests

**December 2026 · Local test build panel22.** The Switch game target in this repository uses ARM64 code generated from the original Xbox executable and a deko3d renderer. The tests below include local changes outside Git. A build from a clean checkout will differ from panel22. No game files or playable binaries accompany this report.

### What was tested on hardware

| Area | Observed on Switch | Still open |
| --- | --- | --- |
| Parking and Outskirts | Loaded a save, walked to a ship, boarded it and flew through the force field into open space. | Distant geometry can pop in. Some views reveal gaps in walls and the background. |
| Orbit | Changing the Objects setting improved performance in the tested view after early room culling was added. | No controlled comparison in the heavy window view on profiles24. |
| GamblinDen | Changing stencil shadow distance reduced frame time in a view through the grille towards the dance floor. | Low can remove a broad shadow cast by a distant object onto nearby surfaces. |
| HUD and cutscenes | Tested widescreen layout and the lower-right display. | Check content alignment, cinematic bars and intermittent flashing at the left edge. |

In Parking, the floor and landing pad were both submitted even when the markings disappeared. Temporarily bypassing the pad's depth comparison restored the markings. Restoring the comparison made them disappear again. A later shader change keeps vertex depth unclamped until rasterization. The follow-up view looked correct with both shaders, so the fix remains unconfirmed.

### Club performance

Physical Switch, CPU 1020 MHz, GPU 307.2 MHz, **memory 2133 MHz**, 854 × 480 with 2× supersampling per axis (1708 × 960), 30 FPS limit. The table shows consecutive short samples from panel22. Each row covers 65–84 frame intervals. The camera shifted slightly for the final control. The second club view used to check missing shadows is excluded.

| Stencil shadows | Distance cap in game units | Intervals | Mean FPS | Mean frame time | p95 frame time |
| --- | ---: | ---: | ---: | ---: | ---: |
| Original | Engine default | 70 | 21.8 | 45.78 ms | 60.30 ms |
| Medium | 3000 | 83 | 29.0 | 34.48 ms | 42.59 ms |
| Low | 1500 | 83 | 28.9 | 34.56 ms | 43.55 ms |
| Off | — | 84 | 29.6 | 33.73 ms | 36.09 ms |
| Original, repeat | Engine default | 65 | 21.9 | 45.57 ms | 50.95 ms |

**Medium** kept more visible shadow coverage than Low in the second view and performed similarly in the first. In the first view, even Medium's 95th percentile exceeded the 33.33 ms budget for 30 FPS. These measurements do not establish sustained performance at stock clocks or full-game compatibility.

### Test panel

In panel22, **L + R + Minus** opens the overlay. Use the D-pad to select and adjust options. **A** saves, **B** cancels, **X** previews defaults and holding **Y** hides the panel. Outskirts (including Parking), Orbit and the club have separate profiles. Other scenes share a general profile.

The shadow option applies wherever the game uses the tested stencil path. Low and Medium limit the distance from the camera to the **caster's center** before the engine builds its shadow volume. Off skips that step. Original keeps the engine's distance test. Baked lighting is unaffected.

---

## Русский

### Текущий блокер играбельности: неполное покрытие шейдеров

**22 декабря 2026 года · чистый публичный main, коммит ea212b8.** Из чистого клона, собственных данных Xbox и документированных инструментов собраны NRO и начальная библиотека шейдеров. Автоматический Windows-хост дошёл до начала Orbit, проверил 128 кадров DSP и с нуля скомпилировал 23 разные шейдерные программы. Эта новая сборка ещё не проверена на Switch.

Библиотека не охватывает всю кампанию. При неизвестном шейдере текущий рендерер на Switch останавливает игру и требует перенести запись NVPC на Windows, пересобрать библиотеку и скопировать её обратно на SD-карту. Это блокирующий релиз недостаток независимо от улучшений FPS ниже. Порт экспериментальный, для обычного прохождения не рекомендуется, пока недостающие шейдеры не будут обрабатываться без ручного вмешательства на ПК.

### Короткая проверка сборки без доноров

**21 декабря 2026 года · префикс SHA-256 NRO f1b326f1249a.** Игровой NRO полностью собран в отдельной копии без донорских репозиториев (GP AOT и нативный XMV включены). Хеш на Switch Lite совпал: прошли вступление, загрузка до сцены в корабле и открытие паузы. Качество звука, стабильность FPS и прохождение этим тестом не проверяли.

### Более ранние замеры profiles24

**Декабрь 2026 года · profiles24.** В стартовом ракурсе Parking после восстановления правил видимости ангара счётчик вырос с 19,6 до 30,4 FPS, а число вызовов отрисовки сократилось с 750 до 318. Кадр profiles24 снят при CPU 1326 МГц, GPU 307,2 МГц и памяти 2133 МГц. В Orbit ракурс на закрытую дверь показал 30,4 FPS и 435 вызовов за весь кадр. В списке порталов были комната игрока и соседний коридор. Это показания в отдельных ракурсах. Клуб на profiles24 ещё предстоит проверить на консоли.

### Более ранние проверки

**Декабрь 2026 года · Локальная тестовая сборка panel22.** Игровая цель для Switch использует код ARM64, полученный из исполняемого файла оригинальной Xbox, и рендерер deko3d. Часть изменений panel22 находится вне Git. Сборка из чистой копии репозитория будет отличаться. К отчёту не прилагаются игровые файлы или готовые сборки.

### Что проверено на консоли

| Сцена | Что удалось проверить | Что остаётся проверить |
| --- | --- | --- |
| Parking и Outskirts | Загрузка сохранения, подход к кораблю, посадка, вылет через силовое поле в открытый космос. | Вдали резко появляются объекты. В некоторых ракурсах видны пробелы в стенах и фоне. |
| Orbit | После раннего отсечения помещений настройка «Объекты» повлияла на производительность в проверенном ракурсе. | Тяжёлый ракурс у окна ещё не сравнивали на profiles24. |
| GamblinDen | В ракурсе через решётку на танцпол ограничение дальности теней сократило время кадра. | На низких настройках пропадает широкая тень, если объект далеко, а тень ложится на ближнюю поверхность. |
| HUD и кат-сцены | Проверены широкоформатная компоновка и монитор справа внизу. | Нужна проверка положения содержимого монитора, кинематографических полос и мерцания слева. |

В Parking игра отправляла на отрисовку и пол, и посадочную площадку даже при исчезновении разметки. Временное отключение проверки глубины у площадки вернуло разметку. После восстановления проверки она снова исчезла. В следующей сборке ограничение глубины перенесли с отдельных вершин на этап растеризации. При повторном сравнении дефект не воспроизвёлся ни с одним шейдером. Исправление ещё требует подтверждения.

### Производительность в клубе

[Таблица замеров](#club-performance) получена на физической Switch при CPU 1020 МГц, GPU 307,2 МГц и **повышенной частоте памяти 2133 МГц**. Разрешение 854 × 480, SSAA ×2 по каждой оси (1708 × 960), лимит 30 FPS. В каждой серии от 65 до 84 интервалов между кадрами. В последнем контрольном замере камера немного сместилась. Второй ракурс для проверки пропадающих теней в таблицу не входит.

**Средние тени** дали 29,0 FPS против 21,8 и 21,9 FPS в двух контрольных замерах. Низкие дали 28,9 FPS, при этом во втором ракурсе с ними исчезла заметная часть затенения. Даже на средних 95-й процентиль времени кадра достиг 42,59 мс при бюджете 33,33 мс для 30 FPS. Эти короткие тесты не подтверждают стабильные 30 FPS на штатных частотах или полное прохождение игры.

### Тестовое меню

В panel22 **L + R + Минус** открывает панель. Крестовина выбирает и меняет значения. **A** сохраняет, **B** отменяет, **X** подставляет значения по умолчанию. Удержание **Y** временно скрывает панель. У Outskirts вместе с Parking, Orbit и клуба отдельные профили. Остальные сцены используют общий профиль.

Настройка теней действует во всех сценах, использующих проверенный механизм трафаретных теней. До построения теневого объёма движок проверяет расстояние от камеры до **центра объекта, отбрасывающего тень**. «Низкие» ограничивают его 1500 единицами, «Средние» — 3000. «Выкл.» пропускает построение объёма, «Оригинал» сохраняет штатную проверку. Освещение, запечённое в текстурах, не меняется.
