# Scrapland for Nintendo Switch — scrapcomp-nx

[English](#english) · [Русский](#русский)

## English

An unofficial static recompilation of **Scrapland**, bringing the **original Xbox version** to **Nintendo Switch**.

The goal is to translate the original Xbox executable's x86 code into C, compile it for ARM64, and run the game through an adapted runtime on Nintendo Switch.

> [!IMPORTANT]
> **The game is playable on a physical Nintendo Switch with elevated clocks.** Performance at stock clocks remains too low for smooth play, and some textures are still rendered incorrectly. These are active areas of work; a complete-game playthrough is not claimed.
>
> **No game files are distributed.** Working with the project requires your own lawfully obtained copy of the original Xbox game.

### Current status

- The game runs and is playable on physical Switch hardware using elevated clocks.
- Some textures do not yet render correctly, and stock-clock performance remains a limitation. Optimization and graphics work are ongoing.
- A native Windows diagnostic build also reaches the menu and a controllable gameplay scene. See the [host milestone](docs/HOST_MILESTONE.md); it is separate from Switch validation.
- Full-game completion and smooth performance at stock clocks have not been established.

### Foundation and acknowledgements

CPU recompilation and the runtime are based on [xboxrecomp](https://github.com/sp00nznet/xboxrecomp), including its development in [nfsu2-sw](https://github.com/antoxa2584x/nfsu2-sw).

The project draws on research into successful original Xbox ports: [NFS Underground](https://github.com/antoxa2584x/nfsu1-sw), [NFS Underground 2](https://github.com/antoxa2584x/nfsu2-sw), [Manhunt](https://github.com/baezahuertaelias/manhunt1_nx), and [BLACK](https://github.com/gerisson1996/BLACK-NX-PORT). Thanks to their authors and contributors for the tools, research, and published solutions. Third-party components retain their respective licences and copyright notices.

The technical approach and next milestones are described in the [project plan](docs/PORTING_ROUTE.md), currently in Russian.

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

Неофициальная статическая рекомпиляция **Scrapland** с **Xbox Original** для **Nintendo Switch**.

Цель проекта — преобразовать x86-код оригинальной Xbox-версии в C, скомпилировать его для ARM64 и обеспечить работу игры через адаптированный runtime на Nintendo Switch.

> [!IMPORTANT]
> **В игру можно играть на физической Nintendo Switch с повышенными частотами.** На штатных частотах производительности пока недостаточно для плавной игры; некоторые текстуры отображаются неправильно. Эти проблемы остаются в работе; прохождение всей игры не заявляется.
>
> **Игровые файлы не распространяются.** Для работы с проектом необходима собственная законно полученная копия оригинальной Xbox-версии игры.

### Текущее состояние

- Игра запускается и в неё можно играть на физической Switch с повышенными частотами.
- Некоторые текстуры пока отображаются неправильно; производительности на штатных частотах недостаточно для плавной игры. Оптимизация и исправление графики продолжаются.
- Нативная диагностическая Windows-сборка также доходит до меню и управляемой игровой сцены. См. [результаты этапа на ПК](docs/HOST_MILESTONE.md); это отдельная проверка, не подтверждение работы на Switch.
- Полное прохождение игры и плавная работа на штатных частотах пока не подтверждены.

### Основа проекта и благодарности

Основой CPU-рекомпиляции и runtime служит [xboxrecomp](https://github.com/sp00nznet/xboxrecomp), в том числе его развитие в [nfsu2-sw](https://github.com/antoxa2584x/nfsu2-sw).

При подготовке проекта изучены успешные порты Xbox Original: [NFS Underground](https://github.com/antoxa2584x/nfsu1-sw), [NFS Underground 2](https://github.com/antoxa2584x/nfsu2-sw), [Manhunt](https://github.com/baezahuertaelias/manhunt1_nx) и [BLACK](https://github.com/gerisson1996/BLACK-NX-PORT). Благодарим авторов и участников этих проектов за инструменты, исследования и опубликованные решения. Сторонние компоненты сохраняют собственные лицензии и уведомления об авторских правах.

Технический маршрут и дальнейшие этапы описаны в [плане проекта](docs/PORTING_ROUTE.md).

Происхождение patches и тексты лицензий upstream указаны в [уведомлениях о сторонних компонентах](THIRD_PARTY_NOTICES.md).

### Авторские права

**Scrapland** — игра испанской студии [MercurySteam](https://www.mercurysteam.com/en/games/scrapland/) (**Mercury Steam Entertainment S.L.**). Права на Scrapland принадлежат MercurySteam и соответствующим правообладателям. Все права на оригинальную игру, её код, название, графику, музыку и другие материалы сохраняются за их владельцами.

Nintendo, Nintendo Switch и Nintendo Switch Lite — товарные знаки Nintendo
Co., Ltd. Авторские права на программное обеспечение Nintendo и другие
проприетарные материалы принадлежат соответствующим правообладателям.
Названия продуктов используются для обозначения совместимого оборудования.

**scrapcomp-nx** — независимый неофициальный проект. Он не связан с MercurySteam, Microsoft или Nintendo и не заявляет об их одобрении или поддержке.

Публикуемые файлы репозитория не содержат оригинальных исходников игры, XBE, игровых ресурсов или сгенерированного из игры C-кода. Игровые данные, результаты рекомпиляции, сборки и захваты остаются в локальных каталогах, исключённых из Git. Проприетарные SDK, системные прошивки и ключи также не распространяются.

Проект предназначен для исследования и совместимости с собственной законно полученной копией игры. Он не предоставляет прав на оригинальные материалы и не предназначен для их несанкционированного распространения.
