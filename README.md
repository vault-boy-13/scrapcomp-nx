# Scrapland for Nintendo Switch — scrapcomp-nx

**scrapcomp-nx** is an unofficial Nintendo Switch homebrew port of **Scrapland**. It uses static recompilation to translate the original Xbox game's x86 code into C and compile it for ARM64. The Switch renderer processes Xbox NV2A graphics commands through deko3d.

[English](#english) · [Русский](#русский) · [Build guide / Сборка](docs/BUILDING.md) · [Hardware tests / Замеры на Switch](docs/STATUS.md) · [Scene profiles / Профили сцен](docs/SCENE_PROFILES.md)

## English

> [!WARNING]
> **Experimental, limited playability — not recommended for a normal playthrough.** The current deko3d renderer cannot compile missing shaders on Switch. The Windows capture builds only the shader variants encountered during its scripted early-game run (23 programs in the 22 December 2026 clean-build test). When an uncached program is encountered, the game stops; the player must transfer the diagnostic shader data to a PC, rebuild the shader library, copy it back to the SD card and restart. This can recur in later scenes. A complete source build and earlier hardware smoke tests do not establish campaign playability. The next release requires a solution for missing shaders without manual PC intervention.

**Development build tested on a physical Nintendo Switch Lite.** Earlier runs, some at raised clocks, covered loading a save, walking, boarding a ship in Parking and flying into open space. The build made without donor checkouts passed a short startup test through the intro and into gameplay; the pause menu responded. This was not a full playthrough.

> **Availability** — This is a development repository. The project does not distribute prebuilt NROs. You need your own lawfully obtained copy of the original Xbox game. The project targets the [Xbox executable](config/scrapland/image.json), not the PC remaster.

### What works and what still needs testing

- **Rendering.** The in-game panel adjusts internal resolution, supersampling, HUD width, frame-rate limits and stencil shadows. The port selects rendering rules from the loaded level geometry. It reduces distant detail around hangars and through windows, and offers effect controls in club interiors.
- **Performance.** Recent hardware checks showed about 30 FPS in sampled views in Parking and Orbit. In an earlier club test, reducing stencil-shadow distance raised the average from about 22 to 29 FPS with the CPU at 1020 MHz and memory at 2133 MHz. Heavy views can fall below 30 FPS at stock clocks. Smooth stock-clock play across the game is not verified.
- **Open issues.** Earlier tests found missing or incorrect surfaces and textures in some views; one later check did not reproduce the earlier texture glitches. Distant objects can appear abruptly, and HUD alignment and cutscene performance still need testing. A full playthrough has not been verified.

The report identifies the build and conditions for each hardware test. Developer documentation and separate Windows test results are also available. [Switch test report](docs/STATUS.md) · [Build from source](docs/BUILDING.md) · [Windows milestone](docs/HOST_MILESTONE.md)

### Foundation and acknowledgements

CPU recompilation and the runtime are based on [xboxrecomp](https://github.com/sp00nznet/xboxrecomp), including its development in [nfsu2-sw](https://github.com/antoxa2584x/nfsu2-sw).

The project draws on research into successful original Xbox ports: [NFS Underground](https://github.com/antoxa2584x/nfsu1-sw), [NFS Underground 2](https://github.com/antoxa2584x/nfsu2-sw), [Manhunt](https://github.com/baezahuertaelias/manhunt1_nx), and [BLACK](https://github.com/gerisson1996/BLACK-NX-PORT). Thanks to their authors and contributors for the tools, research, and published solutions. Third-party components retain their respective licences and copyright notices.

The [original design study](docs/PORTING_ROUTE.md) documents the choice of tools and reference projects.

Pinned upstream source subsets are included in `third_party/`; building does not require donor checkouts. See [third-party notices](THIRD_PARTY_NOTICES.md) for provenance and per-component licence terms. There is no blanket licence grant covering all original contributions.

### Copyright

**Scrapland** was developed by the Spanish studio [MercurySteam](https://www.mercurysteam.com/en/games/scrapland/) (**Mercury Steam Entertainment S.L.**). Rights to Scrapland belong to MercurySteam and the respective rights holders. All rights to the original game, its code, name, artwork, music, and other materials remain with their owners.

**scrapcomp-nx** is an independent, unofficial project. It is not affiliated with MercurySteam, Microsoft, or Nintendo and does not claim their endorsement or support.

The published repository files contain no original game source code, XBE, game assets, or C code generated from the game. Game data, recompilation output, builds, and captures remain in local directories excluded from Git. Proprietary SDKs, system firmware, and keys are not distributed either.

Nintendo, Nintendo Switch and Nintendo Switch Lite are trademarks of Nintendo
Co., Ltd. Copyrights in Nintendo software and other proprietary materials
belong to their respective rights holders. Product names are used to identify
compatible hardware.

The project is intended for research and compatibility with your own lawfully obtained copy of the game. It grants no rights to the original materials and is not intended for their unauthorised distribution.

---

## Русский

> [!WARNING]
> **Экспериментальный порт с ограниченной играбельностью — для обычного прохождения пока не рекомендуется.** Текущий рендерер deko3d не компилирует недостающие шейдеры на Switch. Захват на Windows собирает только варианты, встреченные в автоматическом сценарии начала игры (23 программы при чистой сборке 22 декабря 2026 года). При встрече с неизвестным шейдером игра останавливается; приходится переносить диагностические данные на ПК, пересобирать библиотеку, копировать её обратно на SD-карту и перезапускать игру. Это может повторяться в последующих сценах. Успешная сборка и ранние проверки на консоли не означают, что кампанию можно пройти. Для следующего релиза необходимо устранить ручное пополнение шейдеров на ПК.

**scrapcomp-nx** — неофициальный порт **Scrapland на Nintendo Switch**. Проект использует статическую рекомпиляцию оригинальной версии для Xbox. Код x86 переводится в C и компилируется для ARM64. За обработку графических команд Xbox NV2A на Switch отвечает рендерер на базе deko3d.

**Тестовая сборка работает на реальной Nintendo Switch Lite.** В предыдущих прогонах, в том числе на повышенных частотах, проверяли загрузку сохранения, ходьбу, посадку в корабль в Parking и полёт в открытый космос. Сборка без донорских репозиториев прошла короткий тест: вступление, загрузка до игровой сцены и открытие паузы. Это не проверка всей игры.

> **Доступность** — В репозитории идёт разработка. Готовые NRO не распространяются. Нужна собственная законно полученная копия игры для первой Xbox. Проект рассчитан на [исполняемый файл Xbox](config/scrapland/image.json). Ремастер для ПК не подходит.

### Что работает и что ещё нужно проверить

- **Графика.** Внутриигровая панель настраивает внутреннее разрешение, сглаживание, ширину HUD, лимит FPS и трафаретные тени. Порт выбирает правила рендера по геометрии уровня. В ангарах и при взгляде через окна он упрощает дальнюю геометрию, а в клубных интерьерах доступны настройки эффектов.
- **Производительность.** В последних проверках на Switch счётчик показывал около 30 FPS в отдельных ракурсах Parking и Orbit. В более раннем тесте клуба ограничение дальности трафаретных теней повысило среднюю частоту кадров примерно с 22 до 29 FPS при CPU 1020 МГц и памяти 2133 МГц. В тяжёлых ракурсах на штатных частотах FPS падает ниже 30. Плавная работа всей игры на штатных частотах не подтверждена.
- **Известные проблемы.** В ранних тестах в отдельных ракурсах пропадали поверхности или некорректно отображались текстуры; в одной из следующих проверок старые дефекты текстур не повторились. Вдали могут резко появляться объекты; положение HUD и производительность кат-сцен ещё нужно проверить. Полное прохождение не подтверждено.

В отчёте указаны сборки и условия каждого замера. Также доступны документация для разработчиков и результаты отдельных проверок на Windows. [Проверки на Switch](docs/STATUS.md) · [Сборка из исходников](docs/BUILDING.md) · [Тесты на Windows](docs/HOST_MILESTONE.md)

### Основа проекта и благодарности

Основой CPU-рекомпиляции и runtime служит [xboxrecomp](https://github.com/sp00nznet/xboxrecomp), в том числе его развитие в [nfsu2-sw](https://github.com/antoxa2584x/nfsu2-sw).

При подготовке проекта изучены успешные порты Xbox Original: [NFS Underground](https://github.com/antoxa2584x/nfsu1-sw), [NFS Underground 2](https://github.com/antoxa2584x/nfsu2-sw), [Manhunt](https://github.com/baezahuertaelias/manhunt1_nx) и [BLACK](https://github.com/gerisson1996/BLACK-NX-PORT). Благодарим авторов и участников этих проектов за инструменты, исследования и опубликованные решения. Сторонние компоненты сохраняют собственные лицензии и уведомления об авторских правах.

В [первоначальном исследовании](docs/PORTING_ROUTE.md) описан выбор инструментов и проектов для сравнения.

Закреплённые версии сторонних исходников входят в `third_party/`; клоны донорских портов для сборки не нужны. Происхождение и условия лицензий отдельных компонентов указаны в [уведомлениях о сторонних компонентах](THIRD_PARTY_NOTICES.md). Единой лицензии, охватывающей все оригинальные вклады, пока нет.

### Авторские права

**Scrapland** — игра испанской студии [MercurySteam](https://www.mercurysteam.com/en/games/scrapland/) (**Mercury Steam Entertainment S.L.**). Права на Scrapland принадлежат MercurySteam и соответствующим правообладателям. Все права на оригинальную игру, её код, название, графику, музыку и другие материалы сохраняются за их владельцами.

Nintendo, Nintendo Switch и Nintendo Switch Lite — товарные знаки Nintendo
Co., Ltd. Авторские права на программное обеспечение Nintendo и другие
проприетарные материалы принадлежат соответствующим правообладателям.
Названия продуктов используются для обозначения совместимого оборудования.

**scrapcomp-nx** — независимый неофициальный проект. Он не связан с MercurySteam, Microsoft или Nintendo и не заявляет об их одобрении или поддержке.

Публикуемые файлы репозитория не содержат оригинальных исходников игры, XBE, игровых ресурсов или сгенерированного из игры C-кода. Игровые данные, результаты рекомпиляции, сборки и захваты остаются в локальных каталогах, исключённых из Git. Проприетарные SDK, системные прошивки и ключи также не распространяются.

Проект предназначен для исследования и совместимости с собственной законно полученной копией игры. Он не предоставляет прав на оригинальные материалы и не предназначен для их несанкционированного распространения.
