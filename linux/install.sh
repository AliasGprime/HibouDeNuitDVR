#!/bin/sh
# Installs HibouDeNuitDVR for the current user (no administrator rights needed, except to add Qt 6
# if it is missing):
#   curl -fsSL https://github.com/AliasGprime/HibouDeNuitDVR/releases/latest/download/install-linux.sh | sh
# The program goes to ~/.local/bin/hiboudenuitdvr, with an entry in the applications menu.
# It then updates itself. To remove it: ~/.local/bin/hiboudenuitdvr --uninstall
set -eu

REPO="AliasGprime/HibouDeNuitDVR"
ASSET="HibouDeNuitDVR-linux-x86_64"
URL="${HIBOU_URL:-https://github.com/$REPO/releases/latest/download/$ASSET}"
DEST="$HOME/.local/bin"
BIN="$DEST/hiboudenuitdvr"

say() { printf '%s\n' "$*"; }
fail() { printf 'Erreur : %s\n' "$*" >&2; exit 1; }

[ "$(uname -m)" = "x86_64" ] || fail "seuls les PC x86_64 (Intel/AMD 64 bits) sont pris en charge."
command -v curl >/dev/null 2>&1 || fail "curl est nécessaire."

# Runs a package manager command as root, reading answers from the terminal (stdin is this script).
as_root() {
    if [ "$(id -u)" = 0 ]; then "$@" </dev/tty; else sudo "$@" </dev/tty; fi
}

have_qt() { ldconfig -p 2>/dev/null | grep -q 'libQt6Widgets\.so\.6' && ldconfig -p 2>/dev/null | grep -q 'libQt6Network\.so\.6'; }

# Qt 6 (already there with KDE Plasma, the default desktop of CachyOS).
if command -v pacman >/dev/null 2>&1; then
    MISSING=""
    for p in qt6-base qt6-wayland; do pacman -Q "$p" >/dev/null 2>&1 || MISSING="$MISSING $p"; done
    if [ -n "$MISSING" ]; then
        say "Installation de Qt 6 (nécessaire à l'application) :$MISSING"
        # shellcheck disable=SC2086
        as_root pacman -S --needed $MISSING || fail "installation de$MISSING impossible."
    fi
elif ! have_qt; then
    say "Installation de Qt 6 (nécessaire à l'application)…"
    if command -v apt-get >/dev/null 2>&1; then
        as_root apt-get install -y libqt6widgets6 libqt6network6 qt6-wayland
    elif command -v dnf >/dev/null 2>&1; then
        as_root dnf install -y qt6-qtbase-gui qt6-qtwayland
    elif command -v zypper >/dev/null 2>&1; then
        as_root zypper install -y libQt6Widgets6 libQt6Network6 qt6-wayland
    else
        fail "Qt 6 est introuvable : installe le paquet Qt 6 « widgets » de ta distribution, puis relance."
    fi
fi

# Qt WebEngine plays the streams (YouTube, Angelcam). Optional: the application can also install it later.
if ! ldconfig -p 2>/dev/null | grep -q 'libQt6WebEngineWidgets\.so\.6'; then
    say "Qt WebEngine sert à lire les streams live (facultatif) :"
    if command -v pacman >/dev/null 2>&1; then as_root pacman -S --needed qt6-webengine
    elif command -v apt-get >/dev/null 2>&1; then as_root apt-get install libqt6webenginewidgets6
    elif command -v dnf >/dev/null 2>&1; then as_root dnf install qt6-qtwebengine
    elif command -v zypper >/dev/null 2>&1; then as_root zypper install libQt6WebEngineWidgets6
    else false; fi || say "(Qt WebEngine n'est pas installé : l'application proposera de l'ajouter au premier stream.)"
fi

say "Téléchargement de HibouDeNuitDVR…"
mkdir -p "$DEST"
TMP="$BIN.download"
trap 'rm -f "$TMP"' EXIT
curl -fL --proto '=https' --progress-bar -o "$TMP" "$URL" || fail "téléchargement impossible ($URL)."
[ "$(head -c 4 "$TMP" | od -An -c | tr -d ' ')" = "177ELF" ] || fail "le fichier téléchargé n'est pas un programme Linux."
chmod 755 "$TMP"
"$TMP" --version >/dev/null 2>&1 || {
    ldd "$TMP" 2>/dev/null | grep 'not found' >&2 || true
    fail "le programme ne démarre pas sur ce système (bibliothèques manquantes ci-dessus ?)."
}
mv -f "$TMP" "$BIN"
trap - EXIT

"$BIN" --install-desktop >/dev/null || say "(L'entrée du menu des applications n'a pas pu être créée.)"

say ""
say "$("$BIN" --version) est installé : $BIN"
say "Tu le trouveras dans le menu des applications (HibouDeNuitDVR). Il se met à jour tout seul."
say "Pour le désinstaller : $BIN --uninstall"

# Starts it right away when a graphical session is available.
if [ -n "${WAYLAND_DISPLAY:-}${DISPLAY:-}" ]; then
    (cd "$HOME" && setsid "$BIN" >/dev/null 2>&1 &) || true
fi
