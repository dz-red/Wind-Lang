const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const oniguruma = require('vscode-oniguruma');
const textmate = require('vscode-textmate');

async function run() {
    const wasm = fs.readFileSync(require.resolve('vscode-oniguruma/release/onig.wasm'));
    await oniguruma.loadWASM(wasm);
    const file = path.join(__dirname, '../syntaxes/wind.tmLanguage.json');
    const registry = new textmate.Registry({
        onigLib: Promise.resolve(oniguruma),
        loadGrammar: async name => name === 'source.wnd'
            ? textmate.parseRawGrammar(fs.readFileSync(file, 'utf8'), file)
            : null
    });
    const grammar = await registry.loadGrammar('source.wnd');
    assert.ok(grammar);

    function tokens(lines) {
        let stack = textmate.INITIAL;
        return lines.map(line => {
            const result = grammar.tokenizeLine(line, stack);
            stack = result.ruleStack;
            return result.tokens;
        });
    }

    function expect(line, list, word, scope, present = true) {
        const start = line.indexOf(word);
        assert.notEqual(start, -1, word);
        for (let i = start; i < start + word.length; i++) {
            const token = list.find(entry => entry.startIndex <= i && i < entry.endIndex);
            assert.ok(token, `Нет токена для ${word} в ${line}`);
            assert.equal(token.scopes.includes(scope), present, `${word}: ${line} (${token.scopes})`);
        }
    }

    const type = 'storage.type.wnd';
    const linkage = 'storage.modifier.linkage.wnd';
    const targetMode = 'constant.language.target.wnd';
    const lines = [
        'target freestanding // Linux',
        'extern func board(',
        '    ptr[u32].out,',
        '    u8.seed',
        ') -> i32',
        'export fn slot() -> ptr[u8]',
        '    var result = "Привет ${u32.value}"',
        'end',
        'target hosted',
        'global u8.bytes[16]',
        'terminal.paste -> i32',
        'func u32(int.x) -> int',
        'var target = export(1)',
        'var result = ptr[u8]',
        'u8.add(3)',
        '// target freestanding',
        'str.s = "extern func hello()"',
    ];
    const all = tokens(lines);
    const check = (row, word, scope, present) => expect(lines[row], all[row], word, scope, present);

    check(0, 'target', 'keyword.control.directive.wnd');
    check(0, 'freestanding', targetMode);
    check(1, 'extern', linkage);
    check(1, 'board', 'entity.name.function.wnd');
    check(2, 'ptr', type);
    check(2, 'u32', type);
    check(3, 'u8', type);
    check(4, 'i32', type);
    check(5, 'export', linkage);
    check(5, 'slot', 'entity.name.function.wnd');
    check(5, 'ptr', type);
    check(5, 'u8', type);
    check(6, 'u32', type);
    check(8, 'hosted', targetMode);
    check(9, 'u8', type);
    check(10, 'i32', type, false);
    check(11, 'u32', 'entity.name.function.wnd');
    check(12, 'target', 'keyword.control.directive.wnd', false);
    check(12, 'export', linkage, false);
    check(13, 'ptr', type, false);
    check(13, 'u8', type, false);
    check(14, 'u8', type, false);
    check(15, 'freestanding', targetMode, false);
    check(16, 'extern', linkage, false);
    console.log('Wind VS Code highlighting: OK');
}

run().catch(error => {
    console.error(error);
    process.exitCode = 1;
});
