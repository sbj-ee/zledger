<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/logo/zledger-logo-dark.svg">
    <img src="assets/logo/zledger-logo.svg" alt="zledger — personal bookkeeping" width="420">
  </picture>
</p>

# zledger

**0.10.2** — encrypted server-mode backups and server rotating snapshots.

zledger is a simple personal ledger for Linux (amd64) and macOS on Apple
Silicon, built with C++20 and Qt 6 Widgets like the other z-apps. It keeps
bank, brokerage, and credit card accounts in one encrypted local file and shows a read-only
summary of every account's value and the grand total. Brokerage values use
live quotes, or prices entered by hand. It is a single-entry ledger: you enter
every transaction by hand, and every amount is exact to the cent.

The visual theme is inspired by Ledger A, the small personal ledger John D.
Rockefeller began in 1855 while working as a teenage clerk.

## Getting started

1. **First run.** zledger asks you to choose a password. There is no default
   password. Later starts ask for that password before any ledger data is shown.
2. **Add an account.** Choose **Account > New Account…** or press Ctrl+Shift+N.
   Enter the name, choose Bank, Brokerage, or Credit Card, enter the starting balance
   (for a credit card, the amount owed on that statement), and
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
   Double-click an entry to edit it. On a bank or credit card account, the **C** column shows
   a blank for an entry that has not cleared, **c** for a cleared entry, and
   **R** for a reconciled entry.
4. **Review changes.** Select an entry and choose **Entry > History…**, or
   right-click it and choose **History…**, to see earlier values.

## Menus

The menu bar has four menus. On macOS, use Cmd where the shortcuts below say
Ctrl.

| Menu | Items |
| --- | --- |
| **Account** | **New Account…** (Ctrl+Shift+N), **Edit Account…** (Ctrl+E), **Delete Account…**, **Settings…**, **Back Up Now**, **Restore from Backup…**, **Reconcile…**, **Reconcile History…**, **Holdings…**, **Deleted Entries…** |
| **Entry** | **New Entry…** (Ctrl+N or Insert), **Edit Entry…**, **Delete Entry…**, **History…** |
| **View** | **Font Size** > **Small**, **Medium**, **Large**; **Increase Font Size**, **Decrease Font Size**, **Reset Font Size**; **Oldest Entry** (Ctrl+Home), **Newest Entry** (Ctrl+End) |
| **Help** | **Check for Updates…**, **Check for Updates at Startup** |

On macOS, **Settings…** appears in the zledger application menu.
**Reconcile…** and **Reconcile History…** are enabled for bank and credit card accounts.
**Holdings…** is enabled when a brokerage account is open. **Edit Entry…**,
**Delete Entry…**, and **History…** are enabled when an entry is selected in an
open register.

The toolbar has **New Account…**, **Summary**, **Refresh Quotes**, **Move Up**,
**Move Down**, and **Lock**. Right-clicking an account in the sidebar or the
Summary offers **Edit Account…** and **Delete Account…**. An account can be
deleted only after its entries have been deleted.

## Credit card accounts

A credit card is a liability: its balance is the **amount owed**. Choose
**Account > New Account…**, select **Credit Card**, enter the **Amount owed**
from a statement as a positive amount, and set **Opening balance date** to that
statement's date. If the statement showed a credit balance (the card was
overpaid), enter the amount owed as a negative number. The same fields appear
under **Account > Edit Account…**. As with every account, the type can be
changed only while the account has no entries.

### Sign conventions

| Entry type | Effect on the amount owed | Register column |
| --- | --- | --- |
| **Charge** | Increases | **Charge** |
| **Fee/Interest** | Increases | **Charge** |
| **Payment** | Decreases | **Payment/Credit** |
| **Refund** | Decreases | **Payment/Credit** |

Enter every card amount as a positive number; the type decides the direction.
The card register shows **Date**, **Type**, **Payee/Description**, **Charge**,
**Payment/Credit**, **C**, **Notes**, and **Balance Owed**. The **C** column
uses the same cleared and reconciled marks as a bank register. Balances appear
as **Owed $1,234.56**. If payments or refunds bring the card below zero, the
balance appears as **Credit $12.34**. Bank accounts keep their own convention:
deposits are positive and withdrawals are negative.

On the **Summary**, each card shows its amount owed. Below the accounts,
**Assets (bank and brokerage)** and **Liabilities (credit cards)** show the two
totals, and **Net worth** is assets minus liabilities. Once the ledger has at
least one credit card, this replaces the plain total.

### Paying a credit card from checking

Record each side by hand, and enter the same unused **Transfer link** number
in both entries to link them:

1. In the checking account, choose **Entry > New Entry…** and enter the
   payment as a negative amount, for example `-500.00`.
2. In the credit card account, choose **Entry > New Entry…**, choose
   **Payment**, and enter `500.00`.

Both the checking balance and the amount owed on the card go down by $500.00,
so net worth does not change. The two entries are still independent: editing,
deleting, or reconciling one does not change the other. You can also record a
card payment without a transfer link.

### Reconciling a credit card

Open the card and choose **Account > Reconcile…**, as for a bank account.
Enter the statement date and the **Statement balance owed**, which is the
positive "new balance" on the card statement. If the statement shows a credit
balance, enter a negative amount. Tick the entries that appear on the
statement. Ticked charges, fees, and interest increase the cleared balance
owed, and ticked payments and refunds decrease it. Choose **Finish** when the
difference is exactly $0.00.

## Editing, deleting, and duplicating entries

Right-click an entry in a bank, brokerage, or credit card register. zledger selects that row
and opens a menu with:

- **Edit Entry…**: the same as double-clicking the entry or choosing
  **Entry > Edit Entry…**.
- **Delete Entry…**: asks for confirmation before removing the entry.
- **Duplicate Entry**: opens a new entry in the same account, dated today and
  filled in from the selected entry. Nothing is saved until you press Save.
  The duplicate starts uncleared and unreconciled and does not copy a bank
  or credit card transfer link.
- **History…**: shows the entry's recorded changes.

The opening-balance row and empty space in the register show no menu. Editing
or deleting a reconciled entry asks for an additional confirmation.

## Entry history and deleted entries

Whenever an entry is edited or deleted, zledger keeps its previous values in
the encrypted ledger, together with the time of the change. The time is stored
in UTC and shown in local time.

- **Entry > History…**, or **History…** in the register's right-click menu,
  lists the selected entry's changes, newest first. Each edit shows the old and
  new value of every changed field, with amounts to the cent. Saving without
  changing anything records nothing.
- **Account > Deleted Entries…** lists the deleted entries of the account that
  is open, or of the account selected on the Summary. It shows each entry's
  date, description, amount, and when it was deleted. For a brokerage entry,
  the amount is its effect on cash. For a credit card entry, it shows the type
  and the amount, for example **Refund $25.54**. Select a deleted entry and choose
  **History…** to see its full history and the values it had when deleted.
  This view is read-only; deleted entries cannot be restored from it.
- Deleted entries leave the register. History and deleted entries are not
  counted in balances, totals, reconcile, or brokerage values.
- Cleared ticks, reconciled marks, and finishing a reconcile are not recorded
  as edits. An edit to a reconciled entry itself is recorded.
- Entries created before 0.8.0 have no earlier history, so History shows
  **No changes recorded.** until they are changed. A duplicated entry is a new
  entry and starts with no history.
- History stays in the ledger even if its account is later deleted.

## Backup and restore

zledger keeps encrypted copies of the ledger. The default folder is
`~/Box/zledger-backups` on Linux, where rclone bisync can copy it to Box. On
macOS it is `~/Library/CloudStorage/Box-Box/zledger-backups` if Box Drive is
present; otherwise zledger uses a local folder in the application data folder
and says so in Settings. To change the folder, choose **Account > Settings…**, type the path or use
**Choose…** next to **Backup folder** in the **Backup** section, and press
**OK**. The same section shows the last backup time and also has a
**Back Up Now** button.
The live ledger is meant to stay in local storage, never in a synced folder;
Settings warns if the live ledger is inside a synced folder.

**A backup can be opened only with the password the ledger had when the backup
was made. If that password is lost, the backup cannot be opened or recovered,
and nobody can reset it.**

- Choose **Account > Back Up Now** to write an encrypted backup immediately.
  The **Backup Saved** dialog shows the backup's file name, folder, and local
  time, with an **Open Folder** button. If the backup fails, the
  **Backup Failed** dialog shows the reason and points to the backup folder
  setting.
- The **Last backup** label at the right of the status bar shows how long ago
  the last successful backup was made, whether manual or automatic, or
  **Last backup: never**. Hover over it for the exact time. Automatic backups
  never open a dialog; if one fails, the status bar shows
  **Last backup failed — see Account > Settings > Backup** until the next
  successful backup.
- zledger backs up automatically when it closes or locks, but only if the
  ledger changed since the last successful backup.
- After sign-in, and once an hour while running, zledger checks whether the
  last backup is more than 24 hours old and, if so, writes a daily backup.
- zledger keeps the newest backup for each of the 30 most recent days that
  have backups and each of the 12 most recent months that have backups.
- **Account > Restore from Backup…** opens a saved `.zledger-backup` file. It asks
  for that backup's password, verifies the file, and shows its date, version,
  number of accounts and entries, and grand total. An older backup is upgraded
  as it is restored. After you choose **Restore**, zledger saves an encrypted
  safety copy of the current ledger next to it, then restores the backup,
  including its entry history. The restored ledger opens with the backup's
  password.

## Moving around a register

Bank, brokerage, and credit card registers stay in date order, like a paper ledger.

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

Reconcile compares a bank or credit card account with a statement, one entry at a time.
Brokerage accounts are not reconciled.

1. Open the bank or credit card account, or select it on the Summary, and choose
   **Account > Reconcile…**. The action is available only for bank and credit card accounts.
2. Enter the **statement date** and the **statement ending balance** from the
   statement. For a credit card, the ending balance is the amount owed.
3. The list shows the account's entries that are not yet reconciled and are
   dated on or before the statement date. Entries dated before the opening
   balance date are left out, because they are not in the balance. Tick each
   entry that appears on the statement as cleared.
4. The dialog shows, exact to the cent:
   - **Starting reconciled balance**: the ending balance of the last finished
     reconcile, or the opening balance if the account has never been
     reconciled.
   - **Cleared balance**: the starting reconciled balance plus the ticked entries.
   - **Statement ending balance**.
   - **Difference**: the statement ending balance minus the cleared balance.
5. **Finish** is available only when the difference is exactly $0.00. Finish
   marks the ticked entries reconciled and adds a row to the account's
   reconcile history. **Close** keeps the cleared ticks but reconciles nothing.

The statement date must be on or after the opening balance date and after the
last reconciled statement date.

Cleared ticks are saved as they are made, so they are kept if you close the
dialog. The **C** column in the bank or credit card register shows the result: blank for not
cleared, **c** for cleared, and **R** for reconciled.

Reconciled entries are protected. Editing or deleting one asks for
confirmation first, because the change can make the account stop matching the
statement it was reconciled against. The Reconciled checkbox in the entry
editor is read-only; only Finish sets it.

**Account > Reconcile History…** lists the finished reconciles for the
selected bank or credit card account, with each statement date, ending balance, and the local
time it was finished. Deleted entries are not offered for reconcile.


## Brokerage holdings and manual prices

Brokerage holdings use market quotes by default. For a bond or a fund in a
retirement account whose ticker you don't know, leave **Symbol** blank in the
brokerage entry and enter a **Holding name**. A holding without a ticker is
always priced by hand.

Open a brokerage account, choose **Account > Holdings…**, select a holding, and
choose **Edit Holding…** to change its name or ticker. Check
**Manual price (skip quote updates)**, then enter the **Manual price per share**
and **Price as of** date and press **Save**. Quote updates then skip the
holding. The account shows "manual" or "manual, as of <date>" next to that
holding's price.
Until a manual price is entered, the holding is valued at its cost per share
and marked "manual, no price yet (at cost)", or shown as price missing if no
cost is known. Uncheck the option to return a holding with a ticker to market
quotes.

Holdings with the same ticker are shared across brokerage accounts, and so are
this setting and the manual price. Name-only holdings with the same name are
treated as the same holding.

After **Refresh Quotes**, the status bar reports
"Quotes refreshed: N updated, M manual (skipped)", for example,
"Quotes refreshed: 2 updated, 3 manual (skipped)", plus the number of failures
if any. Manual holdings are left out of the Summary's "Quotes as of" time.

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

On macOS the updater opens the verified disk image privately, checks that it
contains a newer zledger.app, replaces the installed app in place, and offers
**Restart Now** or **Later**. The previous copy is kept until the new version
starts successfully and is restored if the new version can't be started. If the
install location isn't writable, zledger is running from a disk image or a
temporary (translocated) copy, or the replacement fails, the updater opens the
disk image so zledger.app can be dragged to Applications instead. There is no
build for Intel Macs; on macOS x86_64 the updater says that the release has no
build for macOS x86_64.

### Update signing

zledger has its own minisign key, separate from other apps. The release workflow
publishes a release only when the Linux package, the Apple Silicon package,
the checksums, and the signature are all present. The publish job uses the `MINISIGN_SECRET_KEY` and
`MINISIGN_PASSWORD` secrets from zledger's GitHub `release` environment. The
public key is committed as `packaging/minisign.pub` and embedded in builds.

## Verifying releases

Download the package, `SHA256SUMS`, and `SHA256SUMS.minisig` from the same
release into one folder. zledger has its own minisign key, with key ID
`59D6A54D8885181B`. Public key:

```
RWQbGIWITaXWWcnz2W6iqyrRGwx+y4uw/iq1dYBEqZ7c69bPEE+jWIlB
```

First verify the signature:

```sh
minisign -Vm SHA256SUMS -P RWQbGIWITaXWWcnz2W6iqyrRGwx+y4uw/iq1dYBEqZ7c69bPEE+jWIlB
```

Then check the package checksums on Linux:

```sh
sha256sum -c --ignore-missing SHA256SUMS
```

On macOS, compute the downloaded package's checksum and compare it with the
line for that file in `SHA256SUMS`:

```sh
shasum -a 256 zledger-<version>-Darwin.dmg
grep Darwin SHA256SUMS
```

`SHA256SUMS` lists both the Linux and macOS packages.
`--ignore-missing` checks only the packages you downloaded. If you downloaded
both, run `sha256sum -c SHA256SUMS`. Install only if both the signature and the
checksum verify.

## Security and screens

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
  type, number, description, amount, cleared/reconciled, category, notes and a
  running balance. Brokerage rows show date, type, description, symbol, shares,
  price, cost basis, fees, cash amount, notes and running cash.
- **Quotes.** Latest prices and daily closes come from the same keyless Yahoo
  Finance chart endpoint that EquityTracker uses through yfinance. Prices are
  cached in the database. The Summary shows one line below the Total,
  "Quotes as of <local date/time>", or "Manual prices only" when every open holding is priced by hand,
  or "No quotes yet" when brokerage accounts have no quoted holdings. The line is hidden when there are no brokerage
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

Download `zledger_<version>_amd64.deb` from the
[GitHub releases](https://github.com/sbj-ee/zledger/releases), verify it as
described in [Verifying releases](#verifying-releases), and install it on Debian
or Ubuntu:

```sh
sudo apt install ./zledger_<version>_amd64.deb
```

To install a build from source for your user without administrator privileges:

```sh
cmake --install build --prefix "$HOME/.local"
```

This installs the application, its desktop launcher, and its icons. The
prebuilt icon files are included in the repository; after changing the SVG
artwork, run `python3 scripts/generate-icons.py` (requires `rsvg-convert`) to
regenerate the PNG and macOS ICNS files.

## Installing on macOS

Download `zledger-<version>-Darwin.dmg` from the
[GitHub releases](https://github.com/sbj-ee/zledger/releases), verify it as
described in [Verifying releases](#verifying-releases), and open it.
Drag `zledger.app` to Applications. The DMG includes Qt and libsodium and
requires a Mac with Apple Silicon running macOS 14 or later. There is no Intel
macOS build.

When the release was built with the Apple Developer ID secrets, the DMG and
`zledger.app` are signed with a Developer ID certificate and notarized by
Apple, so the app opens normally. Releases built without those secrets are
ad-hoc signed and not notarized. For such a build, macOS says it cannot verify
the app. Right-click `zledger.app` and choose **Open**, then confirm, or remove
the quarantine attribute:

```sh
xattr -dr com.apple.quarantine /Applications/zledger.app
```

### Apple Developer ID signing (maintainers)

The release workflow signs and notarizes the macOS DMG only when all six
repository secrets below are set. They are repository secrets, not environment
secrets. If any one is missing, the workflow keeps the ad-hoc signed DMG,
prints a warning that the DMG is not notarized, and the release still
succeeds. Once all six are present, a signing, notarization, stapling, or
Gatekeeper check failure fails the release. Pull request CI always builds an
ad-hoc DMG.

| Secret | Format |
| --- | --- |
| `MACOS_CERT_P12_BASE64` | Base64 of a Developer ID Application certificate and its private key, exported as a `.p12` file |
| `MACOS_CERT_PASSWORD` | The password chosen when exporting that `.p12` file |
| `APPLE_TEAM_ID` | The 10-character Apple Developer Team ID |
| `ASC_KEY_ID` | The App Store Connect API key ID |
| `ASC_ISSUER_ID` | The App Store Connect issuer ID (a UUID) |
| `ASC_KEY_P8_BASE64` | Base64 of the downloaded `AuthKey_XXXX.p8` file |

To create them:

1. In the Apple Developer account, create a **Developer ID Application**
   certificate if you do not already have one, and install it in the login
   keychain.
2. In Keychain Access, open **login**, select **My Certificates**, expand the
   Developer ID Application certificate so its private key is included, and
   export it as a `.p12` file with a password. That password is
   `MACOS_CERT_PASSWORD`.
3. Encode the `.p12` file and copy the result:

   ```sh
   base64 -i cert.p12 | pbcopy
   ```

   Save it as `MACOS_CERT_P12_BASE64`.
4. The Team ID is shown under Membership details in the Apple Developer
   account. Save it as `APPLE_TEAM_ID`.
5. In App Store Connect, open **Users and Access > Integrations > App Store
   Connect API**, and create a key with the **Developer** role. Download the
   `AuthKey_XXXX.p8` file. Apple lets you download it only once. The key ID is
   `ASC_KEY_ID`, and the issuer ID on that page is `ASC_ISSUER_ID`.
6. Encode the `.p8` file and save it as `ASC_KEY_P8_BASE64`:

   ```sh
   base64 -i AuthKey_XXXX.p8 | pbcopy
   ```

The workflow imports the certificate into a temporary keychain, signs the
bundled libraries, Qt plugins, frameworks, and the app inside-out with the
hardened runtime, signs the DMG, submits the app and the DMG to Apple's notary
service, staples the tickets, and checks the result with `stapler` and
`spctl` before publishing. It then deletes the temporary keychain and the
decoded key files. The minisign signature on `SHA256SUMS` is unchanged, and
the checksums are computed after stapling, so they match the published DMG.

## Continuous integration

Every pull request and every push to `main` runs the version consistency check,
the Linux and Linux ASan + UBSan builds, and the macOS build on Apple Silicon
(`macos-15`). Pull requests also check that the version was increased.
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

## Comparing ledgers with zledger-diff

`zledger-diff` compares encrypted ledger files without changing them, for
example copies of the ledger from two computers. It is installed as
`/usr/bin/zledger-diff` on Linux and is inside the app bundle on macOS, at
`zledger.app/Contents/MacOS/zledger-diff`.

```sh
zledger-diff --base first-copy/zledger.sqlite --other second-copy/zledger.sqlite
```

It asks for the password with the typing hidden. One password is reused for
every file that has the same encryption salt; a file with a different salt
gets its own prompt. `--other` can be repeated to compare more ledgers with
the base. For each ledger, the output lists, grouped by table, the rows that
exist only in the base, the rows that exist only in the other ledger, and the
rows with the same id but different fields, shown field by field with amounts
in dollars and cents. Entry history rows are matched by content. A warning
marks an id that matches in both ledgers but whose rows look unrelated.
`--json` prints the same result as JSON.

The exit status is 0 when the ledgers are identical, 1 when there are
differences, and 2 on an error, such as a wrong password. The tool never
opens the original files for writing and never writes a plain copy of a
ledger to disk. Compare copies rather than the live ledger, and keep zledger
closed while you copy it.

## Data location

The encrypted ledger is stored in `zledger.sqlite` under the platform's
application data folder (`$HOME/.local/share/zledger/` by default on Linux).
Use `--database path/to/ledger.sqlite` to open a ledger elsewhere.
Amounts are stored as integer cents, never floating point. The font size
preference is stored in `zledger/settings.ini` in the user's configuration
folder.

This version uses schema 6. Before upgrading an existing ledger, zledger saves
an encrypted copy of the previous file next to it, named after the schema it is
upgrading from: a schema 5 ledger is saved as
`zledger.sqlite.pre-schema-5.bak`. If that file already exists, zledger keeps it
and adds a UTC timestamp to the new copy's name, for example
`zledger.sqlite.pre-schema-5-20261230T215400Z.bak`.

See [CHANGELOG.md](CHANGELOG.md) for the changes in each version and
[docs/DESIGN.md](docs/DESIGN.md) for the design.

## License

zledger is available under the [MIT License](LICENSE).

### Fonts

zledger bundles **zledger Figures**, a renamed, modified copy of EB Garamond 12
(Regular and Italic) by Georg A. Duffner and contributors, with lining, tabular
figures. Copyright 2010–2013, Georg A. Duffner
(<http://www.georgduffner.at/ebgaramond/>), 2013 Siva Kalyan. The fonts are
licensed under the [SIL Open Font License 1.1](assets/fonts/OFL.txt), not under
zledger's MIT License. The font files and this license are included in the Linux
and macOS packages.
