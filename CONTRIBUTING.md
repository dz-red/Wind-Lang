# Checking a change / Проверка изменений

Build the compiler with `make wind`. For package work, install the
[development dependencies](INSTALL.md#linux) and run `make wndpkg`.
Keep compiler checks offline. Put header generation in the manager’s
Linux helper and resource lifetime handling in the runtime.

Компилятор собирается через `make wind`. Для работы с пакетами установите
[зависимости](INSTALL.ru.md#linux) и выполните `make wndpkg`. Сохраняйте
автономность компилятора. Чтение заголовков выполняет помощник менеджера
на Linux, временем жизни ресурсов управляет рантайм.

Hosted regression tests / Регрессии Hosted

Run from the repository root with Bash, Python 3 and GCC or Clang.
The second command also requires the Boehm GC development files.
Для запуска из корня репозитория нужны Bash, Python 3 и GCC или Clang.
Для второй команды нужны также заголовки и библиотека Boehm GC.

```sh
python3 packaging/ci/hosted_frontend.py ./wind
bash packaging/ci/hosted-regressions.sh ./wind gcc
```

Linux x86-64 glibc, regular user / обычный пользователь:

WindFetch is optional. If included, all its source files must be present.
Если в исходники включён пример WindFetch, он должен быть полным.

```sh
python3 packaging/ci/ffi/manual.py ./wind ./wndpkg --clang-api
if test -d examples/WindFetch; then python3 packaging/ci/ffi/fetch.py ./wind ./wndpkg; fi
work=$(mktemp -d)
python3 packaging/ci/candidate-source.py --worktree "$work/source.tar.gz"
python3 packaging/ci/distribution.py "$work/source.tar.gz"
```
