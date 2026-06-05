import argparse
import os
import struct
import sys
import urllib.error
import urllib.request
import uuid
from pathlib import Path

# esp_app_desc_t sits right after the image header (24 B) + first segment
# header (8 B), i.e. at file offset 0x20. Layout (little-endian):
#   0x00 magic_word      u32   == 0xABCD5432
#   0x04 secure_version  u32
#   0x08 reserv1[2]      u32 x2
#   0x10 version         char[32]
#   0x30 project_name    char[32]
APP_DESC_OFFSET = 0x20
APP_DESC_MAGIC = 0xABCD5432
IMAGE_MAGIC = 0xE9


def die(msg: str) -> "NoReturn":  # type: ignore[name-defined]
    print(f"error: {msg}", file=sys.stderr)
    sys.exit(1)


def read_app_desc(path: Path):
    """Return (version, secure_version, project_name) from an ESP app image."""
    with path.open("rb") as f:
        head = f.read(0x90)
    if len(head) < 0x90:
        die(f"{path} is too small to be an ESP app image ({len(head)} bytes)")
    if head[0] != IMAGE_MAGIC:
        die(f"{path} is not an ESP app image "
            f"(first byte 0x{head[0]:02x}, expected 0x{IMAGE_MAGIC:02x}). "
            "Did you point at the bootloader or partition table by mistake?")
    magic = struct.unpack_from("<I", head, APP_DESC_OFFSET)[0]
    if magic != APP_DESC_MAGIC:
        die(f"no esp_app_desc_t found in {path} "
            f"(magic 0x{magic:08x}, expected 0x{APP_DESC_MAGIC:08x})")

    secure_version = struct.unpack_from("<I", head, APP_DESC_OFFSET + 4)[0]
    version = (head[APP_DESC_OFFSET + 0x10: APP_DESC_OFFSET + 0x30]
               .split(b"\x00", 1)[0].decode("utf-8", "replace"))
    project = (head[APP_DESC_OFFSET + 0x30: APP_DESC_OFFSET + 0x50]
               .split(b"\x00", 1)[0].decode("utf-8", "replace"))
    if not version:
        die("binary has an empty version string (set PROJECT_VER before building)")
    return version, secure_version, project


def post_multipart(url: str, fields: dict, file_field: str,
                   file_name: str, file_bytes: bytes):
    """Minimal multipart/form-data POST using only the stdlib."""
    boundary = uuid.uuid4().hex
    crlf = b"\r\n"
    body = bytearray()
    for name, value in fields.items():
        body += b"--" + boundary.encode() + crlf
        body += f'Content-Disposition: form-data; name="{name}"'.encode() + crlf + crlf
        body += str(value).encode() + crlf
    body += b"--" + boundary.encode() + crlf
    body += (f'Content-Disposition: form-data; name="{file_field}"; '
             f'filename="{file_name}"').encode() + crlf
    body += b"Content-Type: application/octet-stream" + crlf + crlf
    body += file_bytes + crlf
    body += b"--" + boundary.encode() + b"--" + crlf

    req = urllib.request.Request(url, data=bytes(body), method="POST")
    req.add_header("Content-Type", f"multipart/form-data; boundary={boundary}")
    with urllib.request.urlopen(req, timeout=60) as resp:
        return resp.status, resp.read()


def fetch_manifest(server: str) -> str:
    url = (f"{server}/firmware/manifest"
           f"?device_id=publish.py&current_version=0.0.0")
    try:
        with urllib.request.urlopen(url, timeout=15) as resp:
            return resp.read().decode("utf-8", "replace")
    except urllib.error.HTTPError as e:
        return f"(manifest check failed: HTTP {e.code} {e.reason})"
    except urllib.error.URLError as e:
        return f"(manifest check failed: {e.reason})"


def main() -> None:
    repo_root = Path(__file__).resolve().parent.parent
    default_bin = repo_root / "build" / "frmw_ota.bin"
    default_server = os.environ.get("FRMW_OTA_SERVER", "http://localhost:8080")

    ap = argparse.ArgumentParser(
        description="Publish a firmware .bin to the frmw-ota update server "
                    "in one step (version auto-read from the binary).")
    ap.add_argument("binary", nargs="?", default=str(default_bin),
                    help=f"path to the app .bin (default: {default_bin})")
    ap.add_argument("--server", default=default_server,
                    help=f"server base URL (default: {default_server})")
    ap.add_argument("--version",
                    help="override the version string (default: read from binary)")
    ap.add_argument("--no-target", action="store_true",
                    help="upload but do NOT set as current target")
    ap.add_argument("--rollback", action="store_true",
                    help="mark this publish as a rollback (is_rollback=true)")
    ap.add_argument("--original-version",
                    help="version being rolled back from (rollback only)")
    args = ap.parse_args()

    server = args.server.rstrip("/")
    bin_path = Path(args.binary).expanduser()
    if not bin_path.is_file():
        die(f"no such file: {bin_path}\n"
            "       Build first (idf.py build) or pass an explicit path.")

    bin_version, secure_version, project = read_app_desc(bin_path)
    version = args.version or bin_version
    size = bin_path.stat().st_size

    print(f"  file            {bin_path}")
    print(f"  project         {project}")
    print(f"  version         {version}"
          + ("" if version == bin_version else f"  (override; binary says {bin_version})"))
    print(f"  secure_version  {secure_version}")
    print(f"  size            {size:,} bytes")
    print(f"  server          {server}")
    if args.rollback:
        print(f"  rollback        yes (from {args.original_version or '?'})")
    print()

    fields = {"version": version}
    if not args.no_target:
        fields["set_as_target"] = "on"
    if args.rollback:
        fields["is_rollback"] = "on"
        if args.original_version:
            fields["original_version"] = args.original_version

    upload_url = f"{server}/admin/upload"
    try:
        status, _ = post_multipart(
            upload_url, fields,
            file_field="firmware",
            file_name=bin_path.name,
            file_bytes=bin_path.read_bytes(),
        )
    except urllib.error.HTTPError as e:
        body = e.read().decode("utf-8", "replace").strip()
        die(f"upload rejected: HTTP {e.code} {e.reason}\n       {body}")
    except urllib.error.URLError as e:
        die(f"could not reach {upload_url}: {e.reason}\n"
            "       Is the server running?  (cd server && python app.py)")

    print(f"uploaded -> frmw_ota-{version}.bin (HTTP {status})")
    if args.no_target:
        print("(left current target unchanged; --no-target was set)")
        return

    print("set as current target. Device will receive:\n")
    print(fetch_manifest(server))


if __name__ == "__main__":
    main()
