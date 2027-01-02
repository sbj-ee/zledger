# zledger shared server (zledgerd)

Version 0.10.2. Installing the package does not start the service.

`zledgerd` keeps one encrypted ledger and lets the zledger apps on your
devices read and edit it over the tailnet. It listens on `127.0.0.1:8789`
only. `tailscale serve` terminates TLS on tailnet port 8789 and forwards to
it. The server package is Linux only.

## Security model

Every request must pass these checks:

1. **Tailnet and login.** The request must arrive from `tailscale serve` on
   the local machine and carry `Tailscale-User-Login` equal to
   `--allowed-login`. Serve removes any identity headers a client sends, so
   the header cannot be spoofed through serve. The server binds to localhost,
   so nothing else can reach it.
2. **Device token.** Every request except `GET /v1/status` and
   `POST /v1/pair` needs `Authorization: Bearer <token>` from a paired
   device. Tokens are 256-bit random values. The server stores only their
   SHA-256 hashes in `devices.json`, which is mode 0600 inside the 0700
   state directory.
3. **Password.** Pairing requires the ledger password as well as a one-time
   code. If the server is locked, the password is checked through the normal
   sign-in, so the persisted lockout applies.

### Why paired devices are the device allowlist

`tailscale serve` identifies the user, not the device: it sets
`Tailscale-User-Login`, `Tailscale-User-Name`, and
`Tailscale-User-Profile-Pic`, but no node name. So "only my devices" is
enforced by pairing. A device gets a token only when someone on the server
runs `zledgerd pair` and the ledger password is entered. `zledgerd devices`
lists paired devices, and `zledgerd revoke ID` revokes one. A revoked token
is refused on its next request.

### Optional hardening: Tailscale app capabilities

If you want tailnet policy to limit which devices can reach the server, you
can grant an app capability and have the server require it. This is optional
and off by default.

In the tailnet policy file, grant a capability to the devices that may
connect, for example:

```json
"grants": [
  {
    "src": ["device-a", "device-b"],
    "dst": ["server-device"],
    "ip": ["tcp:8789"],
    "app": { "example.com/cap/zledger": [{ "access": "use" }] }
  }
]
```

Start serve with `--accept-app-caps=example.com/cap/zledger`, and start
`zledgerd` with `--require-app-capability example.com/cap/zledger`. The
server then refuses requests whose `Tailscale-App-Capabilities` header does
not contain that capability.

## Unlock after a reboot

The server unlocks itself by default from an encrypted systemd credential
named `zledger-password`, stored at `/etc/credstore.encrypted/zledger-password`.
This requires systemd 250 or newer. The shipped `zledgerd.service` sets:

```ini
LoadCredentialEncrypted=zledger-password:/etc/credstore.encrypted/zledger-password
SetCredential=zledger-password:\n
```

systemd decrypts the credential into `%d/zledger-password`
(`$CREDENTIALS_DIRECTORY`), readable only by the service. The package creates
neither the credential nor a plaintext password file.

If the encrypted credential is missing, the second line supplies only a
newline, which is not a secret. The server logs a clear error and starts
locked, and a paired client can unlock it with `POST /v1/unlock` and the
password. A wrong password in the credential has the same result. If the
file exists but systemd cannot decrypt it, systemd refuses to start the
service; recreate the credential on that machine. The password is never
stored in the repository, logs, backups, core dumps (`LimitCORE=0`), or the
environment.

## Device storage

Paired devices are kept in `devices.json` rather than a separate
`server.sqlite`. The list is small, it is written atomically with mode
0600 in a 0700 directory owned by `zledger`, and keeping it outside the
encrypted ledger means devices can be listed and revoked while the ledger is
locked.

## Protocol

Clients send `X-Zledger-Protocol: 1`. `GET /v1/status` answers without it
so a client can learn the server protocol. Any other request with a missing
or different version gets `400` with `"error": "protocol"`.

## API summary

All bodies are JSON. Amounts are integer cents.

| Endpoint | Purpose |
|---|---|
| `GET /v1/status` | Server version, protocol, locked state, revision |
| `POST /v1/pair` | `code`, `device`, `password` (and `totp` if used); returns the device token once |
| `POST /v1/unlock` | Unlock a locked server with the password |
| `GET /v1/snapshot` | Full ledger plus revision |
| `GET /v1/changes?since=REV` | Long poll, up to 25 s; `wait=0` returns immediately |
| `POST /v1/entries/{bank\|brokerage}` | Create an entry |
| `GET/PUT/DELETE /v1/entries/{bank\|brokerage}/{id}` | Read, edit, delete; edits and deletes need `If-Match: <version>` |
| `POST /v1/accounts`, `PUT/DELETE /v1/accounts/{id}` | Accounts; edits and deletes need `If-Match` |
| `POST /v1/accounts/{id}/move` | Reorder an account; needs `If-Match` |
| `POST /v1/accounts/{id}/reconcile` | Finish a reconcile in one server transaction |
| `GET /v1/holdings`, `GET/PUT /v1/holdings/{id}` | Holdings; edits need `If-Match` |
| `GET /v1/transfers` | Transfer links and the entries that share them |
| `GET/POST /v1/quotes` | Cached quotes; clients fetch and post them |
| `POST /v1/price-history` | Daily close history posted by clients |
| `GET /v1/settings`, `PUT /v1/settings/{key}` | Shared ledger settings (idle lock, backup folder, quote refresh failures) |
| `GET /v1/history/{bank\|brokerage}/{id}` | Entry history, including the device |
| `GET /v1/backup` | Download a consistent, encrypted `.zledger-backup` snapshot of the server ledger |
| `POST /v1/backup` | Write an encrypted rotating snapshot into `/var/lib/zledger/backups` |

A stale `If-Match` returns `409` with the current row. Every change is
written to the encrypted ledger file before the response is sent.

Reconcile recomputes the cleared balance on the server. It refuses with
`409` if the revision or the set of cleared entries changed, and with
`400` unless the difference is exactly $0.00.

## Quotes and price history

Clients fetch quotes and daily close history from the quote provider on
their normal refresh schedule and post the results to the server
(`POST /v1/quotes` and `POST /v1/price-history`). Quote refresh failure
notes are saved through `PUT /v1/settings/{key}` and cleared when a quote
succeeds. The server never contacts quote providers itself, so `zledgerd`
needs no outbound internet access while every paired device sees the same
cached prices, history, and failure notes.

## Install on the server (run with sudo)

These steps are for the always-on Linux machine. Placeholders:
`owner@example.com` is the Tailscale login, and `desktop-user` is the
account whose Box folder receives backups.

1. Install the server package:

   ```sh
   sudo apt install ./zledger-server_0.10.2_amd64.deb
   ```

   This creates the `zledger` system user if needed and installs
   `/usr/bin/zledgerd`, the units, and the backup copy script. The service
   is not started.

2. Store the ledger password as an encrypted credential (default). First run
   `systemd-creds has-tpm2` (on newer systemd, `systemd-analyze has-tpm2`).
   If there is no TPM, replace `--with-key=auto` with `--with-key=host`.
   In bash:

   ```bash
   sudo install -d -m 0700 /etc/credstore.encrypted
   sudo -v
   (
     IFS= read -rs -p "Ledger password: " zledger_pw
     echo
     [ -n "$zledger_pw" ] || { echo "Empty password; nothing stored." >&2; exit 1; }
     printf '%s' "$zledger_pw" | sudo systemd-creds encrypt --name=zledger-password --with-key=auto - /etc/credstore.encrypted/zledger-password
   )
   sudo chmod 0600 /etc/credstore.encrypted/zledger-password
   ```

   The password is typed at a hidden prompt and piped to `systemd-creds`; it
   is not written to shell history or to disk in plaintext. The shipped unit
   already loads this file, so no credential drop-in is needed.

   Note: systemd also supports a plaintext credential through
   `LoadCredential=`. This package does not use it, and it is not recommended.
   To use client unlock only, skip creating the credential; the server starts
   locked.

3. Set the allowed login with a drop-in, so updates to the shipped unit still
   apply:

   ```sh
   sudo systemctl edit zledgerd
   ```

   Enter these lines, with the Tailscale login allowed to connect:

   ```ini
   [Service]
   ExecStart=
   ExecStart=/usr/bin/zledgerd run --state-dir /var/lib/zledger --port 8789 --allowed-login owner@example.com
   ```

4. Create or import the ledger as the `zledger` user. To import a copy of an
   existing ledger:

   ```sh
   sudo install -m 0600 -o zledger -g zledger /path/to/ledger-copy.sqlite /var/lib/zledger/zledger.sqlite.import
   sudo -u zledger zledgerd --state-dir /var/lib/zledger import /var/lib/zledger/zledger.sqlite.import
   sudo rm /var/lib/zledger/zledger.sqlite.import
   ```

   `import` refuses to replace an existing server ledger. For a new empty
   ledger use `sudo -u zledger zledgerd --state-dir /var/lib/zledger init`.

   Note: `import` opens the copy with the normal unlock, which upgrades an
   older schema in that copy. Import a copy, never the original.

5. Start the service:

   ```sh
   sudo systemctl daemon-reload
   sudo systemctl enable --now zledgerd
   systemctl status zledgerd
   sudo journalctl -u zledgerd -n 20
   ```

6. Publish it on the tailnet, on port 8789 only:

   ```sh
   sudo tailscale serve --bg --https=8789 http://127.0.0.1:8789
   tailscale serve status
   ```

7. Enable the server's daily rotating backups (`/var/lib/zledger/backups`,
   mode `0700`, owned by `zledger`, 30 daily and 12 monthly encrypted
   snapshots) and take a first snapshot now:

   ```sh
   sudo systemctl enable --now zledger-backup.timer
   sudo systemctl start zledger-backup.service
   sudo ls -la /var/lib/zledger/backups
   ```

   Optional: if you also want the server itself to copy snapshots into a local
   Box folder, edit the destination in
   `/etc/systemd/system/zledger-backup-copy.service` or a drop-in, then run
   `sudo systemctl enable --now zledger-backup-copy.timer`. Paired clients in
   server mode also pull encrypted snapshots into their own backup folder via
   `GET /v1/backup`.

8. Pair a device:

   ```sh
   sudo -u zledger zledgerd --state-dir /var/lib/zledger pair
   ```

   Enter the code and the password in the app within 10 minutes.

   ```sh
   sudo -u zledger zledgerd --state-dir /var/lib/zledger devices
   sudo -u zledger zledgerd --state-dir /var/lib/zledger revoke DEVICE_ID
   ```

## Upgrading / deploying 0.10.2 on an existing server (run with sudo)

Run these blocks on the server host. Replace `<tag>` with `v0.10.2` if needed.

1. Download the 0.10.2 server package, checksums, and signature, then verify
   both the minisign signature (public key `59D6A54D8885181B`) and SHA-256
   checksum before installing:

   ```sh
   mkdir -p /tmp/zledger-server-0.10.2 && cd /tmp/zledger-server-0.10.2
   curl -fsSLO https://github.com/sbj-ee/zledger/releases/download/v0.10.2/zledger-server_0.10.2_amd64.deb
   curl -fsSLO https://github.com/sbj-ee/zledger/releases/download/v0.10.2/SHA256SUMS
   curl -fsSLO https://github.com/sbj-ee/zledger/releases/download/v0.10.2/SHA256SUMS.minisig
   minisign -V -P RWQbGIWITaXWWcnz2W6iqyrRGwx+y4uw/iq1dYBEqZ7c69bPEE+jWIlB -m SHA256SUMS -x SHA256SUMS.minisig
   grep 'zledger-server_0.10.2_amd64.deb' SHA256SUMS | sha256sum -c -
   ```

   Use the exact public key from `packaging/minisign.pub` in this repository.

2. Install the package, restart `zledgerd`, enable the daily backup timer,
   and trigger a first snapshot now:

   ```sh
   sudo apt install ./zledger-server_0.10.2_amd64.deb
   sudo systemctl restart zledgerd
   sudo systemctl enable --now zledger-backup.timer
   sudo systemctl start zledger-backup.service
   ```

3. Verify the service, timer, backup directory permissions (`0700`,
   `zledger:zledger`), and snapshot file:

   ```sh
   systemctl status zledgerd --no-pager
   systemctl list-timers 'zledger*' --no-pager
   sudo ls -ld /var/lib/zledger /var/lib/zledger/backups
   sudo ls -la /var/lib/zledger/backups
   sudo journalctl -u zledgerd -n 15 --no-pager
   ```

## Building the server package

```sh
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
scripts/package-server-deb.sh build
```

The package is written to `build/zledger-server_<version>_amd64.deb`.
