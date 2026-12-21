# Scrapland for Nintendo Switch — scrapcomp-nx

**scrapcomp-nx** is an unofficial Nintendo Switch homebrew port of **Scrapland**. It uses static recompilation to translate the original Xbox game's x86 code into C and compile it for ARM64. The Switch renderer processes Xbox NV2A graphics commands through deko3d.

[English](#english) · [Русский](#русский) · [Hardware tests / Замеры на Switch](docs/STATUS.md) · [Scene profiles / Профили сцен](docs/SCENE_PROFILES.md)

## English

**Playable on a physical Nintendo Switch.** Testers have loaded saves, explored on foot, boarded a ship in Parking and flown into open space. Testing also covers Orbit and the dance floor in GamblinDen.

> **Availability** — This is a development repository. There is no public NRO release. You need your own lawfully obtained copy of the original Xbox game. The project targets the [Xbox executable](config/scrapland/image.json), not the PC remaster.

### What works and what still needs testing

- **Rendering.** The in-game panel adjusts internal resolution, supersampling, HUD width, frame-rate limits and stencil shadows. The port selects rendering rules from the loaded level geometry. It reduces distant detail around hangars and through windows, and offers effect controls in club interiors.
- **Performance.** Recent hardware checks showed about 30 FPS in sampled views in Parking and Orbit. In an earlier club test, reducing stencil-shadow distance raised the average from about 22 to 29 FPS with the CPU at 1020 MHz and memory at 2133 MHz. A steady 30 FPS throughout the game remains unverified.
- **Open issues.** Some surfaces disappear at certain camera angles. Distant objects can appear abruptly, and HUD elements can shift during cutscenes. A full playthrough has yet to be verified.

The report identifies the build and conditions for each hardware test. Developer documentation and separate Windows test results are also available. [Switch test report](docs/STATUS.md) · [Workspace guide](docs/WORKSPACE.md) · [Windows milestone](docs/HOST_MILESTONE.md)

### Foundation and acknowledgements

CPU recompilation and the runtime are based on [xboxrecomp](https://github.com/sp00nznet/xboxrecomp), including its development in [nfsu2-sw](https://github.com/antoxa2584x/nfsu2-sw).

The project draws on research into successful original Xbox ports: [NFS Underground](https://github.com/antoxa2584x/nfsu1-sw), [NFS Underground 2](https://github.com/antoxa2584x/nfsu2-sw), [Manhunt](https://github.com/baezahuertaelias/manhunt1_nx), and [BLACK](https://github.com/gerisson1996/BLACK-NX-PORT). Thanks to their authors and contributors for the tools, research, and published solutions. Third-party components retain their respective licences and copyright notices.

The [original design study](docs/PORTING_ROUTE.md) documents the choice of tools and reference projects.

See [third-party notices](THIRD_PARTY_NOTICES.md) for patch provenance and upstream licence texts.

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

**scrapcomp-nx** — неофициальный порт **Scrapland на Nintendo Switch**. Проект использует статическую рекомпиляцию оригинальной версии для Xbox. Код x86 переводится в C и компилируется для ARM64. За обработку графических команд Xbox NV2A на Switch отвечает рендерер на базе deko3d.

**На реальной Nintendo Switch уже можно играть.** Проверены загрузка сохранения, перемещение пешком, посадка в корабль в Parking и вылет в открытый космос. Тесты также проходили в Orbit и на танцполе клуба GamblinDen.

> **Доступность** — В репозитории идёт разработка. Публичного релиза NRO пока нет. Нужна собственная законно полученная копия игры для первой Xbox. Проект рассчитан на [исполняемый файл Xbox](config/scrapland/image.json). Ремастер для ПК не подходит.

### Что работает и что ещё нужно проверить

- **Графика.** Внутриигровая панель настраивает внутреннее разрешение, сглаживание, ширину HUD, лимит FPS и трафаретные тени. Порт выбирает правила рендера по геометрии уровня. В ангарах и при взгляде через окна он упрощает дальнюю геометрию, а в клубных интерьерах доступны настройки эффектов.
- **Производительность.** В последних проверках на Switch счётчик показывал около 30 FPS в отдельных ракурсах Parking и Orbit. В более раннем тесте клуба ограничение дальности трафаретных теней повысило среднюю частоту кадров примерно с 22 до 29 FPS при CPU 1020 МГц и памяти 2133 МГц. Стабильные 30 FPS на протяжении всей игры пока не подтверждены.
- **Известные проблемы.** В отдельных ракурсах пропадают поверхности, вдали резко появляются объекты, в кат-сценах смещаются элементы HUD. Полное прохождение ещё не проверено.

В отчёте указаны сборки и условия каждого замера. Также доступны документация для разработчиков и результаты отдельных проверок на Windows. [Проверки на Switch](docs/STATUS.md) · [Рабочая область](docs/WORKSPACE.md) · [Тесты на Windows](docs/HOST_MILESTONE.md)

### Основа проекта и благодарности

Основой CPU-рекомпиляции и runtime служит [xboxrecomp](https://github.com/sp00nznet/xboxrecomp), в том числе его развитие в [nfsu2-sw](https://github.com/antoxa2584x/nfsu2-sw).

При подготовке проекта изучены успешные порты Xbox Original: [NFS Underground](https://github.com/antoxa2584x/nfsu1-sw), [NFS Underground 2](https://github.com/antoxa2584x/nfsu2-sw), [Manhunt](https://github.com/baezahuertaelias/manhunt1_nx) и [BLACK](https://github.com/gerisson1996/BLACK-NX-PORT). Благодарим авторов и участников этих проектов за инструменты, исследования и опубликованные решения. Сторонние компоненты сохраняют собственные лицензии и уведомления об авторских правах.

В [первоначальном исследовании](docs/PORTING_ROUTE.md) описан выбор инструментов и проектов для сравнения.

Происхождение патчей и тексты лицензий указаны в [уведомлениях о сторонних компонентах](THIRD_PARTY_NOTICES.md).

### Авторские права

**Scrapland** — игра испанской студии [MercurySteam](https://www.mercurysteam.com/en/games/scrapland/) (**Mercury Steam Entertainment S.L.**). Права на Scrapland принадлежат MercurySteam и соответствующим правообладателям. Все права на оригинальную игру, её код, название, графику, музыку и другие материалы сохраняются за их владельцами.

Nintendo, Nintendo Switch и Nintendo Switch Lite — товарные знаки Nintendo
Co., Ltd. Авторские права на программное обеспечение Nintendo и другие
проприетарные материалы принадлежат соответствующим правообладателям.
Названия продуктов используются для обозначения совместимого оборудования.

**scrapcomp-nx** — независимый неофициальный проект. Он не связан с MercurySteam, Microsoft или Nintendo и не заявляет об их одобрении или поддержке.

Публикуемые файлы репозитория не содержат оригинальных исходников игры, XBE, игровых ресурсов или сгенерированного из игры C-кода. Игровые данные, результаты рекомпиляции, сборки и захваты остаются в локальных каталогах, исключённых из Git. Проприетарные SDK, системные прошивки и ключи также не распространяются.

Проект предназначен для исследования и совместимости с собственной законно полученной копией игры. Он не предоставляет прав на оригинальные материалы и не предназначен для их несанкционированного распространения.
