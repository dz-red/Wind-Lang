# Установка Wind

[English](INSTALL.md)

Цели сборки Wind 4.0.0 включают Linux x86‑64 и AArch64, Windows x86‑64 и
macOS на Intel и Apple Silicon. Скачивайте сборку только для цели,
представленной в списке файлов релиза.
Инструменты и ограничения — в [таблице платформ](packaging/README.md).

## Linux

Для сборки нужны GNU Make, GCC и системные средства разработки C. Сам
Wind можно собрать через `make CC=clang`. Hosted использует GCC из `PATH`
по умолчанию; `--cc=clang` выбирает Clang. WGC входит в поставку, а для
`--boehm` установите заголовки и библиотеку (`gc` в Arch/CachyOS,
`libgc-dev` в Debian/Ubuntu).

`make wind`, `make install-wind` и `make uninstall-wind` работают без менеджера
и libclang. `make install` помещает `wind`, `wndpkg` и на Linux `wndpkg-clang`
в общий `bin`. Для сборки менеджера на Debian нужны `libssl-dev`,
`libcurl4-openssl-dev`, `libarchive-dev` и `libcjson-dev`. Для подготовки
нативных пакетов запустите `wndpkg doctor` от обычного пользователя.
Понадобятся bubblewrap, prlimit, timeout, GCC и SDK выбранной библиотеки.
Менеджер не устанавливает системные зависимости автоматически.

Для автоматического и смешанного режимов установите `libclang-dev` до сборки
помощника и обеспечьте доступ к совместимой libclang во время подготовки.
Если заголовки вне стандартного пути, укажите `make wndpkg WIND_CLANG_INCLUDE=/path/to/include`.
Ручным интерфейсам и сборке по готовому снимку libclang не нужна.
Для примера установите `zlib1g-dev`.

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
одним префиксом. Скопируйте `share/wind/examples/ffi` в доступный для записи
каталог. На Linux x86‑64 glibc выполните там `python3 prepare.py --manual`,
затем `wind run main.wnd`. Справка: `share/doc/wind/wndpkg.md`.
При обновлении через Make укажите прежний префикс. Удаляются только неизменённые
устаревшие примеры и иконки. Переносимый архив распакуйте в чистый каталог.

Скачайте архив и `SHA256SUMS` из одной записи на
[официальной странице релизов](https://github.com/dz-red/Wind-Lang/releases).
Для PKG и архива 4.0.0 под Apple Silicon используйте `SHA256SUMS.macos-arm64`.
Проверьте, что задание для вашего файла прошло в CI-прогоне релиза. Если скачан весь
комплект, выполните `sha256sum -c SHA256SUMS` (на macOS —
`shasum -a 256 -c SHA256SUMS`). Для одного файла выполните
`sha256sum <файл>` или `shasum -a 256 <файл>` и сравните полный хеш
со строкой для этого файла в `SHA256SUMS`.
Распакуйте архив в отдельный каталог и добавьте его `bin` в `PATH`.
Для удаления уберите каталог и запись `PATH`. Выберите Linux-архив
под свою архитектуру и libc. Сборки glibc используют Ubuntu 22.04 на x86‑64
и Ubuntu 24.04 на AArch64. Архивы с `musl` в имени собираются на Alpine 3.24.
Если подходящего архива нет, используйте нативный пакет или соберите
Wind из исходников.
Для компиляции программ из архива по-прежнему нужен системный стек C.

### Пакетные менеджеры Linux

На [GitHub Pages](https://dz-red.github.io/Wind-Lang/) доступны подписанные
репозитории для x86‑64. Подключайте только репозиторий своей версии
дистрибутива и libc. Команды подключения проверяют ключ перед импортом:

| Система | Подключение | Установка | Обновление | Удаление |
| --- | --- | --- | --- | --- |
| Debian 12/13, Ubuntu 22.04/24.04/26.04 | [Ключ APT и `Signed-By`](INSTALL.md#debian-and-ubuntu-apt). Выберите `bookworm`, `trixie`, `jammy`, `noble` или `resolute`. | `sudo apt install wind-lang` | `sudo apt update && sudo apt install --only-upgrade wind-lang` | `sudo apt remove wind-lang` |
| Fedora 44/45 | [Ключ RPM и файл `wind.repo`](INSTALL.md#fedora-and-opensuse-rpm). Выберите `fedora-44` или `fedora-45`. | `sudo dnf install wind-lang` | `sudo dnf upgrade --refresh wind-lang` | `sudo dnf remove wind-lang` |
| openSUSE Leap 16.0 / Tumbleweed | [Ключ RPM и файл `wind.repo`](INSTALL.md#fedora-and-opensuse-rpm). Выберите `opensuse-leap-16.0` или `opensuse-tumbleweed`. | `sudo zypper refresh wind && sudo zypper install --from wind wind-lang` | `sudo zypper refresh wind && sudo zypper update wind-lang` | `sudo zypper remove wind-lang` |
| Alpine 3.24, musl | [Ключ APK и настройка репозитория](INSTALL.md#alpine-324-apk-musl). Команды выполняются от root. | `apk add wind-lang` | `apk update && apk upgrade wind-lang` | `apk del wind-lang` |
| Void Linux, glibc/musl | [Файл `20-wind.conf` и проверка отпечатка](INSTALL.md#void-linux-xbps). Выберите `glibc` или `musl`. | `sudo xbps-install -S wind-lang` | `sudo xbps-install -Su wind-lang` | `sudo xbps-remove wind-lang` |

После установки выполните `wind --version`. Для Debian и Ubuntu можно также
скачать [отдельный `.deb` и его контрольную сумму](https://github.com/dz-red/Wind-Lang/releases/tag/linux-packages-v2.0.0).

**Arch Linux.** Установите один из проверенных пакетов `wind-lang` или
`wind-lang-bin` командой `sudo pacman -U ./package.pkg.tar.zst`. Для локальной
сборки сначала [подставьте проверенные контрольные суммы](packaging/README.md#building-candidate-recipes),
затем запустите `makepkg -si` от обычного пользователя с `base-devel`.
Публикация в AUR отложена.

**Nix.** С включёнными flakes установите из стабильного тега командой
`nix profile install 'github:dz-red/Wind-Lang/v4.0.0#wind'` после публикации тега, удалите командой
`nix profile remove wind`. `flake.lock` фиксирует nixpkgs.
Рецепт нацелен на Linux x86‑64 и AArch64, Hosted/WGC и GCC; Boehm и
подготовка нативных пакетов в нём не настроены.

Для других дистрибутивов см. [состояние пакетов и инструкции для сопровождающих](packaging/README.md).

### Типы файлов в Linux

Сборка из текущих исходников и обновлённые рецепты пакетов регистрируют
тип `.wnd` (`text/x-wind`) с иконками темы `hicolor`. Редактор по умолчанию не
меняется, команда запуска Wind при открытии файла не добавляется. Редактор
можно выбрать в меню «Открыть с помощью». В уже опубликованных установщиках,
архивах и пакетах v2.0.0 этой возможности нет.

Для `make install` и `make uninstall` используйте префикс, чей каталог
`share` входит в пути поиска рабочего стола (обычно `~/.local` или
`/usr/local` при стандартных путях XDG). Установите пакеты `shared-mime-info`
и `hicolor-icon-theme`. Make обновляет кэши при наличии соответствующих
утилит; с `DESTDIR` или `UPDATE_DESKTOP_CACHES=no` обновление пропускается.
У нативных пакетов кэши обновляет пакетный менеджер. Распаковка переносимого
архива сама по себе ничего не регистрирует.

Текущий пакет Nix содержит те же ресурсы в `share`. На NixOS добавьте пакет
в `environment.systemPackages` при включённом `xdg.mime.enable`. Если рабочий
стол не подключает иконки, добавьте `/share/icons` в `environment.pathsToLink`.
База MIME обновится при пересборке системы. Отдельный `nix profile install`
только создаёт ссылки на ресурсы: распознавание зависит от путей XDG и от
того, формирует ли базу MIME система или менеджер профиля.

## Windows x86‑64

Установщик добавляет `bin` Wind в пользовательскую переменную `Path` и
удаляет собственную запись при деинсталляции. Полностью закройте приложение
терминала и откройте его заново из меню «Пуск». Новая оболочка, запущенная из
старого терминала, наследует старый `Path`. Чтобы MSYS2 UCRT64 унаследовал
Windows `Path`, запустите `msys2_shell.cmd -ucrt64 -full-path`.
Если установщик не может подтвердить изменение, откройте «Изменение
переменных среды текущего пользователя» и добавьте установленный `bin`
отдельной строкой в пользовательскую переменную `Path`.

В MSYS2 UCRT64 установите `make`, `mingw-w64-ucrt-x86_64-gcc` и
`mingw-w64-ucrt-x86_64-gc`, затем выполните `make -j` в оболочке UCRT64.
Для `--cc=clang` используйте пакет `mingw-w64-ucrt-x86_64-clang` и `clang`,
а не `clang-cl`. Для сборки и запуска программ добавьте каталог `ucrt64/bin`
в `PATH`: там находятся компиляторы и DLL Boehm. Boehm остаётся сборщиком
по умолчанию. WGC можно выбрать явно (`wind run --wgc --cc=clang file.wnd`);
подготовка Native остаётся экспериментальной и требует изолированной VM.
Для `wndpkg.exe` установите через pacman в UCRT64
`mingw-w64-ucrt-x86_64-{curl,libarchive,cjson,openssl}` и оставьте `ucrt64/bin` в PATH для DLL.
Пути Unicode, передаваемые внешнему компилятору,
проверяются отдельно для каждой связки.

Установщик может добавить `bin` Wind в пользовательский
`PATH`; после установки откройте новую оболочку. Удалите Wind через список
установленных приложений: удаляется добавленная установщиком запись, а
существующая пользовательская запись сохраняется. MSYS2 ставится отдельно.
В оболочке UCRT64 выполните `pacman -S --needed mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-gc`.
Графический установщик на русском и английском открывает соответствующее руководство.
ZIP можно распаковать и удалить вручную. У установщика нет подписи
издателя, поэтому SmartScreen может показать предупреждение. Проверьте
источник и полный хеш из `SHA256SUMS` командой
`Get-FileHash -Algorithm SHA256 .\wind-4.0.0-windows-x86_64-setup.exe`.
Не отключайте защиту системы ради непроверенного файла. Сборка установщика
и уведомления описаны в [английской инструкции](INSTALL.md#windows-x86-64).

В текущем установщике Inno Setup отдельный флажок для типов файлов по
умолчанию снят. Если его включить, иконка Wind назначается только
для `.wnd`, если ещё нет ассоциации по умолчанию. Приложение и
команда двойного щелчка не назначаются. Выбранный в Windows редактор и его
иконка могут иметь приоритет. При удалении Wind убирает свои иконки и записи,
сохраняя выбор редактора. ZIP не регистрирует типы файлов.

## macOS Intel и Apple Silicon

Проверьте `SHA256SUMS` и откройте PKG для своей архитектуры: `arm64` для
Apple Silicon, `x86_64` для Intel. Пакет устанавливает Wind в `/usr/local`;
команда — `/usr/local/bin/wind`. Для удаления выполните
`sudo sh packaging/macos/uninstall.sh` из соответствующего архива исходников.
Для ручной установки распакуйте архив в отдельный каталог и добавьте его
`bin` в PATH. PKG и архивы не подписаны Developer ID и не нотарифицированы.

Выполните `xcode-select --install`, затем `make CC=clang`. Установка и
удаление через Makefile такие же, как на Linux (`CC=clang` можно указать
явно). Для программ используйте `wind build --cc=clang main.wnd`.
Для Boehm установите `bdw-gc`, при необходимости добавьте его `include`
в `CPATH` и `lib` в `LIBRARY_PATH`; при запуске нужна установленная `.dylib`.
Подготовка Native экспериментальна и требует изолированной VM. Для `wndpkg` выполните
`brew install curl libarchive openssl@3 cjson`. Добавьте каталоги `include`
и `lib` этих формул в `CPATH` и `LIBRARY_PATH` перед `make wndpkg CC=clang`.
Сохраните библиотеки после сборки. Проверка настроена для Hosted Mach-O
на macOS 15. Архивы без подписи Developer ID и нотарификации; Gatekeeper
может предупредить или заблокировать скачанный бинарник. Проверьте
происхождение и хеш. Если запуск заблокирован, соберите Wind из проверенного
архива исходников, оставив Gatekeeper включённым. Более старые macOS не
входят в матрицу проверок релиза.

CLI-архив не регистрирует UTI и иконки Finder для `.wnd`.
Launch Services читает объявления из `Info.plist` приложения. У переносимого
CLI нет пакета `.app`; добавлять его только ради регистрации означало бы
усложнить установку и удаление. Файлы `.wnd` можно открывать в текстовом
редакторе.

## Состав поставки

Публичный бинарный архив выходит вместе с `wind-4.0.0-source.tar.gz`
из той же сборки, `SHA256SUMS` и применимыми уведомлениями. Условия для
генерируемого C и скомпилированных программ описаны в [LICENSE](LICENSE).
При распространении независимой программы с кодом, покрытым исключением,
приложите уведомление об авторских правах Wind и текст исключения. Они
установлены в `share/licenses/wind`: `LICENSE` и
`Wind-Output-and-Runtime-Exception.txt`. Для сторонних библиотек, включая
Boehm, если он входит в вашу поставку, действуют их собственные условия.
