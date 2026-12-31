<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/logo/zledger-logo-dark.svg">
    <img src="assets/logo/zledger-logo.svg" alt="zledger — personal bookkeeping" width="420">
  </picture>
</p>

# zledger

**0.7.1** — register right-click menu.

zledger is a simple personal ledger for Linux (amd64) and macOS on Apple
Silicon, built with C++20 and Qt 6 Widgets like the other z-apps. It keeps
bank and brokerage accounts in one encrypted local file and shows a read-only
summary of every account's value and the grand total. Brokerage values use
live quotes, or prices entered by hand.

The visual theme is inspired by Ledger A, the small personal ledger John D.
Rockefeller began in 1855 while working as a teenage clerk.

## Getting started

1. **First run.** zledger asks you to choose a password. There is no default
   password. Later starts ask for that password before any ledger data is shown.
2. **Add an account.** Choose **Account > New Account…** or press Ctrl+Shift+N.
   Enter the name, choose Bank or Brokerage, enter the starting balance, and
   choose the **Opening balance date** (today by default). For example, use
   December 31, 2026 for a year-end statement followed by entries starting
   January 1, 2027. The new account is added at the end of the account order and
   appears in the sidebar and on the summary.
   The register starts with an **Opening balance** row. An entry dated before
   the opening balance date is saved with a warning and shown above that row,
   but it does not change the balance, holdings, or account value.
   To change an existing account, choose **Account > Edit Account…** (Ctrl+E),
   right-click the account in the sidebar or summary, double-click its row in
   the summary, or use **Edit Account…** at the top of the account screen.
   The name, starting balance, and opening balance date can always be changed. The type can change
   only while the account has no entries.
3. **Add entries.** Open the account, then choose **Entry > New Entry…**, or
   press Ctrl+N or Insert. The date starts as today. Tab moves through the
   fields. Enter saves the entry and starts the next one. Esc closes the editor.
   Double-click an entry to edit it. On a bank account, the **C** column shows
   a blank for an entry that has not cleared, **c** for a cleared entry, and
   **R** for a reconciled entry.
   Right-click an entry in a bank or brokerage register to choose **Edit Entry…**,
   **Delete Entry…**, or **Duplicate Entry**. Duplicate Entry opens a new entry
   dated today with the same details, and saves nothing until you press Save.

## Status

Version 0.3.0 adds an updater. The sign-in gate, encrypted storage,
valuation, quote cache, summary, account screens, and account and entry
editing are in place. See [docs/DESIGN.md](docs/DESIGN.md).

## Backup and restore

zledger keeps encrypted copies of the ledger. The default folder is
`~/Box/zledger-backups` on Linux, where rclone bisync can copy it to Box. On
macOS it is `~/Library/CloudStorage/Box-Box/zledger-backups` if Box Drive is
present; otherwise zledger uses a local folder in the application data folder
and says so in Settings. Change the folder in **Account > Settings… > Backup**.
The live ledger always stays in local storage and never in a synced folder.

**A backup can be opened only with the password the ledger had when the backup
was made. If that password is lost, the backup cannot be opened or recovered,
and nobody can reset it.**

- Choose **Account > Back Up Now** to write an encrypted backup immediately.
  A confirmation shows the backup's file name, folder and local time, with an
  **Open Folder** button. If the backup fails, a dialog explains why.
- The status bar shows when the last successful backup was made, whether
  manual or automatic. Automatic backups never open a dialog; if one fails,
  the status bar shows a warning until the next successful backup.
- zledger backs up automatically when it closes or locks, but only if the
  ledger changed since the last successful backup.
- After sign-in, and once an hour while running, zledger checks whether the
  last backup is more than 24 hours old and, if so, writes a daily backup.
- zledger keeps the newest backup for each of the 30 most recent days that
  have backups and each of the 12 most recent months that have backups.
- **Account > Restore from Backup…** asks for that backup's password, verifies
  the file, and shows a summary. After you confirm, zledger saves an encrypted
  safety copy of the current ledger next to it, then restores the backup. The
  restored ledger opens with the backup's password.

## Moving around a register

Bank and brokerage registers stay in date order, like a paper ledger.

- The first time you open an account in a session, the register selects the
  newest entry at the bottom and shows its running balance.
- When you return to an account, the register restores your scroll position
  and selection. These are kept separately for each account, in memory only.
  Locking zledger ends the session.
- After you add or edit an entry, that entry is selected and brought into
  view, even if changing its date moves it.
- **Ctrl+Home** (**View > Oldest Entry**) selects the oldest entry on or after
  the opening balance date and shows the opening balance. **Ctrl+End**
  (**View > Newest Entry**) selects the newest entry. On macOS, use
  Cmd+Home and Cmd+End.
- Entries dated before the opening balance date remain above the opening
  balance row as "Not in balance". They can still be reached by scrolling
  up, and adding or editing one shows that entry. If there are no entries on
  or after the opening date, opening the account and both shortcuts select
  the opening balance row.

## Reconcile

Reconcile compares a bank account with a statement, one entry at a time.
Brokerage accounts are not reconciled.

1. Open the bank account, or select it on the Summary, and choose
   **Account > Reconcile…**. The action is available only for bank accounts.
2. Enter the **statement date** and the **statement ending balance** from the
   statement.
3. The list shows the account's entries that are not yet reconciled and are
   dated on or before the statement date. Entries dated before the opening
   balance date are left out, because they are not in the balance. Tick each
   entry that appears on the statement as cleared.
4. The dialog shows, exact to the cent:
   - **Starting reconciled balance**: the ending balance of the last finished
     reconcile, or the opening balance if the account has never been
     reconciled.
   - **Cleared balance**: the starting balance plus the ticked entries.
   - **Statement ending balance**.
   - **Difference**: the statement ending balance minus the cleared balance.
5. **Finish** is available only when the difference is exactly $0.00. Finish
   marks the ticked entries reconciled and adds a row to the account's
   reconcile history. **Close** keeps the cleared ticks but reconciles nothing.

The statement date must be on or after the opening balance date and after the
last reconciled statement date.

Cleared ticks are saved as they are made, so they are kept if you close the
dialog. The **C** column in the bank register shows the result: blank for not
cleared, **c** for cleared, and **R** for reconciled.

Reconciled entries are protected. Editing or deleting one asks for
confirmation first, because the change can make the account stop matching the
statement it was reconciled against. The Reconciled checkbox in the entry
editor is read-only; only Finish sets it.

**Account > Reconcile History…** lists the finished reconciles for the
selected bank account, with each statement date, ending balance, and the time
it was finished.


## Brokerage holdings and manual prices

Brokerage holdings use market quotes by default. For a bond or a fund in a
retirement account whose ticker you don't know, leave **Symbol** blank in the
brokerage entry and enter a **Holding name**. A holding without a ticker is
always priced by hand.

Open a brokerage account and choose **Account > Holdings… > Edit Holding…** to
change a holding's name or ticker. Check **Manual price (skip quote updates)**
to enter the price per share and the date of that price. Quote updates then
skip the holding. The holdings list shows "manual" and the price's date.
Until a manual price is entered, the holding is valued at its cost per share
and marked "manual, no price yet (at cost)", or shown as price missing if no
cost is known. Uncheck the option to return a holding with a ticker to market
quotes.

Holdings with the same ticker are shared across brokerage accounts, and so are
this setting and the manual price. Name-only holdings with the same name are
treated as the same holding.

After **Refresh Quotes**, the status bar reports, for example,
"Quotes refreshed: 2 updated, 3 manual (skipped)". Failures are listed
separately.

Ledgers from earlier versions are upgraded to schema 4. Before the upgrade,
zledger saves an encrypted copy of the ledger next to it as
`<ledger>.pre-schema-<old version>.bak`. Existing holdings keep automatic quote
updates.

## Updates

Choose **Help > Check for Updates…** to look for a newer zledger release on
GitHub. The startup check is on by default, matching zwriter, and can be turned
off with **Help > Check for Updates at Startup**. The updater downloads the
package for this platform, checks the minisign signature on `SHA256SUMS`, and
checks the package SHA256 before installing or opening it. If this build has no
update-signing key, it refuses to install the download and says so.

On Linux (Debian and Ubuntu, including COSMIC, GNOME, and KDE), zledger copies
the verified package into a private temporary folder and checks its SHA256 again.
It then installs that copy with `pkexec /usr/bin/apt-get install -y`; your
desktop shows a **polkit** prompt asking for administrator authorization. When
installation succeeds, choose **Restart Now** to
close the ledger safely and start the new version, or **Later** to keep working
until you restart. If `pkexec` is missing, you cancel or fail authorization, or
the installation fails, zledger shows the manual command
`sudo apt install ./zledger_<version>_amd64.deb` and the saved package's full
path, with buttons to copy either one or open the folder. Run that command from
the package's folder.

On macOS it
opens the disk image so zledger.app can be dragged to Applications. There is no
build for Intel Macs; on macOS x86_64 the updater says that the release has no
build for macOS x86_64.

### Update signing

zledger has its own minisign key, separate from other apps. The signing key was
created with Stephen's approval for the first zledger release. The secret key
is never printed. The publish job uses the `MINISIGN_SECRET_KEY` and
`MINISIGN_PASSWORD` secrets from zledger's GitHub `release` environment. The
public key is committed as `packaging/minisign.pub` and embedded in builds.

## Verifying releases

Download the package, `SHA256SUMS`, and `SHA256SUMS.minisig` from the same
release. zledger's minisign key ID is `59D6A54D8885181B`.
Public key:

```
RWQbGIWITaXWWcnz2W6iqyrRGwx+y4uw/iq1dYBEqZ7c69bPEE+jWIlB
```

```sh
minisign -V -P RWQbGIWITaXWWcnz2W6iqyrRGwx+y4uw/iq1dYBEqZ7c69bPEE+jWIlB -m SHA256SUMS -x SHA256SUMS.minisig
```

After the signature verifies, check the downloaded package's SHA-256 against
its entry in `SHA256SUMS`. On Linux, you can check all downloaded packages
with `sha256sum -c --ignore-missing SHA256SUMS`.

## Features in the scaffold

- **Sign-in gate.** On first run, a setup dialog creates the single user;
  there are no default credentials. Every later start asks for the password
  before any ledger data is shown. Passwords are hashed with argon2id
  (libsodium). Repeated failures lock sign-in with exponential backoff, and
  the lockout survives restarts. **Lock** on the toolbar locks the app again, as does
  inactivity. The idle timeout is 15 minutes by default and can be changed to
  5, 15, 30 or 60 minutes under **Account > Settings… > Security** (on macOS,
  Settings is in the zledger application menu). Auto-lock cannot be turned off.
  The setting is saved in the encrypted ledger and takes effect immediately.
  The status bar counts down to the lock. During the last 60 seconds, a
  non-modal banner offers **Stay Unlocked**; keyboard or mouse activity also
  resets the countdown. Optional authenticator codes (TOTP) are supported and off by
  default.
- **Encrypted storage.** The ledger file is encrypted with libsodium
  (XChaCha20-Poly1305) using a key derived from your password with argon2id.
  It is decrypted only in memory while zledger is unlocked. There is no way
  to recover the ledger if you forget the password.
- **Summary screen.** Each account's current value and the grand total.
  Nothing on this screen can be edited. Select an account and use
  **Move Up** or **Move Down** to change the order of accounts.
- **Account screens.** One page per account, reached from the sidebar. Bank
  pages have muted blue accents and brokerage pages muted green accents. Bank rows show date,
  type, number, description, amount, cleared/reconciled, notes and a running
  balance. Brokerage rows show date, type, description, symbol, shares, cost
  basis and notes.
- **Quotes.** Latest prices and daily closes come from the same keyless Yahoo
  Finance chart endpoint that EquityTracker uses through yfinance. Prices are
  cached in the database. The Summary shows one line below the Total,
  "Quotes as of <local date/time>", or "No quotes yet" when brokerage accounts
  have no quoted holdings. The line is hidden when there are no brokerage
  accounts. Each
  brokerage account shows every holding's price and quote time. When offline,
  the last known price is carried forward and marked stale. A missing quote
  never values a holding at zero.
- **Font size.** Choose **View > Font Size > Small, Medium, or Large**.
  Medium is the default. **Ctrl+=** (or **Ctrl++**) increases the size,
  **Ctrl+-** decreases it, and **Ctrl+0** resets it to Medium; on macOS use
  **Cmd** instead of **Ctrl**. zledger remembers the choice.

## Building

Requirements: CMake 3.21+, Ninja, a C++20 compiler, Qt 6.4+ (Core, Gui,
Widgets, Network, Sql with the SQLite driver) and libsodium.

```sh
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
QT_QPA_PLATFORM=offscreen ctest --test-dir build --output-on-failure
./build/app/zledger            # or: --database path/to/ledger.sqlite
```

Sanitizer build:

```sh
cmake -B build-san -G Ninja -DCMAKE_BUILD_TYPE=Debug -DZLEDGER_SANITIZE=ON
cmake --build build-san && ctest --test-dir build-san --output-on-failure
```

## Installing on Linux

To install for your user without administrator privileges:

```sh
cmake --install build --prefix "$HOME/.local"
```

This installs the application, its desktop launcher, and its icons. The
prebuilt icon files are included in the repository; after changing the SVG
artwork, run `python3 scripts/generate-icons.py` (requires `rsvg-convert`) to
regenerate the PNG and macOS ICNS files.

## Installing on macOS

Download `zledger-<version>-Darwin.dmg` from the GitHub release and open it.
Drag `zledger.app` to Applications. The DMG includes Qt and libsodium and
requires a Mac with Apple Silicon running macOS 14 or later. There is no Intel
macOS build.

## Continuous integration

Every pull request and every push to `main` runs the version checks, the Linux
and Linux ASan + UBSan builds, and the macOS build on Apple Silicon (`macos-15`).
The macOS job runs the tests, builds a DMG whose `zledger.app` bundles Qt and
libsodium (as zwriter does), and checks that the app inside the DMG links nothing
from Homebrew or a Qt install, contains the cocoa and SQLite plugins, is ad-hoc
signed, and launches with `--version`.
CI can also be started manually from the **Actions** tab on GitHub by selecting
**CI** and choosing **Run workflow**, or by running:

```sh
gh workflow run ci.yml -R sbj-ee/zledger --ref main
```

## Version bumps

The version lives in `project(zledger VERSION ...)` in `CMakeLists.txt` and
is mirrored in the `VERSION` file. Every pull request bumps it (patch for
fixes and documentation, minor for features) and adds a CHANGELOG entry.
`scripts/check-version.sh` checks that CMakeLists.txt, VERSION, the top
CHANGELOG heading and the README agree; `scripts/check-version-increase.sh`
checks that a pull request raises the version.

## Data location

The encrypted ledger is stored in `zledger.sqlite` under the platform's
application data folder (for example `/.local/share/zledger/` on Linux).
Amounts are stored as integer cents, never floating point. Before upgrading an
existing ledger to add opening balance dates, zledger keeps an encrypted copy
of the previous file next to it, named `zledger.sqlite.pre-schema-1.bak`.
The font size preference is stored in `zledger/settings.ini` in the user's
configuration folder.

## License

zledger is available under the [MIT License](LICENSE).
