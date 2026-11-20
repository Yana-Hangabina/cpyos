# CPYOS project site

Static GitHub Pages site for 脆皮鸭 CPYOS. It has no build step: `index.html`,
`styles.css` and `main.js` are served as-is. The release workflow adds
`latest.json`, `ota/readpico.json` and `downloads/<version>/` from the release
bundle before uploading `_site/`.

The interface section uses downscaled device captures. The site ships no
private data: the Wi-Fi list uses synthetic SSIDs, the web page is the offline
fixture, and the screens were chosen so no book titles or account information
appear.

## Preview

```bash
python3 -m http.server 8765
# open http://localhost:8765/
```

Without a `latest.json`, the page falls back to version 0.1.0 and points the
download links at the Releases page. To preview with a release, run:

```bash
python3 scripts/build_cpyos_release.py --version 0.1.0
python3 scripts/build_cpyos_site.py --release-dir dist/cpyos/0.1.0 --output _site
python3 -m http.server 8765 --directory _site
```

## Theme

Light is the default; `prefers-color-scheme: dark` switches automatically. The
button in the header cycles auto → light → dark and stores the choice in
`localStorage` (`cpyos-theme`). The `data-theme` attribute is applied before the
first paint by the inline script in `<head>`.

## Flashing

The install and upgrade buttons are `esp-web-install-button` elements from
esp-web-tools 10.4.0, vendored under `vendor/esp-web-tools/` so the flasher
does not depend on `unpkg.com` (unreachable on some networks). Their manifests
are set from `latest.json` at runtime. Browsers must support Web Serial and the
page must be served over https (or localhost for development).

If the vendored module cannot load, `main.js` reveals `#install-loader` and the
slot text stays hidden, so users see a download fallback rather than an
"unsupported browser" message caused by a missing script.

esp-web-tools 10.4.0 calls `navigator.serial.requestPort()` without filters.
For the duration of one connection attempt, `main.js` wraps that call with:

```js
[{ usbVendorId: 0x303a, usbProductId: 0x1001 }]
```

That is the Read Pico's native USB-Serial/JTAG device, so the browser chooser no
longer lists unrelated serial adapters.

## Flasher language and stages

esp-web-tools renders its install dialog in open shadow roots with English
copy. `flasher-ui.js` (loaded before the vendored module) translates both that
dialog and the separate "No port selected" dialog at runtime when the browser
language is Chinese (`?lang=zh|en` overrides the detection) and leaves them
English otherwise. It also adds a four-step tracker under the progress circle —
connect, prepare/erase, write, done — plus a one-line hint ("keep the page open
and do not unplug USB"), because the vendor dialog otherwise offers nothing but
a moving bar.

The script is shared with `scripts/build_web_flasher.py`, which inlines it into
the standalone nightly flashing page. Keep it dependency-free and avoid
touching vendored files: the dialog is matched by its rendered text, so a
future esp-web-tools upgrade only needs the string table refreshed. Host checks
for the string table and stage classifier: `node scripts/tests/flasher-ui.test.mjs`.
