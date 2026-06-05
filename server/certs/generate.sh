#!/usr/bin/env bash
# Generate a self-signed cert + key for the update server.
#
# Usage:   ./generate.sh [hostname-or-ip] [more-sans...]
# Default: localhost + 127.0.0.1
#
# The resulting server.crt also becomes the device's pinned CA — copy it
# to main/server_root_ca.pem so the device trusts this server.
set -euo pipefail
cd "$(dirname "$0")"

CN="${1:-frmw-ota-update-server}"
SAN="DNS:localhost,IP:127.0.0.1"
shift || true
for arg in "$@"; do
    if [[ "$arg" =~ ^[0-9]+\.[0-9]+\.[0-9]+\.[0-9]+$ ]]; then
        SAN+=",IP:$arg"
    else
        SAN+=",DNS:$arg"
    fi
done

openssl req -x509 \
    -newkey rsa:4096 -nodes \
    -keyout server.key \
    -out server.crt \
    -sha256 -days 3650 \
    -subj "/CN=${CN}" \
    -addext "subjectAltName=${SAN}" \
    -addext "basicConstraints=critical,CA:TRUE,pathlen:0" \
    -addext "keyUsage=critical,digitalSignature,keyCertSign"

chmod 600 server.key

echo
echo "Generated:"
echo "  $(pwd)/server.crt"
echo "  $(pwd)/server.key  (chmod 600)"
echo "SANs: ${SAN}"
echo
echo "Install as the device's pinned CA:"
echo "  cp $(pwd)/server.crt ../../main/server_root_ca.pem"
echo
echo "Then update main/main.c MANIFEST_URL to use one of these SANs."
