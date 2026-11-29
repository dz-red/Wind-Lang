<img src="logos/wind_64x64.png" alt="" width="64" height="64" align="right">

# Wind

Wind — язык программирования со статической типизацией и выводом типов для `var`. Компилятор написан на C: он разбирает `.wnd`, генерирует C-код и вызывает GCC для сборки нативной программы. На Linux по умолчанию работает собственный сборщик мусора WGC.

[Справочник языка](LANGUAGE.md) · [Примеры](examples/) · [Расширение VS Code](wind-vscode/) · [Замеры WGC](benchmarks/wgc/)

## Быстрый старт

На Linux для обычной сборки нужны GCC и `make`.

```sh
git clone https://github.com/dz-red/Wind-Lang.git
cd Wind-Lang
make
```

Сохрани в `hello.wnd`:

```wnd
func square(int.n) -> int
    return n * n
end

var n = 7
terminal.paste -> "Wind: ${n}² = ${square(n)}"
```

```console
$ ./wind -s hello.wnd
Wind: 7² = 49
```

Блоки закрываются `end`, строки поддерживают интерполяцию `${…}`, дробные числа пишутся через запятую (`3,14`).

| Команда | Что делает |
| --- | --- |
| `./wind hello.wnd` | Генерирует `output_ast.c` и собирает `./app` |
| `./wind -s hello.wnd` | Собирает и сразу запускает программу |
| `./wind --check hello.wnd` | Проверяет код Wind без запуска GCC |
| `./wind --check --diag=learn hello.wnd` | Показывает диагностику с пояснениями |

## C-библиотеки без ручных объявлений функций

Для простых сигнатур достаточно заголовка и имени библиотеки. Например, `bindings/math.windbind` рядом с `.wnd`:

```text
header <math.h>
link "m"
```

```wnd
c.import <math>

terminal.paste -> math.pow(2,0, 8,0)
```

Результат: `256`. На Linux автоматические привязки читают сигнатуры через libclang; GCC по-прежнему собирает программу и сверяет прототипы. Для сборки Wind с этой возможностью нужны заголовки libclang, для использования — сама библиотека. Старые привязки с явными `func` и встроенная SQLite-привязка работают без libclang.

Простые структуры можно передавать по значению. Для указателей в `.windbind` явно задаются правила: как заимствовать строки и буферы, какие функции открывают и закрывают ресурс, когда C может вызывать Wind-функцию. Точные ограничения — в [разделе FFI](LANGUAGE.md#внешние-библиотеки).

- [`examples/ffi/main.wnd`](examples/ffi/main.wnd) — вызовы math и zlib. Нужны libclang, заголовок и библиотека zlib.
- [`examples/sqlite-query.wnd`](examples/sqlite-query.wnd) — открыть базу, передать параметры запросу и прочитать результат. Нужны заголовок и библиотека SQLite.

## Компилятор и рантайм

```text
.wnd → лексер → парсер → AST → output_ast.c → GCC + рантайм → ./app
```

- [`src/`](src/) — лексер, парсер, проверка типов, кодогенерация и диагностика.
- [`runtime/`](runtime/) — WGC, строки, коллекции и нативные обвязки.
- [`tests/`](tests/) — регрессии языка, компилятора, WGC и FFI.
- [`wind-vscode/`](wind-vscode/) — подсветка `.wnd`, иконки и диагностика несохранённого кода.

На Linux для обычных программ `libgc` не нужна. Флаг `--boehm` включает альтернативный сборщик и требует заголовки и библиотеку Boehm GC. Ветка Windows использует Boehm. Методика сравнения времени и памяти описана в [замерах WGC и Boehm](benchmarks/wgc/README.md).

## Freestanding

На Linux Wind также может собрать проверенный ELF-объект `x86_64-elf`
без неявных зависимостей от системного рантайма:

```sh
./wind --target=x86_64-elf -o demo.o examples/freestanding/demo.wnd
```

Режим включён директивой `target freestanding` в примере. Внешние
вызовы задаются через `extern func`, точки входа из C/ASM —
через `export func`. [Пример компоновки и запуска без libc](examples/freestanding/README.md).

## Лицензия

[MIT](LICENSE) · Автор: [dz-red](https://github.com/dz-red)
