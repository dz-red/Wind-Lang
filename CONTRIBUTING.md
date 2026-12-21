# Checking a change / Проверка изменений

Build the compiler with `make wind`. For package work, install the
[development dependencies](INSTALL.md#linux) and run `make wndpkg`.
Keep compiler checks offline. Put header generation in the manager’s
Linux helper and resource lifetime handling in the runtime.

Компилятор собирается через `make wind`. Для работы с пакетами установите
[зависимости](INSTALL.ru.md#linux) и выполните `make wndpkg`. Сохраняйте
автономность компилятора. Чтение заголовков выполняет помощник менеджера
на Linux, временем жизни ресурсов управляет рантайм.

Linux x86-64 glibc, regular user / обычный пользователь:

```sh
python3 packaging/ci/ffi/manual.py ./wind ./wndpkg --clang-api
python3 packaging/ci/ffi/fetch.py ./wind ./wndpkg
work=$(mktemp -d)
python3 packaging/ci/candidate-source.py --worktree "$work/source.tar.gz"
python3 packaging/ci/distribution.py "$work/source.tar.gz"
```
