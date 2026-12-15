#!/bin/bash
#! Sets up rendavia-server on the VPS: sudo bash setup-vps.sh. It is safe to run again. The deploy key of rendavia must be in ~/srv/cloudflared/setup-deploy.sh first.
set -euo pipefail
cd "$(dirname "$0")"

if ! id rendavia > /dev/null 2>&1; then
    useradd --system --create-home --home-dir /var/lib/rendavia --shell /sbin/nologin rendavia
fi

mountpoint -q /mnt/data || { echo "Unlock and mount the 4 TB disk at /mnt/data first."; exit 1; }
install -d -m 750 -o rendavia -g rendavia /var/lib/rendavia /mnt/data/rendavia /mnt/data/rendavia/data
data_label='/mnt/data/rendavia(/.*)?'
semanage fcontext -l -C | grep -qF "$data_label" || semanage fcontext -a -t var_lib_t "$data_label"
restorecon -R /mnt/data/rendavia
if [ ! -s /var/lib/rendavia/download.key ]; then
    head -c 64 /dev/urandom > /var/lib/rendavia/download.key
fi
chown rendavia:rendavia /var/lib/rendavia/download.key
chmod 600 /var/lib/rendavia/download.key

install -d -m 755 /etc/rendavia /opt/rendavia /usr/local/libexec
cat > /etc/rendavia/rendavia-server.env << ENV
RENDAVIA_DATA=/mnt/data/rendavia/data
RENDAVIA_PORT=9081
RENDAVIA_ORIGIN=https://rendavia.marcelk.dev
RENDAVIA_DOWNLOAD_KEY_FILE=/var/lib/rendavia/download.key
RENDAVIA_CLIENT_DOWNLOAD_URL=https://github.com/Ka1serM/Rendavia/releases/latest
ENV

install -m 755 rendavia-server-update /usr/local/libexec/rendavia-server-update
install -m 644 rendavia-server.service rendavia-server-update.service rendavia-server-update.path /etc/systemd/system/
restorecon -R /etc/rendavia /opt/rendavia /usr/local/libexec /etc/systemd/system /var/lib/rendavia
systemctl daemon-reload
systemctl disable rendavia-server 2> /dev/null || true
systemctl enable rendavia-server
systemctl enable --now rendavia-server-update.path

bash /home/marcel/srv/cloudflared/setup-deploy.sh
install -d -m 2775 -o deploy -g srv /home/marcel/srv/web/apps/rendavia/site /home/marcel/srv/web/apps/rendavia/server \
    /home/marcel/srv/web/apps/rendavia/downloads
#! systemd cannot watch web content, so the path unit would miss the uploads of the server.
server_label='/home/[^/]+/srv/web/apps/rendavia/server(/.*)?'
semanage fcontext -l -C | grep -qF "$server_label" || semanage fcontext -a -t var_lib_t "$server_label"
restorecon -R /home/marcel/srv/web/apps/rendavia/server

conf=/home/marcel/srv/nginx.conf
if ! grep -q "server_name rendavia.marcelk.dev;" "$conf"; then
    cp -p "$conf" "$conf.bak-rendavia-$(date +%Y%m%d-%H%M%S)"
    printf '\n' >> "$conf"
    cat nginx.conf >> "$conf"
fi
nginx -t
systemctl reload nginx

tunnel=/etc/cloudflared/config.yml
if ! grep -q "hostname: rendavia.marcelk.dev" "$tunnel"; then
    cp -p "$tunnel" "$tunnel.bak-rendavia-$(date +%Y%m%d-%H%M%S)"
    sed -i 's#^  - service: http_status:404#  - hostname: rendavia.marcelk.dev\n    service: http://localhost:80\n&#' "$tunnel"
    systemctl restart cloudflared
fi
echo "Setup done."
