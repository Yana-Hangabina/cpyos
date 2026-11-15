# Metalio E-INK4 Plus — acceptance checklist

Every item below is reproducible in this repository. **Sections 1–4 are green;
section 5 has been exercised on one unit and the per-feature evidence now lives
in [`plus-feature-matrix.md`](plus-feature-matrix.md).** The unchecked rows here
are kept as the original bring-up checklist; use the matrix for the current
state (verified / untested / blocked), because it is updated with every device
session.

## 1. Build gates (software)

| Check | Command | Evidence |
|---|---|---|
| Four variants build | `bash scripts/build_all.sh` | `[SUCCESS]`; images copied to the artifacts dir |
| App descriptor | `python3 - <<'PY'` (see engineering doc §0.4) | `project=cpyos_metalio_plus`, `version=0.0.0-untested`, size ≤ 0xE60000 |
| Reference target untouched | `pio run -e readpico` in `repos/cpyos-public` | `[SUCCESS]`, `esp_app_desc.project_name=crossmux` |
| Memory baseline | `idf.py --preview size` | DIRAM ≤ 60 %, ≥ 100 KB free; flash ≤ app slot |
| First-party warnings | `idf.py --preview build` | zero warnings from `ports/metalio_plus` sources (vendored libraries excluded) |

## 2. Host gates

| Check | Command |
|---|---|
| License + rc110 copy + vendored-attribution + inspiration checks (11) | `python3 scripts/tests/test_license_scope.py` |
| Packaging + flash planner + bundle/feature verifier + console doc tests | `python3 -m unittest test.test_package_metalio_plus test.test_flash_metalio_plus test.test_verify_bundle test.test_verify_features test.test_console_docs` |
| Feature presence in the built images | `python3 scripts/verify_port_features.py` (HTTP API, WebDAV, WebSocket, USB MSC, protected EPUB markers; reader/BSP must not carry shell-only services) |
| Vendor application inventory | `python3 scripts/inventory_vendor_app.py` (46 top-level vendor entries classified; an unclassified entry fails) |
| Native transfer/Calibre page wiring | `python3 -m unittest test.test_transfer_page` (activity in the activity layer, uses hooks, shell registers them, manager dispatches both entries) |
| Private JJWXC opt-in wiring | `python3 -m unittest test.test_port_jjwxc_wiring` (guarded `CPYOS_PLUS_JJWXC=1`, loud failure when `src/jjwxc` is missing, private tree gitignored) |
| Streaming upload / WebSocket / multipart / form / BMP / WebDAV helpers | `bash scripts/run_host_tests.sh` |
| rc110 file inventory | `python3 scripts/inventory_kiikoread.py --tree <rc110 checkout> --markdown ...` |

## 3. Bundle gates

| Check | Command | Evidence |
|---|---|---|
| Package | `python3 scripts/package_metalio_plus.py --artifacts ... --out ... --idf-version v6.1` | 4 images + i18n + emoji + legal + SBOM + SHA256SUMS + UNTESTED |
| Independent verify | `python3 scripts/verify_metalio_bundle.py --bundle ...` | `bundle OK`, 17 hashed members (4 images + 4 data packs) |
| Untested notice | unzip and read `UNTESTED-ON-HARDWARE.txt` | "UNTESTED ON HARDWARE", offsets, `bringup_serial` mention |

## 4. Flash gates (serial)

| Check | Command | Not yet |
|---|---|---|
| Dry run (stock layout) | `python3 scripts/flash_metalio_plus.py --layout vendor --slot both --dry-run --firmware <bringup.bin>` | prints `0x80000` and `0x580000`; no serial write |
| Refuse the full shell on stock | same with `<shell.bin>` | exits: 9.28 MB exceeds the stock 5 MiB slot |
| Refuse wrong image | point `--firmware` at a Read Pico image | exits with the project mismatch |
| Partition-table preflight | run against a unit | reads 0x8000; refuses a non-stock table |
| Full backup | `python3 scripts/flash_metalio_plus.py --layout vendor --backup /tmp/plus-16m.bin ...` | 16 MiB file + SHA-256 |
| Write + verify | `python3 scripts/flash_metalio_plus.py --layout vendor --slot both --firmware ...` | `verify_flash` passes for both slots |
| Destructive port layout | `--layout port --full-install --backup ...` | requires a backup; refuses initialised `otadata`; writes table+app+packs |

## 5. Device gates (unchecked until hardware)

The bring-up image shows the status screen and logs a 2 s heartbeat after USB
re-enumerates; record those lines and a photo for each row. `bringup_serial.py`
needs the shell image (command console) and a UART0 connection — it does not work
against the bring-up image over USB.

- [ ] VCOM measured and written deliberately (never assume the vendor value)
- [x] TPS65185 rails + PGOOD; `TPS PowerOn ok vcom=1200`, 48-frame pattern pushed (software log 2026-11-09; optical image still needs a photo)
- [ ] 1-bit panel: optical check of the `panel` GC16 pattern (bars/lines); software scan passes
- [ ] Window refresh: `window` is **degraded to a full-frame push** (area refresh off until validated); verify it completes without a panel lock
- [x] I2C scan: 0x19 IMU, 0x20 TCA, 0x38 touch, 0x51 RTC, 0x55 gauge, 0x68 TPS, 0x6B charger all ACK (2026-11-09)
- [ ] Touch corners/cover keys; tap zones page correctly (FT6336 fw v03 ACK confirmed, coordinates not)
- [ ] Volume keys + power key; haptic feel (bring-up now emits one 50 ms startup pulse)
- [ ] **Not enabled:** frontlight is a stub in this build; do not evaluate it until the
      vendor 10 % PWM duty clamp is implemented (`light 30 50` only changes settings)
- [x] Keep USB power connected; the 3.1 V BATFET cutoff and software power-off are not ported
- [x] SD mount at 40 MHz 4-bit (2026-11-09); `sdwrite`/list/download/upload/delete still to run
- [ ] Wi-Fi STA + SoftAP; `web` page, HTTP API, WebDAV, port-81 Calibre upload
- [ ] USB MSC (ANA_SW low, host sees the card, power-cycle restores)
- [ ] BLE HID scan/pair/forget; page-turn reports reach the reader
- [x] RTC clock seeded from PCF8563; battery 4368 mV / 100 % (2026-11-09); `rtcset` still to run
- [ ] Protected EPUB opens (PSA backend) and book keys survive a reboot
- [ ] Screenshot: `screenshot` over serial and `/api/screenshot.bmp`
- [ ] Sleep/standby behaviour is **not implemented**: confirm the documented
      limitation before shipping to users

## 6. Open items (not requirements met by a green build)

- Full CPYOS web UI: needs an Arduino `WebServer`/`AsyncWebServer` shim. The
  file API, WebDAV and Calibre upload are implemented without it.
- OTA: the single 14.375 MiB app slot cannot hold two images; updates are serial
  only until the layout is re-planned with hardware.
- I²S microphone/speaker via the external Bluetooth audio codec: vendor-specific,
  no CPYOS feature consumes it.
- Light/deep sleep: vendor S31 wake code relies on MPLL/PMU backports; do not
  guess it without a unit.

A release is only "supported" when sections 1–4 are green **and** section 5 is
fully checked on the target hardware; until then every artifact keeps the
`0.0.0-untested` label.
