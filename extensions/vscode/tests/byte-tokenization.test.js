const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const tm = require('vscode-textmate');
const onig = require('vscode-oniguruma');

const ready = (async () => {
  await onig.loadWASM(fs.readFileSync(require.resolve('vscode-oniguruma/release/onig.wasm')));
  const registry = new tm.Registry({
    onigLib: Promise.resolve({
      createOnigScanner: patterns => new onig.OnigScanner(patterns),
      createOnigString: text => new onig.OnigString(text),
    }),
    loadGrammar: async () => tm.parseRawGrammar(
      fs.readFileSync(path.join(__dirname, '../syntaxes/manuscript.tmLanguage.json'), 'utf8'),
      'manuscript.tmLanguage.json'),
  });
  return registry.loadGrammar('source.manuscript');
})();

async function tokenize(lines) {
  const grammar = await ready;
  let state = tm.INITIAL;
  return lines.map(line => {
    const result = grammar.tokenizeLine(line, state);
    state = result.ruleStack;
    return result.tokens;
  });
}
const has = (tokens, scope) => tokens.some(token => token.scopes.includes(scope));

test('byte literals cover printable ASCII and all compiler-supported escapes', async () => {
  const literals = [];
  for (let code = 32; code < 127; code++) {
    if (code !== 39 && code !== 92) literals.push("b'" + String.fromCharCode(code) + "'");
  }
  for (const escape of ["'", '\\', 'n', 'r', 't', '0', 'x00', 'x7f', 'xFF']) {
    literals.push("b'" + '\\' + escape + "'");
  }
  for (const literal of literals) {
    const [tokens, next] = await tokenize(['value := ' + literal + ' + 1', 'return true']);
    assert.ok(has(tokens, 'constant.character.byte.manuscript'), literal);
    assert.ok(has(tokens, 'constant.numeric.manuscript'), literal);
    assert.ok(has(next, 'keyword.control.manuscript'), literal);
    assert.ok(!has(next, 'string.quoted.double.manuscript'), literal);
  }
});

test('invalid bytes and bare quotes recover at the next line', async () => {
  const invalid = ["b''", "b'ab'", "b'é'", "b'a", "b'xx" + '"', "b'" + '\\'];
  for (const escape of ['q', 'x0', 'u{41}']) invalid.push("b'" + '\\' + escape + "'");
  for (const value of [...invalid, "'", "name'"]) {
    const [tokens, next] = await tokenize([value, 'return true']);
    if (value.startsWith("b'")) assert.ok(has(tokens, 'invalid.illegal.byte.manuscript'), value);
    assert.ok(has(next, 'keyword.control.manuscript'), value);
    assert.ok(!next.some(token => token.scopes.some(scope => scope.startsWith('string.'))), value);
  }
});

test('comments and strings keep apostrophes while interpolation recognizes bytes', async () => {
  for (const line of ["// don't parse b'a' here", "/* don't parse b'a' here */",
    '"don\'t parse b\'a\' here"', 'r"don\'t parse b\'a\' here"']) {
    assert.ok(!has((await tokenize([line]))[0], 'constant.character.byte.manuscript'), line);
  }
  for (const literal of ["b'" + '"' + "'", "b'}'", "b'{'", "b'" + '\\' + "''"]) {
    const [tokens, next] = await tokenize(['print(f"byte {' + literal + '} done")', 'return true']);
    assert.ok(has(tokens, 'constant.character.byte.manuscript'), literal);
    assert.ok(has(tokens, 'meta.interpolation.manuscript'), literal);
    assert.ok(has(next, 'keyword.control.manuscript'), literal);
    assert.ok(!has(next, 'string.quoted.double.manuscript'), literal);
  }
  assert.ok(!has((await tokenize(["otherb'a'"]))[0], 'constant.character.byte.manuscript'));
});

test('bare apostrophes are neither auto-closed nor offered for surrounding strings', () => {
  const config = require('../language-configuration.json');
  for (const pairs of [config.autoClosingPairs, config.surroundingPairs]) {
    assert.ok(!pairs.some(pair => (Array.isArray(pair) ? pair[0] : pair.open) === "'"));
  }
});

test('in-progress bytes have the string token type used by quote auto-closing guards', async () => {
  const grammar = await ready;
  for (const line of ["b'", "b'a", "b'a'"]) {
    const encoded = grammar.tokenizeLine2(line, tm.INITIAL);
    // VS Code's encoded TextMate token type uses bits 8-9. String is 2.
    assert.equal((encoded.tokens[1] >>> 8) & 3, 2, line);
  }
});
