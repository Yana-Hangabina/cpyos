# Plus developer resources (CloudZao)

Status: implemented and build-verified on the Plus shell image (2026-11-17).
Device testing with the real developer account and a mini-program push is still
required.

## Credential

The CloudZao developer resource key is **not** the community OTA key:

| Credential | Header | Purpose |
|---|---|---|
| Developer resource key | `X-Resource-Key` | Device binding code, book/badge/font list, download acknowledgement |
| Community OTA key | `X-OTA-Key` | Firmware OTA check/install (separate, currently disabled) |

The resource key is kept outside Git:

`ports/metalio_plus/components/cpyos_app/plus_resource_key.local`

- Ignored by the root `.gitignore` (`*.local*`).
- Mode `0600`.
- Injected by `components/cpyos_app/CMakeLists.txt` as `PLUS_RESOURCE_KEY`.
- Never printed by the firmware. Logs contain only the key **source** and
  length (`RES ... key ... chars`), never the value.
- Building with the key embeds it in the firmware image. Treat any image built
  with `plus_resource_key.local` as a credential-bearing artifact; rotate the
  key if it leaves your control.
- For rotation without a rebuild, a valid `mpr_...` key can also be placed at
  `/.crosspoint/resource_key` on the card. The SD key is used only when the
  compiled key is absent or malformed.

Do not commit the local file, paste the key into a report/log, or put it in a
download URL. The CloudZao service key and OTA key have independent lifecycles.

## Protocol used

Base: `https://admin.metalio.world/xiaozhi`

| Operation | Request |
|---|---|
| Binding / activation code | `POST /api/firmware-resources/ota` with `X-Resource-Key`, `Device-Id`, JSON `application.version` |
| Pending resources | `POST /api/firmware-resources/push-resources/next` with `X-Resource-Key`, `Device-Id` |
| Download acknowledgement | `DELETE /api/firmware-resources/push-resources` with JSON `{"taskId":"..."}` |

The list and ack responses use `code == 0` for business success even when HTTP is
200. The binding endpoint uses upstream raw JSON and places the code at
`activation.code` (six digits, string). A missing `activation.code` means the
device may already be bound; it does not by itself prove that resource queries
will succeed.

Files are downloaded from the **signed URL returned in the list**, without
`X-Resource-Key` or `Device-Id`. The firmware downloads to a temporary file,
checks the advertised size and SHA-256, atomically replaces the destination, and
only then sends the acknowledgement. An acknowledgement failure leaves the file
in place and marks the row as not acknowledged; tapping it again reuses the
verified file and retries only the ack.

## Destinations and formats

| Resource | Destination | Supported by CPYOS |
|---|---|---|
| `BOOK` | `/books/<name>` | `.epub`, `.txt`, `.fb2`, `.cbz`, `.xtc`, `.md` |
| `BADGE` | `/badges/<name>` | Downloaded and retained; CPYOS has no WorkBuddy badge surface. Sleep-screen wallpapers use `/.sleep/*.bmp`, so a badge is **not** applied automatically |
| `FONT` | `/.fonts/<family>/<file>` or `/fonts/<family>/<file>` | `.ttf`, `.otf`, `.cpfont` |

Unsupported formats (notably vendor `.ebook` books and `.ef` fonts) are shown as
unsupported and are **not** acknowledged; the task stays on the server so it can
be handled after the device gains support. The list is not paged by the service;
the client caps the retained list at 48 entries and the response body at 32 KiB.

## UI and test path

- Settings → System → **Device resources** (Plus shell builds only).
- Row 1 is the binding status row. **Bind device** calls the binding endpoint.
  The guide card shows a QR for the first URL in `activation.message` (the
  documented binding entry) and the six-digit code as the fallback. The provider
  does not expose a separate mini-program QR asset, so the QR is not claimed to
  be the vendor app's own code.
- After the guide appears, the page probes `/push-resources/next` every four
  seconds for up to two minutes (plus the **Check binding** button). Only a
  successful resource response marks the device **Bound**; a provider
  `code=500` "not bound" response keeps the guide open and shows **Not bound**.
  This distinguishes a real backend binding from a mere code display.
- Row 2 **Fetch resources** refreshes the pending list. Each resource row shows
  type and file size; tapping downloads/verifies/acks it.
- Bench: `resources` in the Plus serial console opens the same page.
- Network: the page silently joins the last saved Wi-Fi network. If none is
  saved, it reports that Wi-Fi is required instead of starting a second
  selection UI. The radio is released when the job finishes.

The worker runs on a 24 KiB PSRAM stack with `background_work::Guard`; no
internal-flash write occurs in this feature. It does not download automatically
and does not poll. Cancellation is checked during the download and between
network attempts.

## Logs to collect

The `RES` prefix is safe to share (it never contains the key or signed URL):

```
RES page: key=1 source=build device=... version=...
RES binding check: http=200 body=...
RES binding code received (6 chars)
RES resource list: http=200 body=... B
RES resource list parsed: N item(s)
RES saved taskId=book-... -> /books/... (... B)
RES acknowledged taskId=book-...
RES saved but acknowledgement failed: ...
```

If the list returns `code=401`, the key is invalid/rotated; do not retry in a
loop. If it reports an unbound device, generate a new binding code and complete
the platform binding first.

## OTA key status

The Plus port already implements the community OTA request with `X-OTA-Key`
(`plus_ota.cpp`), including the card fallback `/.crosspoint/ota_key`. It is
**not enabled** because the community OTA key is not available and there is no
Plus release manifest. Adding a resource key does not turn OTA on, and the OTA
key cannot substitute for `X-Resource-Key`.
