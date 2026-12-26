# Migrating to Wind V4 / Миграция на Wind V4

## From Wind V3 / С Wind V3

V4 retains the V3 grammar. Existing Pure Wind lock schemas 1–3 and Native
lock v4 remain readable. Prepared Native interfaces in schemas 1–3 remain
supported on their recorded ABI and target. Keep the matching store and SDK
when upgrading. If a package explicitly requires Wind below 4.0.0, verify
its compatibility before widening the requirement and reinstalling it.

V4 сохраняет грамматику V3, читает lock Pure Wind v1–v3 и Native v4.
Подготовленные Native-интерфейсы схем 1–3 читаются на указанной цели
и ABI. Сохраните соответствующие store и SDK. Если пакет ограничивает
версию Wind значениями ниже 4.0.0, проверьте его совместимость перед
изменением ограничения и повторной установкой.

## From Wind V2 / С Wind V2

## C libraries / Библиотеки C

Move each C interface into a Native package. Put C signatures, ownership
policies and the selected provider in `wind.toml` (package schema 2,
native schema 1). Replace the old C import and separate link directives
with `use cmath` or `use cmath as math`. From the project directory run
`wndpkg install --offline --local /path/to/cmath`, then `wind check main.wnd`.
Regenerate native locks from the package sources. Keep the local snapshots.
Pure Wind locks v1–v3 remain readable.

Перенесите интерфейс C в пакет Native. В `wind.toml` опишите сигнатуры,
правила владения и провайдера. Вместо прежних директив импорта C и линковки
используйте `use cmath` или `use cmath as math`. Выполните команды выше из
проекта. Для нативных пакетов пересоздайте `wind.lock` из исходников и
сохраните локальные снимки. Для Pure Wind поддерживаются lock v1–v3.
См. [пример](examples/ffi/cmath/wind.toml) и [руководство](src/packager/README.md).

## Syntax / Синтаксис

Use the V2 compiler for unconverted programs. Wind 3.0.0 has one grammar; there is no compatibility switch. Convert source files and imported modules together, then run `wind check` and your runtime tests.

Use `console.print(expression)` for line output in Hosted programs. Replace only output statements. Keep the arrows in function return types, `throw ->` and HTTP routes. Use `console.write(expression)` to omit the newline.

Для вывода строки в Hosted используйте `console.print(выражение)`. Меняйте только инструкции вывода. Сохраните стрелки в типах возврата функций, `throw ->` и маршрутах HTTP. Для вывода без перевода строки используйте `console.write(выражение)`.

Replace `throw expression` with `throw -> expression`, for example `throw -> "Invalid input"`. The parser rejects the old form and shows the replacement. `try`/`catch` behavior is unchanged.

Замените `throw expression` на `throw -> expression`, например `throw -> "Неверный ввод"`. Парсер отклоняет старую форму и показывает замену. Поведение `try`/`catch` не меняется.

| V2 | V3 |
|---|---|
| `func square(int.n) -> int` … `end` | `func.square(int.n) -> int { return n * n }` |
| `if …` / `else` / `end`, `while … end` | `if … { … } else { … }`, `while … { … }` |
| `for`, `repeat`, `loop`, `try/catch`, `http.serve` closed by `end` | Put each body in braces. |
| `int.x = …` used again to write an existing slot | Declare once, then use `x = …` or `x += …`. |
| A number used as an `if`/`while` condition | Use an explicit comparison such as `n != 0`. |
| A declaration without initialization followed by a read | Assign on every reachable path before reading. |
| `extern func name` / `export func name` | `extern func.name` / `export func.name` (give exports a brace-delimited body). |

Typed reads such as `int.n` check the declared type; they do not cast. `repeat` evaluates its count once and skips negative counts. `for i in lo..hi` evaluates both bounds once, left to right, and excludes `hi`.

```wind
func.square(int.n) -> int {
    return n * n
}

int.n = 7
if n != 0 {
    console.print(square(int.n))
}
```

Run `wind check hello.wnd` and `wind run hello.wnd` (prints `49`). To migrate a Freestanding application, preserve its C/assembly entry points and linker script, and recheck all imported and exported signatures. Objects are optional: using `Type(...)` for a class or `release(ref)` adds the corresponding allocator hook only when needed. See [the allocator contract](LANGUAGE.md#создание-и-освобождение-объектов-во-freestanding) and the [no-libc example](examples/freestanding/README.md).

По-русски: перенесите тела функций, циклов и веток в `{…}`, замените `func name` на `func.name` только в `.wnd`, отделите объявления от записи и перепишите числовые условия как сравнения. Проверьте инициализацию на всех путях и мигрируйте импорты вместе с входным файлом. Затем используйте `wind check`, `wind run` и свои регрессии.
