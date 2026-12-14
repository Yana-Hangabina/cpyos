/* The page and the dictionaries must not drift apart.
 *
 * Every data-i18n* key in index.html has to exist in both languages, and the
 * two languages have to carry the same key set -- a missing English entry would
 * otherwise fall back to Chinese silently. i18n.js runs its apply() at load, so
 * the test stubs just enough DOM for that to be a no-op.
 */
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
import vm from 'node:vm';
import path from 'node:path';

const site = path.dirname(path.dirname(fileURLToPath(import.meta.url)));
const html = readFileSync(path.join(site, 'index.html'), 'utf8');
const source = readFileSync(path.join(site, 'i18n.js'), 'utf8');

function loadI18n(search = '') {
  const noop = () => {};
  const stub = {
    querySelectorAll: () => [],
    querySelector: () => null,
    getElementById: () => null,
    addEventListener: () => {},
    readyState: 'complete',
    documentElement: {},
  };
  const context = {
    document: stub,
    location: { search },
    navigator: { languages: ['en-US'], language: 'en-US' },
    localStorage: { getItem: () => null, setItem: noop, removeItem: noop },
    CustomEvent: class { constructor(type, init) { this.type = type; this.detail = init?.detail; } },
    Element: class {},
  };
  context.window = context;
  context.window.dispatchEvent = noop;
  vm.runInNewContext(source, context);
  return context.CPYOS_I18N;
}

const i18n = loadI18n();
const keys = new Set(
  [...html.matchAll(/data-i18n(?:-html|-aria|-title|-alt)?="([^"]+)"/g)].map((match) => match[1]),
);

test('index.html uses at least one key per section', () => {
  assert.ok(keys.size > 100, `only ${keys.size} keys found`);
});

test('every key in the page exists in both languages', () => {
  for (const lang of ['zh', 'en']) {
    const missing = [...keys].filter((key) => !(key in i18n.dict[lang]));
    assert.deepEqual(missing, [], `${lang} is missing page keys`);
  }
});

test('zh and en carry the same key set', () => {
  const zh = Object.keys(i18n.dict.zh).sort();
  const en = Object.keys(i18n.dict.en).sort();
  assert.deepEqual(en, zh);
});

test('no empty translations', () => {
  for (const lang of ['zh', 'en']) {
    const empty = Object.entries(i18n.dict[lang]).filter(([, value]) => !String(value).trim()).map(([key]) => key);
    assert.deepEqual(empty, [], `${lang} has empty values`);
  }
});

test('placeholders survive translation', () => {
  const placeholders = (text) => [...text.matchAll(/\{(\w+)\}/g)].map((match) => match[1]).sort();
  for (const key of Object.keys(i18n.dict.zh)) {
    assert.deepEqual(placeholders(i18n.dict.en[key]), placeholders(i18n.dict.zh[key]), key);
  }
});

test('t() substitutes through the page dictionary', () => {
  // navigator.languages is en-US, so the page starts in English.
  assert.equal(i18n.lang, 'en');
  assert.equal(i18n.t('flash.stage.download', 'fallback', { done: 3, total: 9 }), 'Downloading part 3/9');
  assert.equal(i18n.t('missing.key', 'fallback {x}', { x: 'y' }), 'fallback y');
});
