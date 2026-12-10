# Migrating from Wind V2 to V3 / Миграция с Wind V2

Use the V2 compiler for unconverted programs. Wind 3.0.0 has one grammar; there is no compatibility switch. Convert source files and imported modules together, then run `wind check` and your runtime tests.

| V2 | V3 |
|---|---|
| `func square(int.n) -> int` … `end` | `func.square(int.n) -> int { return n * n }` |
| `if …` / `else` / `end`, `while … end` | `if … { … } else { … }`, `while … { … }` |
| `for`, `repeat`, `loop`, `try/catch`, `http.serve` closed by `end` | Put each body in braces. |
| `int.x = …` used again to write an existing slot | Declare once, then use `x = …` or `x += …`. |
| A number used as an `if`/`while` condition | Use an explicit comparison such as `n != 0`. |
| A declaration without initialization followed by a read | Assign on every reachable path before reading. |
| `extern func name` / `export func name` | `extern func.name` / `export func.name` (give exports a brace-delimited body). |

Typed reads such as `int.n` check the declared type; they do not cast. `repeat` evaluates its count once and skips negative counts. `for i in lo..hi` evaluates both bounds once, left to right, and excludes `hi`. WindBind files keep their own syntax; do not mechanically change `func name` there.

```wind
func.square(int.n) -> int {
    return n * n
}

int.n = 7
if n != 0 {
    terminal.paste -> square(int.n)
}
```

Run `wind check hello.wnd` and `wind run hello.wnd` (prints `49`). To migrate a Freestanding application, preserve its C/assembly entry points and linker script, and recheck all imported and exported signatures. Objects are optional: using `Type(...)` for a class or `release(ref)` adds the corresponding allocator hook only when needed. See [the allocator contract](LANGUAGE.md#создание-и-освобождение-объектов-во-freestanding) and the [no-libc example](examples/freestanding/README.md).

По-русски: перенесите тела функций, циклов и веток в `{…}`, замените `func name` на `func.name` только в `.wnd`, отделите объявления от записи и перепишите числовые условия как сравнения. Проверьте инициализацию на всех путях и мигрируйте импорты вместе с входным файлом. Формат `.windbind` не меняется. Затем используйте `wind check`, `wind run` и свои регрессии.
