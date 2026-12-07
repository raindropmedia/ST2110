#!/usr/bin/env bash
# Installiert Header und Bibliothek des NDI SDK 6 (Linux) für den Bau von st2110-monitor mit NDI.
#
# Das NDI SDK steht unter einer eigenen Lizenz und wird hier nicht heruntergeladen: Zuerst von https://ndi.video
# (Bereich „NDI SDK“) laden, den Installer ausführen (er verlangt die Annahme der Lizenz) und den entpackten
# Ordner „NDI SDK for Linux“ angeben.
#
# Aufruf: scripts/install-ndi-sdk.sh "<Pfad>/NDI SDK for Linux"
# Umgebung:
#   NDI_PREFIX   Installationspräfix (Vorgabe: /usr/local)
#
# Kopiert include/*.h nach <präfix>/include/ndi und lib/<architektur>/libndi.so* nach <präfix>/lib, ruft ldconfig
# auf. Danach cmake neu konfigurieren (-DNDI_SDK_DIR=… ist dann nicht nötig).

set -euo pipefail

sdk="${1:-}"
prefix="${NDI_PREFIX:-/usr/local}"

if [ -z "$sdk" ] || [ ! -f "$sdk/include/Processing.NDI.Lib.h" ]; then
	echo "Aufruf: $0 \"<Pfad>/NDI SDK for Linux\" (Ordner mit include/Processing.NDI.Lib.h)" >&2
	exit 1
fi

arch="$(uname -m)"
case "$arch" in
x86_64) libdir="$sdk/lib/x86_64-linux-gnu" ;;
aarch64) libdir="$sdk/lib/aarch64-rpi4-linux-gnueabi" ;;
*) libdir="" ;;
esac
if [ -z "$libdir" ] || [ ! -d "$libdir" ]; then
	echo "Keine Bibliothek für $arch im SDK gefunden ($sdk/lib)." >&2
	exit 1
fi

run() { if [ -w "$prefix" ]; then "$@"; else sudo "$@"; fi; }

echo "==> Installiere nach $prefix"
run install -d "$prefix/include/ndi" "$prefix/lib"
run cp -f "$sdk"/include/*.h "$prefix/include/ndi/"
run cp -af "$libdir"/libndi.so* "$prefix/lib/"
sudo ldconfig 2>/dev/null || true
echo "Fertig. Danach: cmake --preset release (die Meldung \"NDI SDK gefunden\" muss erscheinen)."
