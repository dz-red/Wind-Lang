window.windCaptures = {
  "code": "func square(int.n) -> int\n    return n * n\nend\n\nint.n = 7\nterminal.paste -> \"${square(n)}\"",
  "result": "49",
  "diagnostic": "error[W1002]: expected `->` after `terminal.paste`\n  --> demo.wnd:1:16\n  │\n1 │ terminal.paste \"Hi\"\n  │                ^\n\nEXPLANATION\n  `terminal.paste` requires `->` before the expression to display.\n\nSUGGESTIONS\n  Write `terminal.paste -> expression`, for example:\n    terminal.paste -> \"Hello\"\n\nDETAILS\n  wind --explain W1002\n\n[wind] compilation failed: 1 error"
};
