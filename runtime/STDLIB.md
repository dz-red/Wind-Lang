# Стандартная библиотека Hosted

`use math as m` подключает установленный Pure Wind модуль. Остальные
пространства имён из таблицы доступны непосредственно. `wndpkg install`
для них не требуется, `wind.lock` не меняется. API этого раздела доступны
с WGC и Boehm; для Freestanding они не предоставляются.

| Модуль | API |
|---|---|
| `math` | `min(int,int)`, `max(int,int)`, `clamp(int,int,int)`; нижняя граница `clamp` не должна превышать верхнюю |
| `time` | Существующие `now()`, `clock()`, `sleep(seconds)` |
| `random` | `int_below(int) -> int`, равномерное число от нуля до исключённой положительной границы, системный источник |
| `strings` | `size(str) -> int`, `contains(str,str) -> bool`, `slice(str,int,int) -> str` |
| `fs` | `exists(str)`, `is_dir(str)`, `mkdir(str)`, `remove_file(str)` возвращают `bool`; папки создаются по одной, удаление нерекурсивное |
| `path` | `join(str,str) -> str`, `basename(str) -> str`; лексические операции без нормализации или проверки доступа |
| `io` | `read_text(str) -> str`, `write_text(str,str)`, `append_text(str,str)`; ошибки ввода-вывода дают исключение, открытые файлы закрываются при раскрутке |
| `os` | `cwd() -> str`, `platform() -> str` |
| `json` | Существующие `parse(str)`, `decode(str)` и `encode(value)` |
| `terminal` | `is_tty() -> bool` проверяет stdout; текстовый вывод остаётся в `console` |
| `thread` | `cpu_count() -> int`, `yield()` для текущего потока |
| `bytes` | `size(str) -> int`, `at(str,int) -> int` (0–255), `hex(str) -> str` |

Индексы и длины строк измеряются в байтах; `slice` принимает начало
и длину. Выход за границы завершает программу с диагностикой. `bytes`
работает с байтами Wind-строки до первого NUL; это не двоичный буфер.

`thread` не запускает код Wind в чужом потоке. Для будущего `spawn`
нужны отдельная проверка контекста рантайма и корней сборщика, правила
передачи значений и гарантии освобождения ресурсов при `join`.
