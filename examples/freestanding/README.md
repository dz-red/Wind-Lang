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
