# Установка Wind

[English](INSTALL.md)

Локально проверена поставка для Linux x86‑64. Windows x86‑64 и macOS
Intel/Apple Silicon остаются кандидатами до нативной приёмки. Текущая
версия `dev` — не номер релиза.

## Linux

Для сборки нужны GNU Make, GCC и системные средства разработки C. Сам
Wind можно собрать через `make CC=clang`. Hosted использует GCC из `PATH`
по умолчанию; `--cc=clang` выбирает Clang. WGC входит в поставку, а для
`--boehm` установите заголовки и библиотеку (`gc` в Arch/CachyOS,
`libgc-dev` в Debian/Ubuntu). Автоматический WindBind, включая WindFetch,
требует заголовки libclang при сборке Wind и совместимую библиотеку
libclang при запуске. Для явных привязок нужны только заголовки и библиотеки,
которые указывает программа. Для Freestanding `x86_64-elf` проверен
системный GCC на Linux x86‑64; для примера дополнительно нужен binutils.

```sh
make -j
make install PREFIX="$HOME/.local"
export PATH="$HOME/.local/bin:$PATH"
wind --version
wind run main.wnd -- 'аргумент с пробелами'
```

Удаление: `make uninstall PREFIX="$HOME/.local"`. Без `PREFIX` используется
`/usr/local`. Для пакетной сборки используйте `make install PREFIX=/usr
DESTDIR=/path/to/staging`. Держите `bin/wind` и `share/wind/runtime` под
одним префиксом. Привязки в `share/wind/examples/ffi` — примеры, не глобальные
импорты.

Для бинарного архива проверьте `SHA256SUMS` из той же сборки командой
`sha256sum -c SHA256SUMS` (на macOS — `shasum -a 256 -c SHA256SUMS`).
Распакуйте архив в отдельный каталог и добавьте его `bin` в `PATH`.
Для удаления уберите каталог и запись `PATH`. Linux-архив CI ориентируется
на glibc Ubuntu 24.04; на старой glibc или musl собирайте из исходников.
Для компиляции программ из архива по-прежнему нужен системный стек C.

**Arch/CachyOS.** Возьмите `wind-source.tar.gz` из той же сборки и проверьте
сумму. Положите рядом с копией `packaging/arch/PKGBUILD` и запустите
`makepkg -si` от обычного пользователя. Удаление: `sudo pacman -R wind`.

**Nix.** С включёнными flakes выполните `nix build .#wind` и
`nix run .#wind -- --version`. Установка в профиль: `nix profile install
.#wind`, удаление: `nix profile remove wind`. `flake.lock` фиксирует nixpkgs.
Рецепт нацелен на Linux x86‑64 и AArch64, Hosted/WGC и GCC; Boehm и
автоматический WindBind в нём не настроены.

## Windows x86‑64 — кандидат

В MSYS2 UCRT64 установите `make`, `mingw-w64-ucrt-x86_64-gcc` и
`mingw-w64-ucrt-x86_64-gc`, затем выполните `make -j` в оболочке UCRT64.
Для `--cc=clang` используйте пакет `mingw-w64-ucrt-x86_64-clang` и `clang`,
а не `clang-cl`. Для сборки и запуска программ добавьте каталог `ucrt64/bin`
в `PATH`: там находятся компиляторы и DLL Boehm. Доступны Boehm и явные
сигнатуры WindBind. Пути Unicode, передаваемые внешнему компилятору,
проверяются отдельно для каждой связки.

Неподписанный установщик CI может добавить `bin` Wind в пользовательский
`PATH`; после установки откройте новую оболочку. Удалите Wind через список
установленных приложений: удаляется добавленная установщиком запись, а
существующая пользовательская запись сохраняется. MSYS2 ставится отдельно.
ZIP можно распаковать и удалить вручную. Для сверки суммы используйте
`Get-FileHash -Algorithm SHA256`. Сборка установщика и комплектация
уведомлениями описаны в [английской инструкции](INSTALL.md#windows-candidate-x86-64).

## macOS Intel и Apple Silicon — кандидаты

Выполните `xcode-select --install`, затем `make CC=clang`. Установка и
удаление через Makefile такие же, как на Linux (`CC=clang` можно указать
явно). Для программ используйте `wind build --cc=clang main.wnd`.
Для Boehm установите `bdw-gc`, при необходимости добавьте его `include`
в `CPATH` и `lib` в `LIBRARY_PATH`; при запуске нужна установленная `.dylib`.
WindBind использует явные сигнатуры. Проверка настроена для Hosted Mach-O
на macOS 15; более старые версии, подпись и нотарификация не проверены.

## Состав поставки

Публичный бинарный архив должен выходить вместе с `wind-source.tar.gz`
из той же сборки, `SHA256SUMS` и применимыми уведомлениями. Условия для
генерируемого C и скомпилированных программ описаны в [LICENSE](LICENSE).
