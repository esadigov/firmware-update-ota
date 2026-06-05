"""
frmw-ota example update server.

Serves a manifest the device polls and the firmware binaries it points
at, plus a small operator web UI at "/" for uploading binaries and
choosing which one is the current target — no manual file copying or
config.json editing needed.

Endpoints:
  GET  /                                          operator UI (HTML)
  GET  /firmware/manifest?device_id=…             device-facing JSON manifest
  GET  /firmware/<filename>                       firmware binary download
  POST /admin/upload                              upload a .bin (multipart)
  POST /admin/set-target                          point manifest at an existing binary
  POST /admin/delete                              remove a staged binary

If certs/server.crt + certs/server.key exist, runs HTTPS on :8443.
Otherwise runs plain HTTP on :8080 — intended to live behind a tunnel
(Cloudflare / ngrok) that terminates TLS at the edge.
"""
import hashlib
import json
import logging
import re
from datetime import datetime
from pathlib import Path

from flask import (
    Flask, abort, jsonify, redirect, render_template_string,
    request, send_from_directory,
)
from werkzeug.utils import secure_filename

ROOT = Path(__file__).resolve().parent
FIRMWARE_DIR = ROOT / "firmware"
CONFIG_FILE = ROOT / "config.json"
CERT_FILE = ROOT / "certs" / "server.crt"
KEY_FILE = ROOT / "certs" / "server.key"

MAX_UPLOAD_MB = 20

app = Flask(__name__)
app.config["MAX_CONTENT_LENGTH"] = MAX_UPLOAD_MB * 1024 * 1024
logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(message)s")
log = logging.getLogger("frmw-ota-update-server")


# ----------------------------------------------------------------------
# helpers
# ----------------------------------------------------------------------

def load_config() -> dict:
    if not CONFIG_FILE.exists():
        return {"current_target": {}}
    with CONFIG_FILE.open() as f:
        return json.load(f)


def save_config(cfg: dict) -> None:
    with CONFIG_FILE.open("w") as f:
        json.dump(cfg, f, indent=2)
        f.write("\n")


def sha256_of(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


_VERSION_RE = re.compile(r"^frmw_ota-(.+)\.bin$")


def parse_version_from_name(name: str) -> str:
    m = _VERSION_RE.match(name)
    return m.group(1) if m else ""


def list_firmware():
    files = []
    for p in sorted(FIRMWARE_DIR.glob("*.bin")):
        stat = p.stat()
        files.append({
            "name": p.name,
            "size_kb": stat.st_size // 1024,
            "modified": datetime.fromtimestamp(stat.st_mtime).strftime("%Y-%m-%d %H:%M"),
            "suggested_version": parse_version_from_name(p.name),
        })
    return files


def _validate_simple_name(name: str) -> None:
    """Reject anything that could escape FIRMWARE_DIR."""
    if not name or "/" in name or ".." in name or "\\" in name:
        abort(400, f"invalid filename: {name!r}")


def _build_target(version: str, binary: str, is_rollback: bool, original_version: str) -> dict:
    t = {"version": version, "binary": binary, "is_rollback": is_rollback}
    if is_rollback and original_version:
        t["original_version"] = original_version
    return t


# ----------------------------------------------------------------------
# device-facing API
# ----------------------------------------------------------------------

@app.route("/firmware/manifest")
def manifest():
    device_id = request.args.get("device_id", "?")
    current_version = request.args.get("current_version", "?")
    log.info("manifest poll: device_id=%s current=%s", device_id, current_version)

    try:
        cfg = load_config()
    except json.JSONDecodeError as e:
        log.error("config.json invalid: %s", e)
        abort(500, "server config invalid")

    target = cfg.get("current_target") or {}
    if not target.get("binary"):
        abort(404, "no current_target configured")

    binary = FIRMWARE_DIR / target["binary"]
    if not binary.exists():
        log.error("binary not found: %s", binary)
        abort(404, f"binary missing: {target['binary']}")

    base = f"{request.scheme}://{request.host}"
    body = {
        "version": target["version"],
        "url": f"{base}/firmware/{target['binary']}",
        "sha256": sha256_of(binary),
        "size": binary.stat().st_size,
        "is_rollback": bool(target.get("is_rollback", False)),
    }
    if target.get("original_version"):
        body["original_version"] = target["original_version"]

    log.info("→ serving manifest version=%s size=%d rollback=%s",
             body["version"], body["size"], body["is_rollback"])
    return jsonify(body)


@app.route("/firmware/<path:filename>")
def serve_firmware(filename: str):
    log.info("firmware fetch: %s", filename)
    return send_from_directory(FIRMWARE_DIR, filename,
                               as_attachment=True,
                               mimetype="application/octet-stream")


# ----------------------------------------------------------------------
# operator web UI
# ----------------------------------------------------------------------

UI_HTML = """\
<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<title>frmw-ota update server</title>
<style>
  body { font-family: -apple-system, system-ui, sans-serif; max-width: 880px;
         margin: 2em auto; padding: 0 1em; color: #222; }
  h1 { margin-bottom: 0.2em; }
  h2 { margin-top: 1.6em; border-bottom: 1px solid #eee; padding-bottom: 0.3em; }
  section { margin: 1em 0; padding: 1em 1.2em; background: #f7f7f9;
            border-radius: 6px; border: 1px solid #e5e5ea; }
  code { background: #eef; padding: 0.1em 0.3em; border-radius: 3px;
         font-size: 0.9em; }
  table { width: 100%; border-collapse: collapse; margin-top: 0.6em; }
  th, td { text-align: left; padding: 0.4em 0.5em;
           border-bottom: 1px solid #e0e0e0; vertical-align: middle; }
  th { background: #efeff3; }
  tr.current { background: #d6f5dc; }
  form.inline { display: inline; margin: 0; }
  input[type=text], input[type=file] { padding: 0.3em 0.4em;
       margin: 0.2em 0.4em 0.2em 0; border: 1px solid #ccc; border-radius: 3px;
       font-family: inherit; font-size: inherit; }
  button { padding: 0.35em 0.8em; background: #2563eb; color: white;
           border: 0; border-radius: 3px; cursor: pointer; font-size: 0.9em; }
  button.danger { background: #dc2626; }
  button:hover { filter: brightness(0.92); }
  .field { display: block; margin: 0.4em 0; }
  .field label { display: inline-block; min-width: 11em; }
  .small { font-size: 0.85em; color: #666; }
  .target-line { font-size: 1.05em; }
  .empty { font-style: italic; color: #888; }
</style>
</head>
<body>

<h1>frmw-ota update server</h1>
<p class="small">Devices poll <code>/firmware/manifest</code> and receive whichever target is set below.</p>

<section>
  <h2>Current target</h2>
  {% if current.binary %}
    <p class="target-line">
      version <code>{{ current.version }}</code>,
      binary <code>{{ current.binary }}</code>,
      rollback <code>{{ current.is_rollback }}</code>
      {% if current.original_version %}, original <code>{{ current.original_version }}</code>{% endif %}
    </p>
  {% else %}
    <p class="empty">No target set yet. Upload a binary or pick one below.</p>
  {% endif %}
</section>

<section>
  <h2>Upload firmware</h2>
  <form action="/admin/upload" method="post" enctype="multipart/form-data">
    <div class="field">
      <label for="firmware">Binary (.bin):</label>
      <input id="firmware" type="file" name="firmware" accept=".bin" required>
    </div>
    <div class="field">
      <label for="version">Version:</label>
      <input id="version" type="text" name="version" placeholder="1.2.0" required>
      <span class="small">stored as <code>frmw_ota-&lt;version&gt;.bin</code></span>
    </div>
    <div class="field">
      <label for="is_rollback">Mark as rollback:</label>
      <input id="is_rollback" type="checkbox" name="is_rollback">
    </div>
    <div class="field">
      <label for="original_version">Original version (if rollback):</label>
      <input id="original_version" type="text" name="original_version" placeholder="1.0.0">
    </div>
    <div class="field">
      <label for="set_as_target">Set as current target after upload:</label>
      <input id="set_as_target" type="checkbox" name="set_as_target" checked>
    </div>
    <button type="submit">Upload</button>
  </form>
</section>

<section>
  <h2>Staged firmware</h2>
  {% if files %}
  <table>
    <thead>
      <tr><th>File</th><th>Size</th><th>Modified</th><th>Actions</th></tr>
    </thead>
    <tbody>
      {% for f in files %}
      <tr {% if f.name == current.binary %}class="current"{% endif %}>
        <td><code>{{ f.name }}</code></td>
        <td>{{ f.size_kb }} KB</td>
        <td class="small">{{ f.modified }}</td>
        <td>
          <form class="inline" action="/admin/set-target" method="post">
            <input type="hidden" name="binary" value="{{ f.name }}">
            <input type="text" name="version" value="{{ f.suggested_version }}" required size="8">
            <label class="small"><input type="checkbox" name="is_rollback"> rollback</label>
            <button type="submit">Set as target</button>
          </form>
          <form class="inline" action="/admin/delete" method="post"
                onsubmit="return confirm('Delete {{ f.name }}?');">
            <input type="hidden" name="binary" value="{{ f.name }}">
            <button class="danger" type="submit">Delete</button>
          </form>
        </td>
      </tr>
      {% endfor %}
    </tbody>
  </table>
  {% else %}
  <p class="empty">No firmware staged yet. Use the upload form above.</p>
  {% endif %}
</section>

<section>
  <h2>API (for the device)</h2>
  <ul class="small">
    <li><code>GET /firmware/manifest?device_id=X&current_version=Y</code></li>
    <li><code>GET /firmware/&lt;filename&gt;</code></li>
  </ul>
</section>

</body>
</html>
"""


@app.route("/")
def admin_ui():
    return render_template_string(
        UI_HTML,
        current=load_config().get("current_target") or {},
        files=list_firmware(),
    )


@app.route("/admin/upload", methods=["POST"])
def admin_upload():
    file = request.files.get("firmware")
    if file is None or not file.filename:
        abort(400, "no firmware file")
    if not file.filename.lower().endswith(".bin"):
        abort(400, "must be a .bin file")

    version = request.form.get("version", "").strip()
    if not version:
        abort(400, "version is required")

    # secure_filename strips path traversal; we then enforce our naming pattern.
    safe_version = secure_filename(version)
    if not safe_version:
        abort(400, "version produced empty filename")
    target_name = f"frmw_ota-{safe_version}.bin"
    _validate_simple_name(target_name)

    dest = FIRMWARE_DIR / target_name
    file.save(dest)
    log.info("uploaded %s (%d bytes)", target_name, dest.stat().st_size)

    if request.form.get("set_as_target") == "on":
        cfg = {"current_target": _build_target(
            version=version,
            binary=target_name,
            is_rollback=request.form.get("is_rollback") == "on",
            original_version=request.form.get("original_version", "").strip(),
        )}
        save_config(cfg)
        log.info("current_target -> %s (%s)", version, target_name)

    return redirect("/")


@app.route("/admin/set-target", methods=["POST"])
def admin_set_target():
    binary = request.form.get("binary", "").strip()
    version = request.form.get("version", "").strip()
    _validate_simple_name(binary)
    if not version:
        abort(400, "version required")
    if not (FIRMWARE_DIR / binary).exists():
        abort(404, f"binary not found: {binary}")

    cfg = {"current_target": _build_target(
        version=version,
        binary=binary,
        is_rollback=request.form.get("is_rollback") == "on",
        original_version=request.form.get("original_version", "").strip(),
    )}
    save_config(cfg)
    log.info("current_target -> %s (%s)", version, binary)
    return redirect("/")


@app.route("/admin/delete", methods=["POST"])
def admin_delete():
    binary = request.form.get("binary", "").strip()
    _validate_simple_name(binary)
    path = FIRMWARE_DIR / binary
    if path.exists():
        path.unlink()
        log.info("deleted %s", binary)
    return redirect("/")


# ----------------------------------------------------------------------

if __name__ == "__main__":
    if CERT_FILE.exists() and KEY_FILE.exists():
        log.info("starting HTTPS server on :8443")
        app.run(host="0.0.0.0", port=8443,
                ssl_context=(str(CERT_FILE), str(KEY_FILE)))
    else:
        log.info("no TLS cert/key — starting plain HTTP on :8080 "
                 "(use a tunnel for HTTPS)")
        app.run(host="0.0.0.0", port=8080)
