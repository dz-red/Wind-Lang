const { code, result, diagnostic } = window.windCaptures;
const esc = s => s.replaceAll("&", "&amp;").replaceAll("<", "&lt;").replaceAll(">", "&gt;");
const hl = s => s.split(/("(?:[^"\\]|\\.)*"|\b(?:func|return|end|int|terminal\.paste)\b|\b\d+\b|->)/g)
  .map((piece, i) => i % 2
    ? `<span class="${piece.startsWith('"') ? 'literal' : /^\d/.test(piece) ? 'number' : 'token'}">${esc(piece)}</span>`
    : esc(piece)).join("");
const terminal = (label, content, kind = "") =>
  `<section class="terminal ${kind}"><div class="terminal-label"><span class="lamp"></span>${label}</div>${content}</section>`;
const rows = items => `<div class="ledger">${items.map(([left, right]) =>
  `<div class="row"><strong>${left}</strong><span>${right}</span></div>`).join("")}</div>`;
const marks = ["Wind", "Lexer", "Parser", "AST", "C Codegen", "GCC", "Исполняемый файл"];
const explanations = ["исходник .wnd", "разбивает текст на токены", "разбирает структуру кода",
  "дерево программы", "генерирует output_ast.c", "собирает C и рантайм", "./app в Linux"];
const diagram = `
  <svg class="graph" viewBox="0 0 834 335" role="img" aria-label="От корня достижимы А и Б. Объекты В и Г не достижимы от корня.">
    <defs>
      <marker id="arrow" markerWidth="10" markerHeight="10" refX="9" refY="5" orient="auto">
        <path d="M1 1l7 4-7 4" fill="none" stroke="#29decc" stroke-width="1.5"/>
      </marker>
      <marker id="ghost" markerWidth="10" markerHeight="10" refX="9" refY="5" orient="auto">
        <path d="M1 1l7 4-7 4" fill="none" stroke="#818992" stroke-width="1.5"/>
      </marker>
    </defs>
    <text x="36" y="45" class="graph-label">Достижимы от корня</text>
    <path d="M217 113H325" stroke="#29decc" stroke-width="2" marker-end="url(#arrow)"/>
    <path d="M468 113H579" stroke="#29decc" stroke-width="2" marker-end="url(#arrow)"/>
    <rect x="36" y="76" width="168" height="74" rx="12" class="node-root"/>
    <rect x="338" y="76" width="118" height="74" rx="12" class="node-live"/>
    <rect x="592" y="76" width="118" height="74" rx="12" class="node-live"/>
    <text class="node-text" text-anchor="middle" x="120" y="123">Корень</text>
    <text class="node-text" text-anchor="middle" x="397" y="123">А</text>
    <text class="node-text" text-anchor="middle" x="651" y="123">Б</text>
    <line x1="36" y1="178" x2="798" y2="178" stroke="#373e45"/>
    <text x="36" y="225" class="graph-label muted">Недостижимы</text>
    <path d="M468 271H579" stroke="#818992" stroke-width="2" stroke-dasharray="8 6" marker-end="url(#ghost)"/>
    <rect x="338" y="235" width="118" height="74" rx="12" class="node-dead"/>
    <rect x="592" y="235" width="118" height="74" rx="12" class="node-dead"/>
    <text class="node-text muted" text-anchor="middle" x="397" y="282">В</text>
    <text class="node-text muted" text-anchor="middle" x="651" y="282">Г</text>
  </svg>`;

const slides = [
  {
    id: "01-cover", kind: "cover", tag: "Знакомство с проектом",
    title: "Я создал<br>собственный язык<br>программирования",
    body: `<div class="cover-art"><img src="assets/wind.png" alt="Оригинальный логотип Wind"></div>
      <p class="lead">Wind — язык для первых шагов<br>в программировании.</p>`,
    foot: "Листай →",
  },
  {
    id: "02-about", kind: "about", tag: "Идея",
    title: `Что такое<br><em>Wind?</em>`,
    body: `<p class="lead">Я сделал Wind для тех, кто только начинает писать программы.</p>
      <div class="principles">
        <div><span>01</span><section><h2>Статические типы</h2><p>Типы проверяются до запуска.</p></section></div>
        <div><span>02</span><section><h2>Нативная сборка</h2><p>GCC собирает исполняемый файл.</p></section></div>
        <div><span>03</span><section><h2>Небольшие проекты</h2><p>От первой программы до своих утилит.</p></section></div>
      </div>`,
    foot: "Дальше: пример кода →",
  },
  {
    id: "03-syntax", kind: "syntax", tag: "Синтаксис",
    title: "Как выглядит<br>код на Wind",
    body: terminal("square.wnd",
      `<ol class="source">${code.split("\n").map(line => `<li><code>${hl(line)}</code></li>`).join("")}</ol>
       <div class="run"><code><span class="prompt">$</span> ./wind -s square.wnd</code><code>${esc(result)}</code></div>`)
      + `<p class="note"><code>int.n</code> — переменная <code>n</code> типа <code>int</code>.<br><code>\${…}</code> подставляет значение в строку.</p>`,
    foot: "Дальше: от исходника к программе →",
  },
  {
    id: "04-compiler", kind: "compiler", tag: "Компилятор",
    title: "От <em>.wnd</em><br>до программы",
    body: `<p class="lead">Компилятор Wind написан на C<br>и генерирует код на C.</p>
      <ol class="flow">${marks.map((label, i) => `<li><b>${label}</b><span>${explanations[i]}</span></li>`).join("")}</ol>`,
    foot: "Дальше: как работает память →",
  },
  {
    id: "05-wgc", kind: "wgc", tag: "Управление памятью",
    title: "<em>WGC</em><br>Сборщик мусора",
    body: `<p class="lead">Собственный сборщик Wind.<br>На Linux включён по умолчанию.</p>
      ${diagram}
      ${rows([["Mark", "Помечает объекты,<br>до которых дошёл от корней."],
               ["Sweep", "Освобождает память объектов<br>без метки."]])}`,
    foot: "Дальше: подсказки компилятора →",
  },
  {
    id: "06-diagnostics", kind: "diagnostics", tag: "Диагностика",
    title: "Ошибки,<br>которые учат",
    body: `<div class="modes"><div><code>compact</code><span>Кратко</span></div><div><code>normal</code><span>С контекстом</span></div>
      <div class="active"><code>learn</code><span>С объяснением</span></div></div>`
      + terminal("Вывод компилятора", `<code class="command"><span class="prompt">$</span> ./wind --check --diag=learn demo.wnd</code>
      <pre>${diagnostic.split("\n").map((line, n) => n === 0 || /^(EXPLANATION|SUGGESTIONS|DETAILS)$/.test(line)
        ? `<strong class="${n === 0 ? 'error' : ''}">${esc(line)}</strong>` : esc(line)).join("\n")}</pre>`, "diagnostic-log"),
    foot: "Дальше: возможности Wind →",
  },
  {
    id: "07-features", kind: "features", tag: "Возможности",
    title: "Что уже<br>можно сделать",
    body: rows([["Файлы", "Читать и записывать текст."], ["JSON", "Разбирать и кодировать данные."],
      ["HTTP", "Отправлять запросы и задавать маршруты сервера."],
      ["C FFI", "Вызывать функции C-библиотек."]])
      + `<aside class="status"><p class="eyebrow">В разработке</p><h2>Freestanding</h2>
      <p>Проверка кода и вывод C уже работают.<br>Сборки <code>.o</code> из Wind пока нет.</p></aside>`,
    foot: "Дальше: зачем я делаю Wind →",
  },
  {
    id: "08-goal", kind: "goal", tag: "Цель проекта",
    title: "Хочу, чтобы Wind<br><em>помогал учиться</em>",
    body: `<ul class="venues"><li>В школах</li><li>На занятиях с преподавателем</li><li>Самостоятельно</li></ul>
      <section class="repo">
        <p class="eyebrow">Открытый исходный код · MIT</p>
        <a href="https://github.com/dz-red/Wind-Lang">github.com/dz-red/Wind-Lang <span>↗</span></a>
        <p>Попробуй Wind и расскажи,<br>что оказалось непонятным.</p>
      </section>`,
    foot: "Спасибо, что долистал!",
  },
];

const params = new URLSearchParams(location.search);
const current = Math.min(slides.length, Math.max(1, Number.parseInt(params.get("slide"), 10) || 1)) - 1;
const slide = slides[current];
const tree = document.querySelector("#template").content.cloneNode(true);
tree.querySelector("article").classList.add(slide.kind);
tree.querySelector("article").dataset.id = slide.id;
tree.querySelector(".index").innerHTML = `<b>${String(current + 1).padStart(2, "0")}</b><span> / 08</span>`;
tree.querySelector("main > .eyebrow").textContent = slide.tag;
tree.querySelector("h1").innerHTML = slide.title;
tree.querySelector(".content").innerHTML = slide.body;
tree.querySelector(".footer-label").textContent = slide.foot;
tree.querySelector(".progress").innerHTML = slides.map((_, i) => `<i class="${i === current ? "here" : ""}"></i>`).join("");
document.body.append(tree);
document.title = `${slide.tag} — Wind`;
