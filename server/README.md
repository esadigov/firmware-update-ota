# frmw-ota example update server

Minimal Flask server for end-to-end OTA testing. Serves the manifest a device
polls and the firmware binary it points at, plus a tiny operator web UI at `/`
for uploading binaries and choosing the current target.

## Run

```bash
cd server
python3 -m venv .venv && source .venv/bin/activate
pip install -r requirements.txt
python3 app.py
```

- If `certs/server.crt` + `certs/server.key` exist → **HTTPS on `:8443`**.
- Otherwise → **plain HTTP on `:8080`** (the default — the cert pair is parked in
  `certs/disabled/`, so the server is meant to sit behind a tunnel that
  terminates TLS at the edge).

Open `http://localhost:8080/` to upload a `.bin`, set its version, and mark it
as the current target. The active target is persisted in `config.json`.

## Tunnel with cloudflared

A cellular device can't reach `localhost`. Expose the HTTP port with a Cloudflare
quick tunnel:

```bash
cloudflared tunnel --url http://localhost:8080
```

It prints an HTTPS URL like `https://random-words.trycloudflare.com`. Point the
device at it (menuconfig → `FRMW_OTA_MANIFEST_URL`):

```
https://random-words.trycloudflare.com/firmware/manifest
```

> Heads-up: the manifest's `url` field is built from the incoming request's
> scheme/host and the app does **not** read `X-Forwarded-Proto`. Behind the
> tunnel the request arrives at the local server over HTTP, so the download
> `url` comes back as `http://<tunnel-host>/firmware/…`. Confirm your device can
> follow that (Cloudflare 301-redirects `:80 → :443`), or run the server with a
> real cert so it emits `https://` directly.

## Certificates (device-side trust)

The device pins **one** root CA compiled into firmware at
`main/server_root_ca.pem`, and refuses any server whose chain doesn't match.

| How the server is reached | What to embed as `server_root_ca.pem` |
|---|---|
| cloudflared tunnel (`*.trycloudflare.com`) | Cloudflare's public root — **GTS Root R4** (`https://pki.goog/repo/certs/gtsr4.pem`) |
| Direct HTTPS, self-signed | The server's own `certs/server.crt` (see below) |
| VPS + Let's Encrypt | **ISRG Root X1** (`https://letsencrypt.org/certs/isrgrootx1.pem`) |

### Self-signed (direct HTTPS, no tunnel)

The operator generates the cert; the device trusts it by pinning the same file.

```bash
certs/generate.sh <hostname-or-ip> [more-sans...]   # e.g. updates.local 192.168.1.42
cp certs/server.crt ../main/server_root_ca.pem      # this is the CA the device trusts
```

`generate.sh` writes `server.crt` + `server.key` next to the script. With those
present, `python3 app.py` serves HTTPS on `:8443`. Set `FRMW_OTA_MANIFEST_URL`
to a hostname/IP listed in the cert's SANs, e.g.
`https://updates.local:8443/firmware/manifest`.

## API

### Device-facing

| Request | Response |
|---|---|
| `GET /firmware/manifest?device_id=X&current_version=Y` | `200` JSON manifest (below); `404` if no target is set or its binary is missing |
| `GET /firmware/<filename>` | `200`/`206` the `.bin` (`application/octet-stream`; HTTP Range / partial content supported, which the device's resume logic relies on) |

Manifest JSON:

```json
{
  "version": "0.2.0",
  "url": "http://<host>/firmware/frmw_ota-0.2.0.bin",
  "sha256": "<hex sha-256 of the binary>",
  "size": 1048576,
  "is_rollback": false,
  "original_version": "0.1.0"
}
```

`original_version` is present only when `is_rollback` is `true`. The device
verifies the download against `sha256` + `size` before installing.

### Operator (web UI, unauthenticated — dev only)

`GET /` (UI), `POST /admin/upload`, `POST /admin/set-target`, `POST /admin/delete`.

> Not production-grade: no auth on `/admin/*` or the manifest, no rate limiting,
> SHA-256 recomputed per poll, 20 MB upload cap. Treat it as a workbench.
