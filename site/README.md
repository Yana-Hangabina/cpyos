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

The page ships its own installer (`flash/page.js`) for both boards. It no longer
uses esp-web-tools: that library cannot identify CPYOS firmware (the device does
not answer Improv over serial), and with `new_install_prompt_erase: false` its
"nothing to recognise" path performs a full chip erase without asking.

Each device gets one install plan, generated from the release assets by
`scripts/install_plan.py` into `downloads/<version>/install-plan-<device>.json`.
After connecting, the page reads the live partition table, OTA selection, both
app descriptions and the six data-pack headers (read-only, bounded, MD5-checked),
then decides:

* same partition layout → write the app slots and only the data packs whose
  headers differ; settings and the book library stay;
* different layout, or an unreadable partition table → write bootloader,
  partition table, `boot_app0`, both app slots and every pack; settings stay
  unless the "清除设备设置" box is ticked;
* wrong chip, secure boot or encrypted flash → refuse and say why.

Every written range is verified with the device-side MD5 command, and the
partition table / OTA selection are read back afterwards. A chip erase is not
offered at all: it would destroy the 12 factory bytes in the data partition that
this project has never written.

`vendor/plus-flasher/` keeps the unmodified esptool-js 0.7.0 (the first release
with an ESP32-S31 chip class), the S31 RAM stub and the S31 transport.
`vendor/esp-web-tools/` is no longer used by the site and was removed; the
nightly standalone page still loads esp-web-tools from a CDN.

Browsers must support Web Serial and the page must be served over https (or
localhost for development). `main.js` owns the download links and release notes.
