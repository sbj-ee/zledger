#!/bin/sh
# Builds zledger-server_<version>_amd64.deb from a Linux build directory.
# Separate from the desktop zledger .deb so the release asset list is unchanged.
set -eu

build=${1:-build}
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
version=$(cat "$root/VERSION")
stage=$(mktemp -d)
chmod 0755 "$stage"
trap 'rm -rf "$stage"' EXIT

install -d "$stage/DEBIAN" "$stage/usr/bin" "$stage/usr/lib/zledger-server" \
  "$stage/usr/lib/systemd/system" "$stage/usr/share/doc/zledger-server"

install -m 0755 "$build/server/zledgerd" "$stage/usr/bin/zledgerd"
install -m 0755 "$root/packaging/server/zledger-backup-copy" "$stage/usr/lib/zledger-server/zledger-backup-copy"
install -m 0644 "$root/packaging/server/zledgerd.service" "$stage/usr/lib/systemd/system/zledgerd.service"
install -m 0644 "$root/packaging/server/zledger-backup.service" "$stage/usr/lib/systemd/system/zledger-backup.service"
install -m 0644 "$root/packaging/server/zledger-backup.timer" "$stage/usr/lib/systemd/system/zledger-backup.timer"
install -m 0644 "$root/packaging/server/zledger-backup-copy.service" "$stage/usr/lib/systemd/system/zledger-backup-copy.service"
install -m 0644 "$root/packaging/server/zledger-backup-copy.timer" "$stage/usr/lib/systemd/system/zledger-backup-copy.timer"
install -m 0644 "$root/docs/server.md" "$stage/usr/share/doc/zledger-server/server.md"
install -m 0644 "$root/LICENSE" "$stage/usr/share/doc/zledger-server/copyright"

cat > "$stage/DEBIAN/control" <<EOF
Package: zledger-server
Version: $version
Architecture: amd64
Maintainer: Stephen B. Johnson <49662809+sbj-ee@users.noreply.github.com>
Section: utils
Priority: optional
Depends: libc6, libqt6core6t64 | libqt6core6, libqt6network6t64 | libqt6network6, libqt6sql6t64 | libqt6sql6, libqt6sql6-sqlite, libsodium23, systemd
Description: Shared ledger server for zledger
 zledgerd keeps one encrypted zledger ledger and serves it to paired
 zledger apps over the tailnet. It listens on localhost only, behind
 tailscale serve.
EOF

cat > "$stage/DEBIAN/postinst" <<'EOF'
#!/bin/sh
set -e
if ! getent passwd zledger >/dev/null; then
  adduser --system --group --home /var/lib/zledger --no-create-home zledger
fi
install -d -m 0700 -o zledger -g zledger /var/lib/zledger /var/lib/zledger/backups
if [ -d /run/systemd/system ]; then
  systemctl daemon-reload || true
fi
EOF
chmod 0755 "$stage/DEBIAN/postinst"

cat > "$stage/DEBIAN/prerm" <<'EOF'
#!/bin/sh
set -e
if [ "$1" = remove ] && [ -d /run/systemd/system ]; then
  systemctl stop zledgerd.service zledger-backup.timer zledger-backup-copy.timer >/dev/null 2>&1 || true
fi
EOF
chmod 0755 "$stage/DEBIAN/prerm"

out="$build/zledger-server_${version}_amd64.deb"
dpkg-deb --root-owner-group --build "$stage" "$out" >/dev/null
echo "$out"
