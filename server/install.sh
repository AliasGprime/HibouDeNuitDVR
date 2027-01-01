#!/bin/sh
# Installs the DVR on a Debian computer, or updates it. To run there, as root, in a folder that holds
# hibou-dvr, hibou-dvr.service and this script. The settings already made are kept.
set -eu
cd "$(dirname "$0")"
[ "$(id -u)" = 0 ] || { echo "À lancer avec sudo." >&2; exit 1; }

id hibou-dvr >/dev/null 2>&1 || useradd --system --no-create-home --home-dir /nonexistent --shell /usr/sbin/nologin hibou-dvr
install -d -o hibou-dvr -g hibou-dvr -m 700 /etc/hibou-dvr
# A new file put in place at once: the running program keeps its own.
install -o root -g root -m 755 hibou-dvr /usr/local/bin/hibou-dvr.nouveau
mv /usr/local/bin/hibou-dvr.nouveau /usr/local/bin/hibou-dvr
install -o root -g root -m 644 hibou-dvr.service /etc/systemd/system/hibou-dvr.service
# The logs of the whole computer never take more than this.
install -d /etc/systemd/journald.conf.d
printf '[Journal]\nSystemMaxUse=200M\n' > /etc/systemd/journald.conf.d/hibou-dvr.conf
systemctl restart systemd-journald
systemctl daemon-reload
systemctl enable hibou-dvr
if [ -f /etc/hibou-dvr/hibou-dvr.conf ]; then
    systemctl restart hibou-dvr
    echo "DVR installé et démarré."
else
    echo "DVR installé. Il reste à taper les caméras : sudo hibou-dvr configurer"
fi
