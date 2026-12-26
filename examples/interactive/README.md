# Интерактивные примеры

`terminal-animation.wnd` непрерывно обновляет кадр в терминале.
Сценарий читает последовательность возврата курсора из
`/tmp/wind_cursor_home`. Для запуска в ANSI-терминале:

```sh
printf '\033[H' > /tmp/wind_cursor_home
wind run examples/interactive/terminal-animation.wnd
```

Для завершения нажмите Ctrl+C. Автоматический прогон Hosted берёт
исполняемые примеры из `examples/hosted`.
