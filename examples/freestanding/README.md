# Wind Freestanding без libc

Из корня репозитория на Linux x86-64 с GCC и GNU binutils:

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
