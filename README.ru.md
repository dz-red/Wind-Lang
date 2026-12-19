[English](README.md) | Русский

# Wind 3.0.0

<img width="1743" height="1024" alt="wind_logo_update2" src="https://github.com/user-attachments/assets/8e408f12-4124-475e-9ac8-8ded9572617c" />


Wind — статически типизированный язык с выводом типов для `var`. Компилятор переводит `.wnd` в C и вызывает GCC. По умолчанию выбран режим Hosted; на Linux он использует сборщик мусора Wind (WGC).

[Установка](INSTALL.ru.md) · [Статус пакетов](packaging/README.md) · [Изменения в 3.0.0](RELEASE_NOTES.ru.md) · [Миграция с V2](MIGRATION.md) · [Справочник языка](LANGUAGE.md) · [Структура репозитория и тесты](CONTRIBUTING.md)

Для Linux доступны [подписанные репозитории APT, RPM, APK и XBPS](INSTALL.ru.md#пакетные-менеджеры-linux),
[отдельные `.deb`](https://github.com/dz-red/Wind-Lang/releases/tag/linux-packages-v2.0.0)
и стабильный Nix Flake.

## Сборка и запуск

[Установка и распространение](INSTALL.ru.md): установка вне исходного дерева,
зависимости, архивы и статус платформ. Новый CLI: `wind build`, `wind run`,
`wind check`, `wind ast` и `wind test`.

На Linux для обычной сборки компилятора достаточно GCC и `make`. Файлы привязок, заголовки сторонних библиотек и Boehm GC не нужны.

```sh
git clone https://github.com/dz-red/Wind-Lang.git
cd Wind-Lang
make
```

Сохраните как `hello.wnd`:

```wnd
func.square(int.n) -> int {
    return n * n
}

var n = 7
terminal.paste -> "Wind: ${n} squared is ${square(n)}"
```

```console
$ ./wind run hello.wnd
Wind: 7 squared is 49
```

| Команда | Действие |
| --- | --- |
| `wind build hello.wnd` | Генерирует `output_ast.c` и собирает нативный исполняемый файл. |
| `wind run hello.wnd -- arg` | Запускает временную сборку, передаёт аргументы и возвращает код выхода. |
| `wind check --diag=learn hello.wnd` | Проверяет Wind-код без генерации C и запуска C-компилятора, с пояснениями. |
| `wind ast hello.wnd` / `wind test` | Печатает AST / запускает программы из `Windtests`. |

До установки используйте `./wind`. Старые флаги `-s` и `--check`, а также
протокол редактора `--check --stdin --diag-json` сохранены.

Блоки ограничены фигурными скобками, типизированные объявления пишутся через точку. Условия требуют `bool`, а значения нельзя читать до инициализации. Структуры копируются по значению, переменные классов и интерфейсов хранят ссылки.

## Объекты и целевые среды

Конструкторы, функции и методы перегружаются по параметрам. Класс может наследовать один класс и реализовывать несколько интерфейсов с методами по умолчанию. Обычный метод вызывается напрямую; виртуальность выражается через `virtual`, `override` и `abstract`.

Hosted использует WGC или Boehm. Freestanding создаёт проверяемый объект `x86_64-elf` без libc и GC. `Type(...)` обращается к пользовательскому `wind_fs_alloc(size, align)`, а `release(ref)` освобождает объект через `wind_fs_free(ptr, size, align)` с параметрами динамического типа. См. [программу с аренным аллокатором](examples/freestanding/README.md#объекты-и-пользовательский-аллокатор).

## Библиотеки C

В компиляторе нет встроенных привязок. `c.import` загружает именованный файл `.windbind`, когда его запрашивает программа. Ручные привязки работают без libclang. Для автоматических привязок на Linux установите заголовки libclang до сборки Wind, а динамическую библиотеку libclang — до их использования. Для сборки программы Wind также нужны заголовки и библиотеки, указанные в её привязках.

Например, поместите `bindings/math.windbind` рядом с входным файлом:

```text
header <math.h>
link "m"
```

```wnd
c.import <math>
terminal.paste -> math.pow(2.0, 8.0)
```

Пример печатает `256`. Проверка сигнатур, строки, буферы, владение ресурсами и обратные вызовы описаны в [справочнике FFI](LANGUAGE.md#внешние-библиотеки). Для [примера с math и zlib](examples/ffi/main.wnd) также нужны файлы разработки zlib.

## WindFetch

[WindFetch](examples/WindFetch/windfetch.wnd) выводит сведения о системе в терминал Linux. Привязки WindBind лежат рядом с программой. До сборки Wind установите заголовки libclang; для компиляции примера нужна также динамическая библиотека libclang.

```sh
./wind run examples/WindFetch/windfetch.wnd
```

Сведения о видеокарте, экране, диске и пакетах дополняются данными системных утилит, если они доступны.

## Рантайм и режимы сборки

На Linux x86‑64 и macOS Intel/Apple Silicon по умолчанию используется WGC;
для `--boehm` нужны заголовки и библиотека Boehm. На Windows x86‑64 Hosted
использует Boehm из MSYS2 UCRT64. Требования к инструментам и проверка SHA-256
описаны в [инструкции по установке](INSTALL.ru.md). Исходники компилятора и
рантайма находятся в [`src/`](src/) и [`runtime/`](runtime/).

На Linux режим Freestanding собирает проверенный ELF-объект `x86_64-elf` без неявной зависимости от системного рантайма:

```sh
./wind --target=x86_64-elf -o demo.o examples/freestanding/demo.wnd
```

В примере есть директива `target freestanding`. Вызовы между Wind и C или ассемблером задаются через `extern func` и `export func`. [Компоновка и запуск без libc](examples/freestanding/README.md) выполняются отдельно.

## Лицензирование

Компилятор распространяется по [GPL-3.0-only](LICENSES/GPL-3.0-only.txt),
собственные примеры `.wnd` — по [MIT](LICENSES/MIT.txt).
[Wind Output and Runtime Exception](LICENSES/Wind-Output-and-Runtime-Exception.txt)
позволяет распространять независимое приложение с покрытым кодом Wind на
выбранных вами условиях, в том числе закрытых. При распространении приложите
уведомление об авторских правах Wind и текст исключения. Условия сторонних
компонентов не меняются. См. [LICENSE](LICENSE).
