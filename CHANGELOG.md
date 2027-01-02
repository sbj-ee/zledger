# Changelog

All notable changes to zledger are documented here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and the project uses
[Semantic Versioning](https://semver.org/).

## [0.10.2] — 2027-01-02

### Added

- `GET /v1/backup` on `zledgerd`: takes a consistent SQLite online-backup
  snapshot of the server ledger, encrypts it with the ledger key in the
  standard `.zledger-backup` (`ZLBACK01`) format, and returns it over the
  authenticated API.
- `zledger-backup.service` and `zledger-backup.timer` in the `zledger-server`
  package to trigger daily rotating encrypted snapshots in
  `/var/lib/zledger/backups` (mode `0700`, owned by `zledger`, keeping 30
  daily and 12 monthly backups). `zledgerd` also handles `SIGUSR1` to write
  a snapshot on demand.

### Fixed

- In server mode, **Back Up Now** and automatic backups (on close, on lock,
  and daily) now fetch an encrypted snapshot from `GET /v1/backup` and write
  it to the client's backup folder with the same naming and retention as local
  mode, instead of failing with "The ledger is not open. Sign in and try again."
  When the server is unreachable, zledger shows a clear connection error.
- `zledgerd` now stores its own rotating snapshots in `/var/lib/zledger/backups`
  (mode `0700`) and checks the newest snapshot in that directory for its
  built-in daily backup schedule instead of reading the ledger's
  `backup_last_utc` setting.

## [0.10.1] — 2027-01-01

### Changed

- On macOS, the updater replaces zledger.app in place from the verified disk
  image and offers to restart. The previous copy is kept until the new version
  launches. If the app can't be replaced, the updater opens the disk image for
  a manual install, as before.

## [0.10.0] — 2027-01-01

### Added

- Schema 7: every account, entry, transfer, and holding has a row version
  that starts at 1 and goes up by one on each update, for optimistic
  concurrency in the shared server. Entry history records the device that
  made a change.
- `zledgerd`, the shared ledger server: JSON API under `/v1`
  on `127.0.0.1:8789` behind `tailscale serve`, pairing with a one-time code
  and the ledger password, per-device tokens that `zledgerd revoke` can
  revoke, the Tailscale login check, `If-Match` version checks with `409`
  conflicts, long-poll changes, server-side reconcile, backups, and unlock
  from an encrypted systemd credential by default, with client unlock as the fallback.
- A separate `zledger-server` .deb, published with each signed release, with
  a hardened systemd unit and a backup copy timer. See `docs/server.md`.

- Client server mode: explicit commands with `If-Match`, long-poll updates,
  pairing with two-factor authentication, and an encrypted read-only offline
  cache.

## [0.9.5] — 2027-01-01

### Fixed

- Money columns are sized for the wider of the text font and the lining-figures
  money font. In 0.9.4 they were sized for the money font only, so on macOS,
  where money in Georgia is drawn in Times New Roman, a column could be too
  narrow for the padding around an amount. Registers, reconcile lists, entry
  history, deleted entries, and the holdings list all use this sizing.

## [0.9.4] — 2027-01-01

### Changed

- Money amounts in the summary, totals, registers, and dialogs use lining,
  tabular figures. Qt 6.7 and newer enable the OpenType lnum and tnum
  features. Older Qt uses the bundled EB Garamond-derived zledger Figures
  font; fonts without lining figures, such as Georgia, use a lining serif for
  money only.
- The Net worth line is larger and darker for readability.

## [0.9.3] — 2027-01-01

### Added

- `zledger-diff`, a headless command-line tool that compares two or more
  encrypted ledgers and lists the accounts, entries, transfers, holdings,
  reconcile history, and entry history that differ. It copies each input into
  a private temporary directory and decrypts the copy in memory, so the
  original files are never changed: no lock file, no pre-upgrade backup, and
  no rewrite. Older schemas are migrated in the in-memory copy only. It is
  installed as `/usr/bin/zledger-diff` on Linux and as
  `zledger.app/Contents/MacOS/zledger-diff` on macOS, signed with the app.

## [0.9.2] — 2026-12-31

0.9.1 was never published: its release failed the macOS bundle check after the
app and DMG were successfully notarized. 0.9.2 is the first notarized release
and includes all the changes from 0.9.1.

### Fixed

- The macOS bundle check now allows `Contents/CodeResources`, a regular file
  that holds the stapled notarization ticket, while still rejecting other
  unexpected entries.

## [0.9.1] — 2026-12-31

### Changed

- The macOS release workflow signs the DMG with a Developer ID certificate and
  notarizes it when the six Apple repository secrets are set. Without those
  secrets, the DMG stays ad-hoc signed, as before, and the workflow warns that
  it is not notarized. The minisign signature on `SHA256SUMS` is unchanged.

## [0.9.0] — 2026-12-31

### Added

- Credit Card accounts, alongside Bank and Brokerage. The balance is the amount
  owed: charges, fees, and interest increase it, and payments and refunds
  decrease it. A payment from checking can be linked to the card payment with
  the existing transfer link.
- The Summary shows assets and credit card liabilities, and net worth subtracts
  the liabilities.
- Statement reconciliation, edit history, Deleted Entries, and the register
  right-click menu for credit card entries.
- Schema 6 allows credit card accounts. Before upgrading an existing ledger,
  zledger saves an encrypted copy as `<ledger>.pre-schema-<old version>.bak`.
  Existing bank and brokerage accounts are unchanged.

## [0.8.0] — 2026-12-30

### Added

- Entry edit history for bank and brokerage entries. Editing or deleting an
  entry keeps its prior values, with the time and the type of change, inside
  the encrypted ledger.
- **Entry > History…** and **History…** in the register's right-click menu show
  an entry's changes, newest first, with the old and new value of each changed
  field.
- **Account > Deleted Entries…** lists the selected account's deleted entries.
  This view is read-only.
- Schema 5 adds the append-only `entry_history` table. Before upgrading an
  existing ledger, zledger saves an encrypted copy as
  `<ledger>.pre-schema-<old version>.bak`.

### Changed

- If a pre-upgrade backup with the same name already exists, zledger adds a
  UTC timestamp to the new backup's name and keeps the existing one.
- The README was checked against the current app and now lists every menu.

## [0.7.1] — 2026-12-30

### Added

- Right-clicking an entry in the bank or brokerage register selects that entry
  and opens a menu with **Edit Entry…**, **Delete Entry…**, and **Duplicate
  Entry**. Delete asks for the same confirmation as before, including the
  warning for reconciled entries.
- **Duplicate Entry** opens a new entry dated today, filled in from the selected
  entry. It starts uncleared and unreconciled, without the original transfer
  link, and is saved only when you press Save.

## [0.7.0] — 2026-12-30

### Added

- **Account > Holdings…** sets a brokerage holding to **Manual price (skip
  quote updates)**. Enter a price per share and the date it applies to. The
  holdings list marks manual prices and shows that date.
- Brokerage holdings can have only a name, for bonds and retirement funds
  without a known ticker. Such holdings are always priced by hand.
- Refresh Quotes reports how many quotes were updated, how many manual holdings
  were skipped, and any failures. The Summary "Quotes as of" line considers
  only holdings that use market quotes.
- Ledger schema 4 stores holdings separately. Existing holdings keep automatic
  quote updates.

## [0.6.2] — 2026-12-30

### Added

- **Account > Back Up Now** shows a confirmation with the backup file name,
  folder and local time, and an **Open Folder** button, plus a brief status-bar
  message.
- The status bar permanently shows the time of the last successful backup,
  updated after manual and automatic backups. Automatic backup failures appear
  there as a non-modal warning.

### Fixed

- Failed manual backups explain the cause, such as a missing or unwritable
  folder, a full disk, a folder refused because it holds the live ledger, or an
  encryption failure.

## [0.6.1] — 2026-12-30

### Fixed

- Linux updates now install the verified `.deb` with `pkexec` and `apt-get`,
  which shows the desktop's polkit authorization prompt, and then offer to
  restart zledger. Previously the package was handed to the default application,
  which could open a software store without installing it. If `pkexec` is
  unavailable, authorization is canceled or denied, or installation fails,
  zledger shows the manual install command and the saved package location.

## [0.6.0] — 2026-12-30

### Added

- Smart scrolling in bank and brokerage registers. The first time an account
  is opened in a session, the register selects the newest entry at the bottom
  and shows its running balance. Returning to the account restores its scroll
  position and selection.
- Adding or editing an entry selects that entry and brings it into view, even
  when a changed date moves it.
- **Ctrl+Home** (oldest entry on or after the opening balance date) and
  **Ctrl+End** (newest entry), also available in the **View** menu.

## [0.5.0] — 2026-12-29

### Added

- Bank account reconcile. **Account > Reconcile…** asks for the statement date
  and statement ending balance, lists the account's not-yet-reconciled entries
  on or before the statement date, and lets each one be ticked as cleared.
- The reconcile dialog shows the starting reconciled balance, cleared balance,
  statement ending balance, and difference, exact to the cent. **Finish** is
  available only when the difference is $0.00, and only when the statement
  date is on or after the opening balance date and after the last reconciled
  statement. Finish marks the ticked entries reconciled and records the
  statement date, ending balance, and finished time.
- **Account > Reconcile History…** lists the finished reconciles for a bank
  account.
- Schema 3 adds the per-account reconcile history table. Cleared and
  reconciled were already separate flags. The encrypted pre-upgrade copy is
  saved as `<ledger>.pre-schema-2.bak`.

### Changed

- The bank register shows one **C** marker column instead of the Cleared and
  Reconciled checkboxes: blank for not cleared, **c** for cleared, and **R**
  for reconciled. Cleared ticks are made in the reconcile dialog or the entry
  editor.
- Editing or deleting a reconciled entry asks for confirmation that explains
  the risk. The Reconciled checkbox in the entry editor is read-only, so only
  finishing a reconcile marks an entry reconciled.
- Cleared ticks made in the reconcile dialog are saved as they are made, so
  closing the dialog keeps them without reconciling anything.

## [0.4.0] — 2026-12-29

### Added

- Encrypted backup and restore. Backups are timestamped copies made from a
  consistent in-memory snapshot and written atomically to a configurable
  folder: `~/Box/zledger-backups` on Linux, the Box Drive folder on macOS if
  present, or local application data otherwise.
- **Account > Back Up Now** and **Account > Restore from Backup…**, and a
  Backup section in **Account > Settings…**.
- Automatic backups on close and on idle lock, only if the ledger changed since
  the last successful backup, and a daily backup when the last one is more
  than 24 hours old.
- Retention keeps the newest backup for each of the 30 most recent days with
  backups and each of the 12 most recent months with backups.
- Restore verifies the backup in memory, shows a summary, asks for
  confirmation, and saves an encrypted safety copy of the current ledger before
  replacing it.

## [0.3.6] — 2026-12-29

Based on the updater cleanup from [#11](https://github.com/sbj-ee/zledger/pull/11).

### Fixed

- Updater cleanup keeps verified update packages, marked with
  `.zledger-keep`, so the user can still install them later. Older kept
  packages are removed only after a newer verified package has been saved.
- Updater cleanup never follows or removes symlinks and deletes only update
  directories directly inside the temporary directory.
- `Updater::setTargetForTests()` now sets `m_targetSet` so the update dialog
  uses the overridden target in tests.

### Added

- The status bar shows a countdown to the idle lock. During the last 60
  seconds, a non-modal banner offers **Stay Unlocked**.
- **Account > Settings… > Security** sets the idle lock to 5, 15 (default), 30
  or 60 minutes, saved in the encrypted ledger. Auto-lock can no longer be
  disabled; a previously stored 0 now uses 15 minutes.
- Stale unverified `zledger-update-*` temporary directories older than 24 hours
  are cleaned up at startup and before a download.

### Removed

- Removed unreachable skipped-version branch in `Updater::onCheckFinished()`,
  unused `UpdateDownloader::m_targetSet`, and unused `YahooChartProvider::m_nam`.

## [0.3.5] — 2026-12-29

### Fixed

- `QuoteService::heldSymbols()` now computes open holdings per account using
  `positions()` and `entriesFromOpening()`, so stock splits and cross-account
  activity no longer drop open symbols from quote refreshes.
- Locking or closing the main window now cancels an in-flight quote request
  instead of blocking up to the 15-second network timeout.
- The Summary `"No quotes yet"` tooltip now includes refresh failure details
  when holdings have never received a market quote.
- The macOS app bundle's Info.plist now contains the app name, bundle
  identifier, and version, and the bundle check fails if these are missing.

### Changed

- Brokerage entry editor clarifies `Cost basis`, `Fees`, and `Cash amount`
  with dynamic labels and tooltips matching valuation math (for example,
  `Cost basis (pre-fee)` on buys and `Proceeds (pre-fee)` on sells).

### Added

- First-run setup warns that there is no way to recover the ledger if the
  password is forgotten.

## [0.3.4] — 2026-12-29

### Fixed

- On Linux, the menu bar stays in the window instead of being exported to a
  desktop global menu that some panels do not display. macOS keeps its native
  menu bar.
- The toolbar can no longer be hidden from a right-click menu. It is not
  movable or floatable.

### Changed

- The Summary quotes line is hidden only when there are no brokerage accounts.
  If there are brokerage accounts but no quoted holdings, it reads "No quotes
  yet" in the muted style. Otherwise it reads "Quotes as of <time>" and turns
  red when quotes are stale.

## [0.3.3] — 2026-12-29

### Added

- Opening balance date for each account, editable in New Account and Edit
  Account. Registers show a fixed opening row. Entries before that date are
  saved with a warning, shown above the opening row, and excluded from running
  balances, holdings, and account values. Existing ledgers migrate to schema 2
  after an encrypted backup is written next to the ledger.
- **View > Font Size** with Small, Medium (default), and Large. Ctrl+= or Ctrl++
  increases the size, Ctrl+- decreases it, and Ctrl+0 resets it (Cmd on macOS).
  The choice is saved between launches.

### Changed

- The Summary no longer has a Quotes column. A single "Quotes as of" line below
  the Total shows when the newest quote is from and turns red when quotes are
  stale. Each brokerage account shows the price, time, and freshness of every
  holding.

## [0.3.2] — 2026-12-29

### Fixed

- The macOS bundle check inspects the expected architecture slice with
  `otool -L -arch`, confirms with `lipo` that every binary contains that slice,
  and ignores the per-slice header lines `otool` prints for universal binaries.
  The 0.3.1 release stopped at the release gate because those lines were read
  as external links. That release published nothing.

### Changed

- Intel macOS builds were dropped. zledger now ships a Linux amd64 `.deb` and an
  Apple Silicon `.dmg`. The updater tells users on macOS x86_64 that there is no
  build for macOS x86_64.
- CI and the release workflow use the same gate script,
  `scripts/release-asset-gate.sh`. A release contains exactly four assets:
  the `.deb`, the arm64 `.dmg`, `SHA256SUMS`, and `SHA256SUMS.minisig`.
- `docs/DESIGN.md` records the guiding principle, goals, non-goals, and roadmap.

### Added

- A test with saved universal-binary `otool` output runs on Linux and macOS.

## [0.3.1] — 2026-12-28

### Fixed

- The macOS DMGs for Apple Silicon and Intel now contain a self-contained
  `zledger.app`. `cpack -G DragNDrop` runs `macdeployqt` on the staged app, as
  zwriter does, so the Qt frameworks, the platform and SQLite plugins, and
  libsodium are bundled. Install names and rpaths are rewritten to
  `@executable_path/../Frameworks`, and the app is ad-hoc signed. The 0.3.0
  DMGs held only the binary, `Info.plist`, and the icon, and linked Homebrew
  Qt and libsodium, so they would not launch on a Mac without Homebrew.
- The macOS bundles keep only the SQLite driver and drop the other SQL drivers,
  which depend on external database libraries. The app is signed once, after
  all changes to the bundle.
- The macOS bundle copies any Qt framework that macdeployqt misses with
  Homebrew's split Qt packages, and removes dangling symlinks before signing.
- macOS bundles copy the actual plugin and library files instead of Homebrew
  symlinks. The bundle check fails on any plugin or framework symlink that
  points outside the app.
- The macOS DMGs no longer show a license-agreement prompt when mounted, as
  with zwriter.
- The macOS Intel DMG bundles the rebuilt SQLite driver, and a check confirms
  the bundled driver is that rebuilt one.

### Changed

- Both macOS CI jobs and both macOS release jobs mount the DMG and run
  `scripts/check-macos-dmg.sh`: a minimum size of 10 MiB, the bundle check in
  `scripts/check-macos-bundle.sh`, the signature, and a `--version` smoke
  launch of the bundled binary.
- The release workflow's "Check release assets" gate now runs on `macos-15`
  and checks the contents of both DMGs the same way before publishing.

## [0.3.0] — 2026-12-28

### Added

- Help > Check for Updates… checks the latest zledger release on GitHub.
  The startup check is on by default, matching zwriter, and can be turned off
  from the Help menu.
- The updater selects the Linux amd64 `.deb`, the macOS arm64 DMG, or the
  macOS Intel DMG, verifies the minisign signature and SHA256, and refuses to
  install when no signing key is configured or the matching package is missing.
- The release workflow builds Linux amd64, macOS arm64, and macOS Intel, and
  checks that every expected asset is present before publishing.
- Release signing uses a minisign key dedicated to zledger (key ID `59D6A54D8885181B`),
  stored in the GitHub `release` environment. The public key is embedded in
  builds, and the secret key is never printed.

### Changed

- CI runs on every pull request and push to `main` for both macOS Apple Silicon
  and macOS Intel, building and testing each and packaging a DMG.

### Fixed

- The macOS Intel build uses a Qt SQLite driver linked to the shared system
  SQLite, preventing crashes when creating, saving, or opening encrypted ledgers.

## [0.2.0] — 2026-12-28

### Added

- Add, edit, and delete accounts from the Account menu and the toolbar.
  New Account uses Ctrl+Shift+N. New accounts are placed at the end of the
  user-set order.
- Edit Account is available from Account > Edit Account… (Ctrl+E), the
  right-click menu in the sidebar and summary, a double-click on a summary
  row, and the Edit Account… button on each account screen. The name and
  starting balance can be changed at any time, and balances update
  immediately. The type is locked while the account has entries.
- Deleting an account asks for confirmation and is blocked while the account
  has entries.
- Add, edit, and delete bank and brokerage entries, including the adopted
  extra fields. Ctrl+N or Insert opens a new entry with today's date. Enter
  saves and starts the next entry, and Esc cancels. Deleting an entry asks
  for confirmation.
- Separate Cleared and Reconciled checkboxes in the bank register, saved when
  toggled.
- Leaving the brokerage symbol field or saving an entry fetches a quote in the background
  and updates holdings and the summary. If the quote is unavailable, the last
  known price is kept.
- An empty summary says: No accounts yet. Add one with Account > New Account.

### Changed

- The manual CI command in the README now uses `--ref main`.

## [0.1.0] — Unreleased

### Added

- Initial scaffold: C++20 / Qt 6 Widgets desktop app with a sign-in gate.
- First-run setup creates the single user (no default credentials); argon2id
  password hashing via libsodium; failed sign-in lockout with exponential
  backoff persisted in SQLite; explicit Lock and idle-timeout auto-lock
  (default 15 minutes); optional TOTP (RFC 6238), off by default.
- Read-only Summary screen listing each account's value and the grand total,
  with one page per account; bank and brokerage pages use different colors.
- SQLite storage (schema version 1) with integer cents, 1e-4 prices and 1e-6
  share quantities.
- QuoteProvider interface, a fake provider for tests, and a Yahoo Finance
  chart provider (the keyless source EquityTracker uses through yfinance),
  with an on-disk quote cache, daily price history, forward-fill of missing
  quotes, mid-history gap backfill, and offline fallback marked "stale as of".
- Classic bookkeeping visual theme inspired by Ledger A: cream paper, ruled
  lines, serif font, red ink for negative amounts, and muted account-type
  accents, applied to all screens and sign-in dialogs.
- Encrypted storage: the whole database is encrypted with libsodium
  XChaCha20-Poly1305, keyed from the sign-in password with argon2id, kept in
  memory while unlocked, and written atomically on save and on lock. Changing
  the password re-encrypts the file.
- User-set account order with Move Up and Move Down toolbar actions.
- MIT License.
- Ledger A-themed bound-ledger logo and application icon, with simplified
  small sizes, Linux desktop integration, and a macOS bundle icon.
- Design document: docs/DESIGN.md.

### Changed

- macOS arm64 CI now runs only when started manually with workflow_dispatch.

### Fixed

- Build with GCC and Qt 6.4 by replacing a Qt 6.5-only UTC enum and declaring
  the 128-bit integer type used for fixed-point calculations in one place.

- Handle libsodium initialization failure when generating two-factor secrets,
  and make the ink rendering test tolerate antialiased fonts on Linux CI.

### Decided

- Yahoo Finance chart endpoint for quotes, encryption at rest, Qt desktop app,
  optional two-factor codes off by default, and retention of the extra fields
  and separate cleared/reconciled flags (see docs/DESIGN.md).
- CI workflows (version checks, Linux amd64, ASan + UBSan, macOS arm64) and a
  release workflow with minisign-signed checksums. Nothing is released yet.
