[English](README.e72.md) | **Українська**

# rapuyama-linux для Nokia E72 (гілка `e72`)

Форк [fluffleswaffles/rapuyama-linux](https://github.com/fluffleswaffles/rapuyama-linux) для
Nokia E72 (RM-530). Збирання системи, робочий стіл і документація — в
[e72-linux](https://github.com/pahomov-and/e72-linux); ядро — в
[e72-kernel](https://github.com/pahomov-and/e72-kernel) (форк fluffleswaffles/linux, гілка `e72`).
З цього дерева e72-linux збирає:

| Шлях | Що |
|---|---|
| `linux/stage0` | частина для Symbian: застосунок-завантажувач LinuxE72 (`linuxe72.sis`), `e72logs`, `e72dump` |
| `linux/initramfs` | перші скрипти Linux: `init.sh`, хуки E72 `e72-boot.sh` (завантаження) і `e72-shutdown.sh` (перезавантаження, вимкнення) і допоміжні |
| `linux/e5-cell` | середовище модема `e72rt` (власна прошивка модема Nokia як процес Linux), `e5gprs`, `pnping`, модуль `e72mem`, бортовий самописець (`sim/e72rr.c`), завантажувальний скрипт модема `e72-mobile-boot.sh` |

e72-linux не використовує: `linux/boot/e72*.dts` і `linux/kernel/build-e72*.sh` (ядро, його дерева
пристроїв і конфігурації — в e72-kernel) та підмодуль `linux/kernel/linux`.

## Історія гілки `e72`

| Шар | Коміти | Джерело |
|---|---|---|
| upstream | як є | fluffleswaffles/rapuyama-linux `e5-port` на 2e30eb9 |
| порт E72 | 3, автора збережено | [NathansLab/nokia-e72-linux](https://github.com/NathansLab/nokia-e72-linux) (`tools/apply-to-upstream.sh`, `loader/0001-loader-e72.patch`, `cell/`) |
| зміни e72-linux | по одному на колишній патч | до 2026-12-06 зберігалися як `e72-linux/patches/{e72,cell,cell-boot}/*.patch`; повідомлення кожного коміту закінчується назвою старого патча, тож посилання на кшталт `cell/0017` у коді й документації ведуть сюди |

Звук через DSP модема (`dsppcm`, `e72pcm`, `e72-audiod`) з'явився тут як `cell/0028` і переїхав до
e72-linux (`audio/`): це наш власний код, і йому нічого не потрібно з цього дерева.

Зміна ensymble з порту E72 (запуск діагностичних застосунків під час встановлення) — у підмодулі;
e72-linux застосовує її під час збирання.

## Як працювати

e72-linux збирає те, що зараз лежить у `../rapuyama-linux`: HEAD плюс незакомічені зміни
(`E72_RAPUYAMA`), так само як ядро. Upstream — віддалений репозиторій `upstream`:

```sh
git fetch upstream e5-port
git log --oneline e72..upstream/e5-port
git rebase upstream/e5-port e72        # потім перезібрати й перевірити на телефоні
```

Pull request до upstream: одна тема — одна гілка від `upstream/e5-port`. Коміти порту E72 належать
Nathan Scheufele: вони йдуть в upstream від нього або з його згоди.

## Ліцензія

Upstream rapuyama-linux не вказує власної ліцензії; частина його файлів має
`SPDX-License-Identifier: GPL-2.0-only`. Цей форк опубліковано, щоб порт E72 можна було відтворити,
а виправлення — повернути в upstream; частини upstream лишаються власністю їхніх авторів, і форк
буде видалено або переліцензовано на їхнє прохання. Файли, написані для E72 в e72-linux (бортовий самописець, зміни середовища модема), — GPL-2.0, як зазначено в їхніх заголовках SPDX.
