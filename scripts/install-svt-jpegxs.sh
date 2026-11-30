#!/usr/bin/env bash
# Installiert den JPEG-XS-Encoder SVT-JPEG-XS (Intel/OpenVisualCloud) für den JPEG-XS-Testsender
# (ADR 0010). Ohne die Bibliothek baut st2110-monitor ohne Testsender für JPEG XS; Empfang und Messung
# brauchen sie nicht.
#
# Aufruf: scripts/install-svt-jpegxs.sh
# Umgebung:
#   SVT_JPEGXS_REF   Tag oder Commit (Vorgabe: Hauptzweig; geprüft mit Version 0.11.0, Commit 8f64d36)
#   SVT_JPEGXS_SRC   Quellordner (Vorgabe: $HOME/src/SVT-JPEG-XS)
#   SVT_PREFIX       Installationspräfix (Vorgabe: /usr/local)
#
# Danach cmake neu konfigurieren: pkg-config findet SvtJpegxs, die Meldung
# "SVT-JPEG-XS … gefunden" erscheint.

set -euo pipefail

SVT_JPEGXS_REF="${SVT_JPEGXS_REF:-main}"
SVT_JPEGXS_SRC="${SVT_JPEGXS_SRC:-$HOME/src/SVT-JPEG-XS}"
SVT_PREFIX="${SVT_PREFIX:-/usr/local}"
REPO="https://github.com/OpenVisualCloud/SVT-JPEG-XS.git"

log() { printf '\n==> %s\n' "$*"; }

command -v cmake >/dev/null || { echo "cmake fehlt (sudo apt install cmake build-essential nasm)." >&2; exit 1; }

if [ ! -d "$SVT_JPEGXS_SRC/.git" ]; then
	log "Klone $REPO"
	git clone "$REPO" "$SVT_JPEGXS_SRC"
fi
git -C "$SVT_JPEGXS_SRC" fetch --tags origin
git -C "$SVT_JPEGXS_SRC" checkout "$SVT_JPEGXS_REF"

log "Baue SVT-JPEG-XS"
cmake -S "$SVT_JPEGXS_SRC" -B "$SVT_JPEGXS_SRC/build" -DCMAKE_BUILD_TYPE=Release \
	-DCMAKE_INSTALL_PREFIX="$SVT_PREFIX" -DBUILD_SHARED_LIBS=ON
cmake --build "$SVT_JPEGXS_SRC/build" -j"$(nproc)"

log "Installiere nach $SVT_PREFIX"
if [ -w "$SVT_PREFIX" ]; then
	cmake --install "$SVT_JPEGXS_SRC/build"
else
	sudo cmake --install "$SVT_JPEGXS_SRC/build"
fi
sudo ldconfig 2>/dev/null || true
pkg-config --modversion SvtJpegxs || echo "pkg-config findet SvtJpegxs nicht: PKG_CONFIG_PATH=$SVT_PREFIX/lib/pkgconfig setzen." >&2
