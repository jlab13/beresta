#!/bin/sh
# A library of sample notes for snapshots and manual tests: seed.sh <library.db>
# (its key in <library.db>.key, which the app reads with --key-file). Uses the CLI.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
cli=${BUILD:-$root/build}/tools/cli/beresta
db=$1
b() { "$cli" -l "$db" "$@"; }

b init > /dev/null
work=$(b folder-add "Робота")
home=$(b folder-add "Дім")
b folder-add "Подорожі" > /dev/null

b new -f "$home" "# Покупки
- [ ] молоко
- [x] хліб
- [ ] яблука #дім" > /dev/null
b new -f "$work" "# План на тиждень
## Понеділок
1. Зустріч о **10:00**
2. Перевірити *звіт* і ~~старі~~ нові задачі
3. \`make test\` перед злиттям

> Цитата: роби добре, а погано й саме вийде.

| Задача | Хто | Стан |
| ------ | --- | ---- |
| Звіт   | Оля | ✅   |
| Демо   | Ігор | ⏳  |

#робота #план" > /dev/null
b new "# Ідеї
Посилання: [Beresta](https://example.org) і https://gnome.org

\`\`\`
код у блоці
другий рядок
\`\`\`

---
Кінець." > /dev/null
id=$(b new "Без назви, лише текст про щось дуже довге, щоб уривок у списку обрізався десь посередині рядка")
b pin "$id"
old=$(b new -f "$work" "# Стара нотатка
У кошику")
b trash "$old"
if command -v convert > /dev/null; then
	pic=$(mktemp -d)/birch.png
	convert -size 320x200 gradient:'#f3e3c3-#c98b4a' "$pic"
	img=$(b new -f "$home" "# Фото
Ось зображення:")
	b attach "$img" "$pic" image/png > /dev/null
	rm -rf "$(dirname "$pic")"
fi
echo "$db"
