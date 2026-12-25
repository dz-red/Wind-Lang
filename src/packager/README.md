# wndpkg: пакеты Wind

Собирается из корня Wind:

```sh
make
make wndpkg
```

Для `wndpkg` нужны dev-пакеты OpenSSL/libcrypto, libcurl (включая 7.81),
libarchive и cJSON. При нестандартном префиксе укажите
`WPK_CRYPTO_CPPFLAGS`, `WPK_CRYPTO_LIBS`, `WPK_DELIVERY_CPPFLAGS` и
`WPK_DELIVERY_LIBS`. Для прямых Git-источников нужен Git с поддержкой
HTTPS. Компилятор этих зависимостей не требует.
Сборка `wind` использует только статический `libwndpkg-core.a` и не требует
OpenSSL, libcurl, libarchive или cJSON. `make wndpkg-core wndpkg-manager`
собирает оба внутренних статических архива. TOML читает закреплённый tomlc99.
`make wndpkg` также собирает совместимый `wind`. При установке CLI ищет его
рядом с собой и запускает внутреннюю офлайн-проверку снимка без GCC, FFI
и исполнения кода пакета.

`make install PREFIX="$HOME/.local"` устанавливает обе программы и на Linux
отдельный `wndpkg-clang`. `make install-wind` оставляет только компилятор
и его данные. Для удаления используйте `make uninstall` или `make uninstall-wind`
с тем же `PREFIX`. Хранилище и проектные `wind.lock` сохраняются.

### Installed tools

`make wind` builds the standalone compiler. `make wndpkg` also builds the
manager and the Linux header reader. Keep the executables together in `bin`.
Only automatic and mixed preparation need the reader and shared libclang.
Use `wndpkg doctor` to check Linux sandbox support as an unprivileged user.
On x86-64 glibc, copy `share/wind/examples/ffi` to a writable directory,
run `python3 prepare.py --manual` there and then `wind run main.wnd`.
The compiler reads `wind.lock` and the local snapshots offline. Install SDKs
separately. Native preparation fails closed without the required sandbox.

## Установка и импорт

```sh
wndpkg install --local /path/to/answer
wind run main.wnd
```

В `answer/answer.wnd`:

```wind
func.number() -> int { return 42 }
```

В `main.wnd`:

```wind
use answer as a
console.print(a.number())
```

Без манифеста имя — имя исходной директории, точка входа — `<name>.wnd`.
Имена пакетов состоят из строчных ASCII-букв, цифр и `_`, начинаются
с буквы и не совпадают с ключевыми и зарезервированными системными именами.
Если нужен другой вход, `wind.toml` может содержать:

```toml
schema = 1
[package]
name = "answer"
version = "1.2.0"
type = "pure"
entry = "src/library.wnd"
```

В этом режиме манифест пакета описывает Pure Wind; `version` и `entry`
опциональны. В `[package]` также можно задать совместимость с компилятором,
например `wind = ">=3.0.0 <4.0.0"`. Имя `wind.toml` и каждый компонент точки входа должны точно
совпадать по регистру с именем на диске, в том числе на регистронезависимой
ФС. Требования к транзитивным пакетам задаются в `[dependencies]`.

Для CLI проект определяется по ближайшему `wind.toml` или `wind.lock` вверх
от рабочего каталога, для Wind — от каталога входной программы. `--local`
без проекта создаёт `wind.lock` в текущем каталоге. Вне проекта используется
пользовательский `global.lock`; `--global` выбирает его явно. При
`wndpkg install --path /custom/store …` передайте `WNDPKG_STORE=/custom/store`
также Wind. Это не меняет приоритет разрешения модулей.
Соседний `.wnd` проверяется первым; оборванная локальная ссылка остаётся
ошибкой импорта. В выбранном проекте отсутствующая запись
или объект не подменяются глобальной версией. Импорты из самого Pure Wind
пакета разрешаются сначала среди его модулей, затем среди его прямых
зависимостей из lock. Приложение может импортировать корневые зависимости;
транзитивный пакет не становится корневым автоматически. До активации Wind разбирает
все `.wnd` в снимке и проверяет граф импортов от точки входа;
семантика конкретной цели проверяется при компиляции программы.

## Снимок и lock

Пакет копируется в staging. SHA-256 рассчитывается по структуре снимка:
после `wndpkg-local-snapshot-v1` и байта NUL обход рекурсивно сортирует имена
в каждом каталоге побайтно. Запись — `D` или `F`, двухбайтовая big-endian
длина относительного пути и путь с `/`; для `F` добавляются 32 байта
SHA-256 содержимого. `.git`, `wind.lock` и служебный `wind.lock.guard`
исключаются. Абсолютный путь, времена, права доступа исходника и порядок
чтения каталога не входят в digest. Символические и жёсткие ссылки,
специальные файлы и коллизии регистра отклоняются. Передайте физический
путь к исходной директории, если её внешний путь содержит ссылку.
Относительные имена
файлов в локальном снимке должны быть переносимым печатным ASCII;
пути к исходному каталогу, проекту и store могут содержать Unicode.

Видимый ключ в TOML включает имя, опциональную настоящую SemVer, origin
`local:sha256:<digest>`, SHA-256, точку входа и `target = "any"`.
Физические объекты `objects/sha256/<digest>/` разделяются только при
идентичном содержимом. `target = "any"` обозначает исходники: ограничения
Hosted/Freestanding по-прежнему проверяет Wind. Установленный экземпляр не
перезаписывается; повтор того же снимка идемпотентен, а для смены закреплённого
снимка нужны команды обновления окружения. Изменение оригинала не меняет
установленный объект. Хранилище считается пользовательским: не редактируйте
содержимое объектов вручную. Компилятор не запускает менеджер и не перепроверяет
хеш каждого файла при импорте.

Фиксация установки публикует сначала весь объект, затем заменяет один lock
под блокировками. На POSIX синхронизируются файлы и каталоги снимка,
каталог объектов и каталоги до и после замены lock. При ошибке до замены
прежний lock остаётся рабочим; готовый невостребованный объект может
остаться на диске. Если синхронизация не удалась после замены, CLI
сообщает, что новый lock уже виден, но его сохранность не подтверждена.
Win32 использует запись файлов и `MoveFileExW` с `MOVEFILE_WRITE_THROUGH`;
эта ветвь не обещает эквивалент POSIX `fsync` каталога.

## Разрешение и управление окружением

Обычная установка директории закрепляет её снимок по digest.
`wndpkg install name` выбирает среди локально сохранённых кандидатов;
`wndpkg install name@1.2.3` закрепляет требование к версии. Для добавления
нескольких локальных кандидатов и выбора графа одной командой:

```toml
schema = 1
[dependencies]
answer = "^1.2.0"

[[local]]
path = "packages/answer-1.2.0"

[[local]]
path = "packages/common-2.0.0"
```

```sh
wndpkg install --local -f requirements.toml --dry-run
wndpkg install --local -f requirements.toml
wndpkg list
wndpkg upgrade answer
wndpkg downgrade answer@1.2.0
wndpkg uninstall answer
```

Пути в `[[local]]` относительны к файлу требований. Пустая таблица
`[dependencies]` позволяет добавить кандидатов без новых корней.
Поддерживаются полная SemVer, `latest`, `^`, `~`, сравнения
`=`, `<`, `<=`, `>`, `>=` и конъюнкция сравнений через ASCII-пробелы.
Prerelease требует точного указания, build metadata не влияет на порядок
SemVer, но точный запрос различает её. Снимок без SemVer выбирается
через директорию или `name@sha256:<digest>`, а не через диапазон.

Резолвер предпочитает прежний lock, пока выбор совместим, и перебирает
другие кандидаты при конфликте. В выборе без закреплённого экземпляра
версии сортируются по precedence SemVer, затем по полному написанию
версии и digest. Lock v1 читается как набор прямых digest-закреплений.
При успешной смене окружения lock v2 фиксирует таблицу `[roots]`, весь
граф `[[package]]`, рёбра, версии и источники. `uninstall` не удаляет
необходимую транзитивную зависимость и не удаляет файлы объектов.
`--dry-run` читает локальные данные, не записывает снимки и не активирует
lock; полная проверка разбора и импортов выполняется при применении.

`wndpkg doctor` проверяет lock, метаданные, контрольные суммы снимков и
наличие `wind` рядом с CLI. `wndpkg doctor --recover` под блокировками
удаляет прерванные staging-данные хранилища и помеченные данные записи
lock текущего окружения. Готовые объекты не удаляются восстановлением.

## Ручная сборка мусора

`gc` не удаляет из обычного store: произвольно скопированные lock могут
ссылаться на его объекты. Для явного управления создайте новый пустой
store и зарегистрируйте каждый проект или глобальный lock, которому
разрешён доступ:

```sh
export WNDPKG_STORE=/absolute/path/to/managed-store
wndpkg store init
wndpkg store register --local
wndpkg gc --dry-run
wndpkg gc
```

Wind удерживает блокировку чтения управляемого store до конца компиляции
и отпускает её перед `run`. Скопированный в незарегистрированный каталог
lock не используется с таким store. Если зарегистрированный lock
утерян или повреждён, GC сохраняет объекты до восстановления lock или
явного `wndpkg store unregister [абсолютный-путь-к-lock]`. `gc` показывает
список, размер и digest, требует `y` и ручной ввод `DELETE`; после этого
заново получает блокировку и перепроверяет ссылки и список. При изменении
списка оба подтверждения запрашиваются повторно.

## Реестры и доставка

Встроенного официального адреса или ключа нет. Идентификатор, базовый
HTTPS URL, публичный Ed25519-ключ (32 байта в виде 64 строчных hex-цифр)
и нижнюю границу поколения следует получить доверенным способом:

```sh
wndpkg registry add example https://registry.example.invalid/wind PUBLIC_KEY_HEX 1
wndpkg sync example
wndpkg search answer --registry example
wndpkg info answer --registry example
wndpkg install --registry example answer@^1.2.0
wndpkg install --offline --registry example answer@^1.2.0
```

Для реестровых требований в локальном `[dependencies]` можно записать
`answer = "registry:example:^1.2.0"`. Зависимости из подписанного индекса
всегда относятся к тому же реестру. При отсутствии версии, ошибке
проверки или загрузки имя не переходит к другому источнику. `install`
разрешает версии по сохранённому индексу; индекс обновляется только
через `sync`. `registry list` показывает состояние доверия,
`registry disable ID` отключает источник без удаления истории, а
`registry enable ID` возвращает его. Ротация сохраняет историю:

```sh
wndpkg registry rotate example NEW_PUBLIC_KEY_HEX MIN_GENERATION --confirm-key-rotation
```

Индекс версии 1 состоит из `index.json` и `index.sig` (ровно 64 байта
отделённой подписи Ed25519 над неизменёнными байтами JSON). Используется
ASCII-подмножество UTF-8 без escape-последовательностей в строках;
ключи объектов уникальны. `generation` и `expires` — десятичные строки
без ведущих нулей; `expires` задаёт момент UTC в секундах Unix. Например:

```json
{
  "schema": 1,
  "id": "example",
  "generation": "1",
  "expires": "1893456000",
  "packages": [{
    "name": "answer",
    "version": "1.2.0",
    "entry": "answer.wnd",
    "target": "any",
    "archive": "https://cdn.example.invalid/answer-1.2.0.tar.gz",
    "sha256": "<64 lowercase hex characters>",
    "snapshot": "<64 lowercase hex characters>",
    "dependencies": {"common": "^2.0.0"}
  }]
}
```

`sha256` — digest архива, `snapshot` — digest распакованного дерева по
тому же алгоритму, что для локальных пакетов. Необязательное `wind`
задаёт совместимость с Wind. Поддерживаются TAR, TAR.GZ и ZIP без
ссылок, специальных файлов и зашифрованных записей. Пути считаются
относительно корня архива; отдельной внешней папки не добавляется.
Если манифест есть, его метаданные проверяются против подписанной записи.
Лимит загрузки — 128 МиБ, содержимого снимка — 256 МиБ.

Доставка использует TLS с проверкой сертификата и имени сервера,
без перенаправлений. Для частного HTTPS при необходимости укажите
`WNDPKG_CA_FILE` на доверенный CA в PEM. `sync` проверяет подпись, срок
действия, минимальное и последнее принятое поколение, а также
неизменность ранее опубликованных версий. Просроченный индекс не
добавляет новых кандидатов. Уже выбранный пакет остаётся доступен из
проверенного локального объекта или архива. `--offline` запрещает
сетевые операции, а `--dry-run` не загружает файлы и не активирует
окружение. `clean` удаляет только кеш скачанных архивов.

Прямой Git-источник задаётся как `wndpkg install 'https://host/path.git#FULL_COMMIT'`.
Нужен полный идентификатор SHA-1 или SHA-256; ветки, теги, симлинки и
подмодули не принимаются. Установщик использует временный bare-репозиторий,
не делает checkout и сверяет распакованные файлы с объектами commit.
`--offline` использует только ранее проверенный локальный снимок.

Публикация относится к следующему этапу.

### Подготовка записи для ручного PR

`wndpkg publish ARCHIVE URL` локально проверяет версионированный пакет с
`wind.toml` (Pure Wind или `source`) и печатает один неподписанный элемент
массива `packages`. Для `source` требуется изоляция сборки. Например, из
каталога рядом с `answer/`:

```sh
tar -czf answer.tar.gz -C answer wind.toml answer.wnd
hash=$(sha256sum answer.tar.gz | cut -d' ' -f1)
wndpkg publish answer.tar.gz "https://cdn.example.invalid/$hash/answer.tar.gz"
```

Замените домен на свой. Путь должен содержать SHA-256 архива. Команда
не обращается к серверу, не сверяет владельца имени и занятость версии,
не загружает файлы, не создаёт PR и не подписывает индекс. Проверьте
JSON, разместите неизменяемый архив по указанному адресу и предложите
запись сопровождающему реестра. При проверке PR повторно сверьте хеши
и полномочия автора; ключ реестра должен оставаться вне окружения PR.

## Native и Hybrid

### Интерфейс C, lock v4

В корне пакета используйте `schema = 2`, `type = "native"` или `"hybrid"` и
`[native]` с `schema = 1`. Пример для Linux x86‑64 glibc:

```toml
[native]
schema = 1
headers = ["math.h"]
mode = "clang"
functions = [{name="root", symbol="sqrt"}]
providers = [{target="x86_64-linux-gnu", kind="system", capability="libm"}]
```

В режиме `manual` задайте `params=["double"], result="double"` в записи
`root`. Режим можно переопределить у каждой функции. Только для `clang`
нужна утилита `wndpkg-clang` рядом с `wndpkg`, собранная с заголовками
libclang, и сама библиотека в системном окружении изоляции. Из заголовков
извлекаются сигнатуры перечисленных символов. Явно указанные типы должны
совпасть. Записи, буферы и их длины, владение строками, ресурсами и время
жизни обратных вызовов описывайте явно, как в [примере](../../packaging/ci/ffi/manual.toml).
Оба режима проверяют ABI и линковку через GCC без запуска тестовой программы.

Для локальной подготовки:

```sh
wndpkg ffi generate --target x86_64-linux-gnu
wndpkg ffi generate --target x86_64-linux-gnu --check
```

`--check` сверяет байты интерфейса без перезаписи. Для пакета без `wind.toml`
передайте `--spec /path/to/input.toml` с единственной таблицей `[native]` и
её вложенными таблицами. Имя берётся из каталога; `<имя>.wnd` означает Hybrid.
Храните `wind.api.toml` и `wind.plan.toml` вместе. Перед установкой таких
готовых файлов нужно доверять поставщику и проверять происхождение пакета.

Из проекта выполните `wndpkg install --local --offline /path/to/package`.
При наличии манифеста установка заново готовит интерфейс в снимке.
`--dry-run` для ручного режима с готовой библиотекой требует `wind.api.toml`,
проверяет описание и хеш без запуска компилятора C. Для `kind = "source"`
он проверяет описание без сборки и проверки ABI. Для подготовки нужны bubblewrap, GCC и
binutils. Для манифеста с автоматической генерацией используйте `ffi generate --check`
вместо `install --dry-run`. Если изоляция недоступна, подготовка завершается ошибкой.
При компиляции готового проекта достаточно Wind с runtime и системного
toolchain. Пакетные заголовки и CLI менеджера больше не нужны.

Для выбранной цели укажите `kind = "system"` и
`capability` (например `libm`), либо `kind = "static"` и упорядоченный
`files = [{role="archive",path="lib/libexample.a",sha256="…"}]`.
Для static заголовки берутся из `include/`. В обоих случаях можно добавить
`libraries = ["pthread", "m"]`. Порядок и повторы сохраняются.
См. [тест с двумя архивами](../../packaging/ci/ffi/manual.py).

В Linux для `kind = "shared"` укажите
`files = [{role="shared",path="lib/libexample.so",sha256="…"}]`.
Для локальной установки и Git порядок выбора для одной цели: `static`,
`shared`, `source`. Ошибка проверки выбранного файла останавливает установку.
`system` объявляется отдельно от других вариантов для той же цели.
Для подписанного исходного пакета выбранный вариант должен быть `source`.
У каждой `.so` должен быть SONAME, совпадающий с именем файла, например
`gcc -fPIC -shared -Wl,-soname,libexample.so example.c -o libexample.so`.
Частные зависимости перечисляются в том же `files` или поставляются
прямыми зависимостями из `[dependencies]`. Для каждой связи нужен ровно
один поставщик. Циклы и коллизии имён отклоняются. Потребителям
нужен `-Wl,-rpath,'$ORIGIN'`. Версионные имена файлов, RPATH и посторонние
пути RUNPATH не поддерживаются. Допустимы зависимости от libc целевого
профиля и для glibc от libm, libpthread, libdl, librt. Проверка охватывает
DT_NEEDED и не обнаруживает произвольный `dlopen` в коде библиотеки.
Запускайте только доверенный код. Переносите `app` вместе с каталогом
`app.libs-<хеш>`; каталоги предыдущих сборок автоматически не удаляются.

Вызовы: `use cmath as cm` и `cm.pow(2.0, 8.0)`, либо `take pow from cmath`.
В Hybrid собственный интерфейс доступен через `use native as raw`.
Внешнему коду доступны функции Wind и C-функции с `public = true`.

### Сборка нативного пакета из исходников

В `[[native.providers]]` выберите `kind = "source"` и целевую платформу.
`wndpkg install` запускает сборку в изоляции и проверяет интерфейс с
полученным архивом. В подписанном индексе `target = "native"` требует
метаданных `build` и исходного снимка с `wind.toml`. Для подготовленного
снимка с `wind.api.toml` и `wind.plan.toml` используется `target = "ffi"`.
В корне манифеста укажите систему сборки и выходной архив:

```toml
[build]
system = "make"
output = "libexample.a"
```

Допустимы `make`, `cmake` и `meson`. Makefile запускается из рабочего
каталога с исходниками в `/source` и `VPATH=/source`; CMake и Meson
используют отдельный каталог сборки и Ninja. Входные заголовки остаются
в `include/`; `output` — путь к `.a` относительно каталога сборки
или имя `libexample.so` в корне каталога сборки.

Для сборки на Linux нужны GCC, bubblewrap, `prlimit` и `timeout`.
Менеджер монтирует снимок только для чтения и даёт сборке временный
рабочий каталог, фиксированное окружение и отдельное сетевое пространство.
Изоляция обязательна. Для результата фиксируются SHA-256 исходного снимка,
вид сборки, цель и SHA-256 архива. Это фиксирует выбор входов и результата;
побайтовая воспроизводимость при замене toolchain не гарантируется.
После изменения формата отпечатка рецепта старой сборке из исходников
может потребоваться повторная подготовка в новом окружении. Бинарный
Pure Wind этим форматом не поддерживается.

### Профиль SDK

Задайте `WNDPKG_SDK` как абсолютный путь к локальному TOML перед установкой,
`doctor` и компиляцией. Используйте доверенный файл вне пакета. В `[files]`
задайте абсолютные пути к обычным файлам без символических ссылок:
`compiler`, `linker`, `headers`, `libc`, `build_make` (либо `build_cmake`,
`build_meson`) для используемых рецептов и `lib_ИМЯ` для каждой системной
библиотеки, например `lib_m`. В `[versions]` укажите строку версии для
каждого ключа. Пример создания профиля — [sdk.py](tests/sdk.py).

В Linux для подготовки используются системные `/usr/bin/gcc`, `ld` и
инструменты сборки. Указывайте их конечные файлы после разрешения ссылок.
В `wind.lock` сохраняется общий SHA-256 цели, упорядоченных ключей, меток
версий и содержимого файлов. Пути разрешаются заново. Для `kind="system"`
поле `system_version="2.41"` требует точного совпадения с меткой основной
библиотеки в профиле. Установка системных пакетов остаётся ручной.
Метки задаёт администратор. Проверка охватывает перечисленные файлы;
один заголовок или linker script не удостоверяет всё дерево SDK и все
загружаемые во время исполнения библиотеки.

### Одноразовые VM

Экспериментальные цели: `x86_64-windows-ucrt`, `x86_64-apple-darwin`,
`aarch64-apple-darwin`. Требуются реальные испытания на каждой ОС.
Для Windows в `files` сначала укажите `lib/libexample.dll` с ролью `shared`,
затем `lib/libexample.dll.a` с ролью `import`. Переносите DLL рядом с
`app.exe`; используйте пустой каталог назначения. Для macOS нужна подписанная
`lib/libexample.dylib` с ID `@rpath/libexample.dylib`, частными зависимостями
через `@loader_path/` и каталогом `app.libs-<хеш>` рядом с `app`.

Администратор задаёт абсолютные пути `WNDPKG_VM_PYTHON`, `WNDPKG_VM_RUNNER`
([controller.py](vm/controller.py)) и `WNDPKG_VM_CONFIG`. JSON-конфигурация
по ключу цели содержит `vbox` (VBoxManage), `template` и `snapshot` (UUID),
`python` и `agent` (пути в госте). Используйте выключенный снимок той же
ОС и архитектуры, ограниченный диск, без сети, общих папок, проброса
устройств и секретов. Нужны Guest Additions и непривилегированный `windbuild`
с доступом к гостевому управлению. Единственная папка `source` подключается
на время задания только для чтения. Отказ VM останавливает подготовку.

В госте установите [guest.py](vm/guest.py) и рядом защищённый `guest.json`
с ключами `source` (точка монтирования), `cc`, `path` (PATH гостя),
`reader` и на macOS `sdk`. Инструменты и SDK защищены от записи. Для режима
clang соберите `make wndpkg-clang` (Windows: `make wndpkg-clang.exe`)
с `WIND_CLANG_INCLUDE` и разместите соответствующую libclang рядом с reader.
`wndpkg doctor` проверяет запуск агента. Полный сценарий — [desktop.py](tests/desktop.py).

### Проверка реестра

`wndpkg registry check INDEX` проверяет схему локального JSON с ID `official`.
Подпись и доверие проверяются при синхронизации. `wndpkg registry official`
требует встроенных в поставку URL, публичного ключа и минимального поколения.
В сборке без этих параметров команда отказывает. Для своего реестра
используйте отдельный ID и `registry add`.

## Тесты

```sh
cc -Isrc/packager/include src/packager/tests/semver.c \
  src/packager/build/libwndpkg-core.a -o /tmp/wndpkg-semver
/tmp/wndpkg-semver
python3 src/packager/tests/stage1.py ./wind ./wndpkg
python3 src/packager/tests/stage2.py ./wind ./wndpkg
python3 src/packager/tests/stage3.py ./wind ./wndpkg
python3 src/packager/tests/stage4.py ./wind ./wndpkg --build make
python3 src/packager/tests/shared.py ./wind ./wndpkg gcc wgc
python3 src/packager/tests/publish.py ./wndpkg
python3 packaging/ci/ffi/manual.py ./wind ./wndpkg --clang-api
python3 packaging/ci/ffi/fetch.py ./wind ./wndpkg
python3 packaging/ci/wndpkg-baseline.py ./wind
```

Проверка замены каталога и инъекция ошибок синхронизации на Linux:

```sh
cc -Isrc/packager/include -Isrc/packager/src -Isrc/packager/vendor/tomlc99 src/packager/tests/directory.c \
  src/packager/build/libwndpkg-core.a -o /tmp/wndpkg-directory
/tmp/wndpkg-directory "$(mktemp -d)"
cc -fPIC -shared src/packager/tests/fsync_fault.c -o /tmp/wndpkg-fsync.so -ldl
python3 src/packager/tests/stage1.py ./wind ./wndpkg --fsync-fault /tmp/wndpkg-fsync.so
```

Тесты на Windows принимают имена `wind.exe` и `wndpkg.exe`; на Linux x86-64
сценарий также проверяет Freestanding объект и динамические зависимости.
