#!/bin/bash
set -euo pipefail
cd "$(dirname -- "${BASH_SOURCE[0]}")/.."
id=$(jq -er '.id' manifest.json)
version=$(jq -er '.version' manifest.json)
mkdir -p dist
archive="dist/$id-$version.tar.gz"
# Explicit allowlist keeps tests and screenshots out.
tar --transform="s|^|$id/|" --owner=0 --group=0 --mtime=@0 -czf "$archive" \
  *.qml *.desktop manifest.json LICENSE install.sh aqua-voice.service \
  assets/aqua-orb.png backend/{main.blood,tools.blood,package.blood,io.c,tools.c} native/*.c \
  bin/aqua-login-handler bin/aqua-voice-control
echo "$archive"
