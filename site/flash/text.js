/* Localised strings for the flasher modules.
 *
 * The dictionaries live in site/i18n.js. This accessor keeps the modules
 * importable in node tests (where no page is loaded): without the dictionary it
 * returns the Chinese fallback each call site passes, which is what the
 * existing assertions look for.
 */
export function t(key, fallback, vars) {
  const i18n = globalThis.CPYOS_I18N;
  if (!i18n || typeof i18n.t !== 'function') {
    if (!vars) return fallback;
    let text = fallback;
    for (const name of Object.keys(vars)) text = text.split(`{${name}}`).join(String(vars[name]));
    return text;
  }
  return i18n.t(key, fallback, vars);
}
