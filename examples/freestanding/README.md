# Wind Freestanding без libc

Из корня репозитория на Linux x86-64 с GCC и GNU binutils.
Для сборки объектов Wind через Clang добавьте `--cc=clang`; нужен GNU as.

```sh
make
root=$PWD
out=$(mktemp -d)
cd "$out"
"$root/wind" --target=x86_64-elf -o demo.o "$root/examples/freestanding/demo.wnd"
gcc -c -o start.o "$root/examples/freestanding/start.S"
ld -T "$root/examples/freestanding/layout.ld" --orphan-handling=error -o demo.elf start.o demo.o
./demo.elf
```

Вывод: `Wind Freestanding: 42`. Неявных вызовов рантайма в `demo.o`
нет: единственный импорт `platform_store` реализован в `start.S`.
Ассемблер вызывает Wind, Wind вызывает ассемблер. Оба вызова передают
по два аргумента на стеке, после шести регистровых.

`ld` запускается отдельно: Wind не принимает linker script и не создаёт
исполняемый ELF. В примере загрузчик Linux подготавливает `.data` и
нулевую `.bss`, а `_start` выравнивает стек и использует системные вызовы
`write` и `exit` напрямую. Это тест Linux ABI, не загрузочный образ
для работы без ОС. Проверить отсутствие динамического загрузчика и
библиотек можно через `readelf -l -d demo.elf`; таблицу импорта — через
`nm -u demo.o`.

## Объекты и пользовательский аллокатор

`oop.wnd` создаёт производный объект, вызывает метод через интерфейс и
освобождает объект через ту же ссылку. `oop-allocator.c` реализует две
функции ABI из [справочника](../../LANGUAGE.md#создание-и-освобождение-объектов-во-freestanding)
для одного блока памяти, предоставленного `oop-start.S`.

Из того же временного каталога:

```sh
"$root/wind" build --target=x86_64-elf -o oop.o "$root/examples/freestanding/oop.wnd"
gcc -c -o oop-start.o "$root/examples/freestanding/oop-start.S"
gcc -O2 -ffreestanding -fno-stack-protector -fno-pic -fno-pie \
    -fno-unwind-tables -fno-asynchronous-unwind-tables -mno-red-zone \
    -fno-reorder-functions -fno-reorder-blocks-and-partition \
    -c -o oop-allocator.o "$root/examples/freestanding/oop-allocator.c"
ld -T "$root/examples/freestanding/layout.ld" --orphan-handling=error \
    -o oop.elf oop-start.o oop.o oop-allocator.o
./oop.elf
```

Программа завершается с кодом `0`, если Wind вернул `42`. У `oop.o` два
импорта: `wind_fs_alloc` и `wind_fs_free`. У `oop.elf` нет неопределённых
символов и зависимостей от libc или GC.

## Memcheck

Добавьте `--memcheck` к команде сборки `oop.o`. На этапе линковки добавьте
один экземпляр рантайма и подключите `wind_fs_memcheck_v1.h` в коде приложения:

```sh
gcc -std=c11 -O2 -ffreestanding -fno-stack-protector -fno-pic -fno-pie \
    -fno-unwind-tables -fno-asynchronous-unwind-tables -mno-red-zone \
    -c "$root/runtime/wind_fs_memcheck.c" -o wind-fs-memcheck.o
nm -u wind-fs-memcheck.o
```

Приложение вызывает `wind_fs_mc_requirements_v1`, предоставляет область
с указанными размером и выравниванием, а затем вызывает `wind_fs_mc_init_v1`
перед первым вызовом `wind_oop_example`. После вызова Wind приложение может
выдать отчёт через `wind_fs_mc_report_v1(WIND_FS_MC_JSON, 0)`. Приёмник
байтов реализуется приложением: например, выводом в UART или копированием
в буфер. В слинкованном образе по-прежнему не нужны libc и GC.
См. [контракт ABI](../../runtime/README.md#freestanding-memcheck-abi-v1).
