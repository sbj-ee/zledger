# zledger design

## Guiding principle

**When in doubt, think like John D. Rockefeller**: exact to the cent, every
entry written and reviewed by hand, keep only what earns its place.

## Goals

"The idea is to become very familiar with all the numbers in the ledger."
Favor deliberate manual entry and clear visibility of every number over
automation. There is no automatic categorizing or bulk processing that changes
entries without the user looking at them. Reconciling should make the user look
at each line.

## Non-goals

"It's not a double entry system or anything like that — it is a simple ledger."
zledger is single-entry only: no chart of accounts, no journals, and no required
balancing. The optional transfer number is just a reference, not an enforced
paired posting.

## Roadmap

1. **0.4.0:** encrypted backup and restore (done). CSV export was dropped.
2. **0.5.0:** reconcile (done for bank accounts).
3. **0.6.0:** smart register scrolling.

Importing entries (CSV or OFX) is not on the roadmap; Stephen decided it is not
needed.


Version 0.6.2. Status of each item: **Spec** is from Stephen's
sketch, **Decided** is a later decision by Stephen, **Proposal** is a
suggestion (from Chief of Staff or this design) that Stephen has not confirmed.

## Decisions

Decided by Stephen on December 28, 2026:

1. **Quotes:** keep the Yahoo Finance chart endpoint. It needs no API key.
2. **Encryption:** encrypt the database at rest now (implemented; see Authentication).
3. **Platform:** zledger is a Qt desktop app, not a self-hosted web app.
4. **Two-factor codes:** optional and off by default.
5. **Account order:** the summary lists accounts in a user-set order, stored in
   `accounts.sort_order`, with Move Up and Move Down actions.
6. **Fields and colors:** keep the extra fields originally proposed by Chief of
   Staff (bank category, running balance and linked transfers; brokerage price
   per share, fees, cash amount and additional transaction types). Keep
   cleared and reconciled as two separate flags. Bank blue and brokerage
   green are accents within the Ledger A theme.
7. **Repository:** zledger will be a public repository so that GitHub Actions
   CI runs. Licensed under the MIT License.

## Screens

- **Summary (main screen, Spec).** Read-only list of every account with its
  current value, plus the grand total. The table values are read-only: the table
  has editing disabled and every cell is non-editable. Double-clicking an account
  row opens the Edit Account dialog.
- **Account order (Decided).** The summary and sidebar list accounts by
  `accounts.sort_order`; select an account and use **Move Up** or **Move Down**.
  These actions change only the display order.
- **Account screens (Spec).** One page per account, reached from the sidebar.
  Each account is a bank or brokerage account, and the two types use
  different colors (Spec). The scaffold uses muted blue accents for bank and
  muted green accents for brokerage.
- **Bank account (Spec).** Name and starting balance. Entries: date, type,
  number, description, amount, cleared/reconciled, notes.
- **Brokerage account (Spec).** Name and starting balance. Entries: date,
  type (buy/sell/div), description, symbol, shares, cost basis, notes.
- **Brokerage values on the summary use live quotes (Decided).** The Summary
  has three columns: Account, Type, and Value. Below the Total, one line reads
  "Quotes as of <local date/time>" for the newest market price among open
  brokerage holdings. The line is hidden only when the ledger has no brokerage
  accounts. If there are brokerage accounts but no holding has a market quote,
  the line reads "No quotes yet" in the muted style. See Live quotes for the
  staleness rule.
- **Font size (Decided).** View > Font Size offers Small (9 pt), Medium
  (11 pt, default), and Large (14 pt). One scale factor in `app/Theme.cpp`
  sets the application font, theme padding, layout margins, table columns, and
  row height. Table rows and the ruled ledger lines use the same row height.
  The preference is stored with QSettings and loaded before the first window
  opens.

## Visual theme

The look is inspired by Ledger A, the personal ledger John D. Rockefeller began
in 1855 as a young clerk in Cleveland
([Rockefeller Archive Center](https://www.empireadc.org/search/catalog/nnttr_fa002_3894cc5f1f1c5df8d93faa8c71574847)).
A central theme (\`app/Theme.cpp\`) applies cream paper, a serif font chosen from
a fallback chain of installed fonts (no font is bundled), faint ruled table
lines and a faint red margin rule to the summary, account pages, and the
sign-in and setup dialogs. A table delegate draws negative amounts in red ink
and positive amounts in black ink. Muted blue (bank) and muted green
(brokerage) appear only as accents: header bands and side stripes.

The application icon (`assets/icons/zledger.svg`) is a blue cloth-bound ledger
with cream pages, black and red ink entries, and a red ribbon bookmark.
Simplified pixel-aligned versions are used at 16, 24, and 32 pixels. The
README wordmark is in `assets/logo/`, with its lettering stored as outlines.

## Stack

The z-app family stack: C++20, Qt 6 Widgets, CMake + Ninja, Qt Test run by
ctest with `QT_QPA_PLATFORM=offscreen`, libsodium (already used by ztodo and
zterminal). The version lives in `project(zledger VERSION ...)` and the
`VERSION` file; `scripts/check-version.sh` and
`scripts/check-version-increase.sh` follow zterminal. CI mirrors the family:
version consistency, version increase on pull requests, Linux amd64,
ASan + UBSan, and macOS arm64. The release workflow builds the .deb and .dmg and
signs `SHA256SUMS` with minisign. The first-release signing key exists.

Targets: Linux amd64 and macOS on Apple Silicon. There is no Intel macOS build.

## Storage

The ledger is one encrypted local file (`zledger.sqlite` in the application
data folder). SQLite runs entirely in memory through Qt SQL's QSQLITE driver. The schema version is kept in
`PRAGMA user_version`, and migrations run in a transaction on open.

- Money is integer **cents**; prices are integer **ten-thousandths** (1e-4,
  like EquityTracker's 4-decimal closes); share quantities are integer
  **millionths** (1e-6) for fractional shares. No floating point is stored.
- Tables: `accounts`, `bank_entries`, `brokerage_entries`, `transfers`
  (Decided), `quotes` (last quote per symbol), `price_history` (daily
  closes, unique symbol + date), `price_gap_checks`, `settings`,
  `auth_user`, `auth_lockout`, `reconcile_history`, `securities`,
  `entry_history`.

Amounts in bank entries are signed (deposits positive, payments negative).

Before upgrading a ledger, zledger copies the original encrypted file to
`<ledger>.pre-schema-<old version>.bak`, named after the schema it is migrating
from. A schema 4 to schema 5 upgrade writes `<ledger>.pre-schema-4.bak`. If that
name exists, the new copy is
`<ledger>.pre-schema-<old version>-<UTC timestamp>.bak`, with a further number
if needed. Backup files are created without replacing existing files.

## Backup and restore (0.4.0)

Backups are copies only. Each backup takes a consistent snapshot of the
in-memory ledger with SQLite's online backup API, into a temporary in-memory
database. The snapshot is serialized and encrypted in memory with the ledger's
current Argon2id password-derived key and libsodium
`crypto_secretstream_xchacha20poly1305`. No plaintext is written to disk.
The ciphertext is written with `QSaveFile` (a temporary file, then a rename),
readable only by the owner.

### File format

| Part | Contents |
|---|---|
| 8 bytes | magic `ZLBACK01` |
| 4 bytes | backup format version (1) |
| 4 bytes | ledger schema version |
| 8 bytes | created-at, Unix seconds UTC |
| 2 bytes + n | app version length and app version (UTF-8) |
| 8 + 8 bytes | Argon2id operations and memory limits |
| 16 bytes | Argon2id salt |
| 24 bytes | secretstream header |
| rest | secretstream of the SQLite image, in one final chunk |

Integers are big-endian. The unencrypted header up to the secretstream header
is authenticated as additional data, so changing any of it makes decryption
fail.

Files are named `zledger-YYYYMMDD-HHMMSS-mmm.zledger-backup` in local time, with
milliseconds. Only if that exact name already exists does zledger add `-2`,
`-3`, and so on. Pruning orders backups by the timestamp and then the numeric
collision suffix parsed from the name.

### Folder

- Linux default: `~/Box/zledger-backups`, which rclone bisync can sync to Box.
- macOS default: `~/Library/CloudStorage/Box-Box/zledger-backups` if Box Drive
  is present. Otherwise backups go to `backups` in the local application data
  folder, and Settings explains this.
- The folder is created when needed. The chosen folder, the last backup time,
  and a fingerprint of the last backed-up ledger are stored in the encrypted
  ledger's settings table. These are shown under **Account > Settings… > Backup**.

The live ledger must never sit in a synced folder. zledger refuses a backup
folder that is the live ledger's folder or contains it, after resolving
symlinks. Settings warns if the live ledger is under `~/Box` or
`~/Library/CloudStorage`.

### When backups run

- **Back Up Now** (**Account > Back Up Now**, or the button in Settings)
  always writes a backup.
- **Close and idle lock:** zledger backs up on a normal quit and when it locks,
  including an idle lock followed by quitting from the sign-in screen, only if
  the ledger changed since the last successful backup. Each successful backup
  stores a fingerprint of the ledger contents with the last-backup record.
  The fingerprint ignores the backup bookkeeping settings themselves and
  persists across restarts. If nothing changed, zledger skips quietly.
- **Daily:** after sign-in and once an hour while running, zledger checks the
  last backup time. It writes a daily backup only if there is none or the last
  one is more than 24 hours old. The hourly timer is only a check.

### Retention

Keep the union of:

1. the newest backup for each of the 30 most recent distinct days that have
   backups, and
2. the newest backup for each of the 12 most recent distinct months that have
   backups.

A file that is both the newest of its day and the newest of its month is kept
once. With enough history this keeps between 30 and 41 files: the newest
backup of the most recent day is also the newest of its month. For example,
with backups every day through June 15, 2027, the daily copies run from May 17
through June 15. June 15 and May 31 are the monthly copies for June and May,
so the monthly rule adds 10 files (April 2027 back to July 2026), for 40 in
all.

Pruning runs after a successful backup. It removes only regular files directly
in the backup folder whose names exactly match the backup naming pattern.
Symlinks, directories, and other files are never removed.

### Restore

**Account > Restore from Backup…** asks for the selected backup's password,
which may differ from the current one. zledger decrypts and verifies the whole
file in memory, checks the schema, and shows the created date, app version,
schema version, account and entry counts, and grand total. Older schemas are
migrated in memory. A backup with a newer schema is rejected with a message to
update zledger. Nothing changes until the user confirms.

After confirmation, zledger saves the current ledger and writes an encrypted
safety copy next to the live database as
`<db>.pre-restore-YYYYMMDD-HHMMSS.bak`. Safety copies are never overwritten or
pruned. Only then does zledger atomically replace the live file and reopen it
with the backup's password. The window rebuilds and shows the Summary. A wrong
password or a corrupt or truncated file fails cleanly and changes nothing.

Settings, the restore dialogs, and the README all state that a backup cannot
be opened or recovered without its password, and that nobody can reset it.

### Comparison with ztodo

ztodo keeps its live data in the Box folder itself, as per-device append-only
logs, and has no separate backup feature, timestamped backup names, or backup
retention. zledger follows ztodo in writing to an ordinary folder that the
user's sync client (rclone bisync on Linux, Box Drive on macOS) copies to Box,
in finding Box at `~/Box` on Linux and `~/Library/CloudStorage/Box-Box` on
macOS, in using a dedicated subfolder, and in writing files
atomically with `QSaveFile`.

Differences:

- zledger puts only encrypted copies in Box; its live ledger stays local.
- zledger uses timestamped, individually named files with daily and monthly
  retention, whereas ztodo compacts its own logs.
- ztodo also falls back to `~/box` on Linux and to `~/Box` or `~/Box Sync` on
  macOS. zledger keeps the Linux default at `~/Box/zledger-backups` and falls
  back to local application data on macOS.
- ztodo stores its folder setting in the application's configuration;
  zledger stores backup settings inside the encrypted ledger.

## Valuation

- Bank value = starting balance + sum of entry amounts.
- Brokerage value = cash + sum over open positions of shares x current price.
  Cash = starting balance plus the cash effect of each entry.
- Positions use average cost.

### Opening balance date (Decided)

Every account has an opening balance date: the date of the statement balance
entered as its starting balance. For a brokerage account, the starting balance
is opening cash. New accounts default to today, and the date can always be
edited.

The register has a fixed "Opening balance, <date>" row. Running balances start
from it. Only entries dated on or after the opening balance date count toward
running balances, bank value, brokerage cash, holdings, cost basis, and the
Summary. Entries dated before it are saved with a non-blocking warning and
remain visible above the opening row, marked with a warning icon and "Not in
balance". The tooltip and warning explain that the entry is before the opening
date and not in the balance. They are not added to any balance because the
opening balance already includes them.

Register columns fit their headers and contents at every font size. Date,
numeric, and other fixed columns keep that width; Description and Notes take
the remaining space or shrink first when the window is narrow.

### Migration to schema 2

Schema 2 adds `accounts.opening_date` in one transaction. Each existing account
gets the earlier of its local creation date and the date of its earliest entry,
so existing entries continue to count. Before the migrated ledger is written,
zledger copies the original encrypted file to `<db>.pre-schema-1.bak`. An
existing backup is never overwritten; since 0.8.0 another name with a UTC
timestamp is used.
Reopening a migrated ledger does nothing.

## Reconcile (0.5.0)

Bank accounts only. Brokerage reconcile is not included, because brokerage
accounts hold shares and cash and would need a different comparison.

- **Start.** **Account > Reconcile…** is enabled only when a bank account is
  selected, on its page or on the Summary. The user enters the statement date
  and the statement ending balance.
- **List.** The dialog lists the account's entries that are not reconciled,
  dated on or after the opening balance date and on or before the statement
  date, each with a Cleared checkbox. There is no automatic matching; the user
  compares each line with the statement.
- **Numbers.** All amounts are integer cents.
  - Starting reconciled balance: the ending balance of the account's last
    finished reconcile. If the account has no reconcile history, it is the
    opening balance plus any entries marked reconciled before 0.5.0 (dated on
    or after the opening date and on or before the statement date).
  - Cleared balance: the starting balance plus the listed entries that are
    ticked cleared.
  - Difference: the statement ending balance minus the cleared balance.
- **Finish.** Enabled only when the difference is exactly $0.00, a valid
  statement ending balance is entered, the statement date is on or after the
  opening balance date, and the statement date is after the last reconciled
  statement date. Finish marks the ticked entries reconciled (and cleared) and
  adds a history row, in one transaction.
- **Close.** Closing or cancelling keeps the cleared ticks, which are saved as
  they are made, and reconciles nothing.
- **Register.** The bank register has one **C** marker column: blank for not
  cleared, **c** for cleared, and **R** for reconciled.
- **Protection.** Editing or deleting a reconciled entry asks for confirmation
  that explains the change can make the account stop matching the reconciled
  statement.
- **History.** Schema 3 adds `reconcile_history` (account, statement date,
  ending balance in cents, finished-at time in Unix seconds UTC).
  **Account > Reconcile History…** shows it for the selected bank account.
  The encrypted pre-upgrade copy is `<ledger>.pre-schema-2.bak`.

### Register scrolling (0.6.0)

Bank and brokerage registers remain in date order and share the same scrolling
behavior. On the first visit in a session, the newest entry is selected and the
register scrolls to the bottom; it also scrolls horizontally if needed to show
the running balance. Each account remembers its vertical and horizontal scroll
positions and its selection in memory. The entry is remembered by its ID, not
its row number. Refreshing the window, including after a background quote
update, preserves the position. Locking destroys the window and forgets these
positions; restoring a backup also clears them.

After adding or editing an entry, that entry is selected and scrolled into
view. Canceling an edit leaves the previous position unchanged.

Ctrl+Home selects the oldest entry dated on or after the opening balance date
and places the opening balance row at the top when possible. Ctrl+End selects
the newest entry. Entries before the opening date are not a default landing
place, but remain available by manual scrolling and are shown if the user
explicitly adds or edits one. With no entries on or after the opening date,
the default landing and both shortcuts select the opening balance row.

## Live quotes

**Source (Decided).** EquityTracker gets quotes for free through **yfinance 1.9.0**,
which calls Yahoo Finance's chart endpoint
`https://query2.finance.yahoo.com/v8/finance/chart/{symbol}`. It needs **no
API key**. zledger uses the same endpoint directly from C++ with Qt Network:
`regularMarketPrice` and `regularMarketTime` for the latest quote, and the
daily `close` series for history. Code cannot be shared between Python and
C++, so only the approach and endpoint are mirrored. Caveat: the endpoint is
unofficial; Yahoo's terms restrict automated access, and yfinance describes
the API as intended for personal use only. Stooq was considered, but its CSV
endpoint no longer returns data and Stooq has announced the end of its free
downloads on January 1, 2027.

**Abstraction.** `QuoteProvider` (`fetchQuote`, `fetchHistory`) lets the
provider be swapped, for example for a keyed provider later. Implementations:
`YahooChartProvider` and `FakeQuoteProvider` (tests). Providers never return
a missing, zero or negative price.

**Caching and refresh.** The last quote per symbol (price, market time,
fetch time, source) and daily closes are stored in SQLite. The refresh
interval is configurable (`quote_refresh_minutes`, default 15). Offline or
failed refreshes keep the cached data.

**Never value a holding at $0 for a missing quote.** EquityTracker had a bug
where a holding with no price row on a date was valued at $0 instead of
carrying forward the last known close, and its updater only fetched from
`MAX(price_date) + 1`, so mid-history gaps never healed. It was fixed in
v1.4.2 with forward-fill and backfill. zledger avoids it from the start:

1. A missing price is forward-filled from the last valid close on or before
   the date, then from the last cached quote.
2. If a symbol has never had a price, the cost per share of its earliest buy
   is used (as EquityTracker does), and the value is marked stale.
3. If nothing at all is known, the holding is flagged "price missing" and the
   total is marked incomplete; it is never silently counted as zero.
4. Each refresh fetches new history and also looks for mid-history gaps
   (dates that other tracked symbols have but this symbol lacks inside its
   own range) and re-fetches them, at most 5 windows per symbol per run;
   windows still empty are retried weekly.
5. Missing, zero or negative closes are never stored.

**Summary freshness.** The Summary line is hidden when there are no brokerage
accounts. When brokerage accounts exist but no open holding has a market
price, it reads "No quotes yet" and stays muted. Otherwise it uses the newest
market price among open holdings. It is shown in Ledger A red, followed by "stale", with a tooltip
giving the reason, when the last refresh of any open holding failed or when
that newest price is older than one trading session. A recorded refresh
failure remains until that symbol refreshes successfully.

A trading session is Monday through Friday, excluding regular US stock market
holidays, and closes at 16:00 America/New_York. Early closing days and
unscheduled closures are not modeled. A price becomes stale at the close of the
first trading session after the price's own New York date: a Friday price
remains fresh until Monday at 16:00 New York time. See
`core/QuoteFreshness.cpp`.

Each brokerage account lists every holding with its price, local price time,
and whether that holding is fresh or stale by the same rule. Carrying forward
prices is unchanged: a missing quote never values a holding at zero. Unit tests
cover carry-forward, the cost-basis fallback and gap backfill.

### Manual-price holdings (schema 4)

Brokerage holdings previously existed only as symbols on `brokerage_entries`,
where an empty symbol means no security (for example, a fee). Schema 4 adds a
`securities` table so each holding has a stable id even without a ticker:

- `id` INTEGER primary key.
- `ticker` TEXT, nullable, unique when present.
- `name` TEXT.
- `price_mode` TEXT, `auto` or `manual`, default `auto`.
- `manual_price_e4` INTEGER, nullable, price per share in ten-thousandths of a
  dollar, as for quotes.
- `manual_price_as_of` TEXT, nullable ISO date.

`brokerage_entries.security_id` refers to this table. The migration creates one
automatic security per existing distinct symbol and links the entries to it.
Positions are grouped by security id. Entry symbols still mirror the ticker;
the register and holdings list show the name when there is no ticker. A new
name-only entry joins the name-only security with the same name, or creates
one. Like tickers, securities are shared across accounts.

A security without a ticker is always manual. Quote refresh, preview fetches
and background fetches never request manual securities or record failures for
them. Manual prices value shares times price per share, rounded to cents.
Without a manual price, a manual holding uses its earliest buy's cost per share
and is marked "manual, no price yet (at cost)"; if no cost is known, it is
marked incomplete.

The Summary "Quotes as of" line ignores manual holdings and lists them in its
tooltip. When every open holding is manual, it reads "Manual prices only".
The encrypted pre-upgrade copy of a schema 3 ledger is
`<ledger>.pre-schema-3.bak`.

### Entry edit history (schema 5, 0.8.0)

Schema 5 adds `entry_history`:

- `id` INTEGER primary key.
- `entry_id` INTEGER and `entry_kind` TEXT (`bank` or `brokerage`), which
  together identify the entry. Bank and brokerage entries have separate ids.
- `account_id` INTEGER and `account_name` TEXT, the account and its name at the
  time of the change.
- `change_type` TEXT, `edit` or `delete`.
- `changed_at` TEXT, ISO 8601 UTC. The dialogs show it in local time.
- `snapshot` TEXT, a JSON object with the prior row. Amounts are integer
  cents, prices are integer e4, and shares are integer e6. The entry id and
  account id are stored alongside it. Brokerage snapshots also keep the
  holding's name.

The table is append-only: the application only inserts rows, and the
`entry_history_no_update` and `entry_history_no_delete` triggers abort any
UPDATE or DELETE. The history lives in the encrypted ledger and is included in
backups.

An edit or delete writes its history row in the same transaction as the change.
If either write fails, both roll back. An edit that changes no tracked field
writes nothing. Cleared and reconciled ticks, and reconcile Finish, are not
tracked. Editing or deleting a reconciled entry, after the usual confirmation,
is recorded. Creating and duplicating entries are not history events. Entries
from before 0.8.0 start with no history.

`entry_history` has no foreign keys, so history survives when an account is
deleted. An account can still be deleted only when it has no entries; its
deleted entries remain in `entry_history` with the account name recorded at
each change.

The entry tables use ordinary SQLite row ids, which can reuse the highest id
after that entry is deleted. History is divided into lifetimes by delete rows.
A live entry's history starts after the most recent delete of the same kind and
id. A deleted entry's history runs from after the previous delete through its
own delete.

History is never read by balances, totals, reconcile, or valuation. **Entry >
History…** and **History…** in the register context menu show an entry's
changes newest first. Each edit compares its prior snapshot with the next
snapshot in the same lifetime, or with the current entry for the latest edit.
Changes to cleared and reconciled marks are left out of that comparison.
**Account > Deleted Entries…** is read-only; restoring a deleted entry is a
possible follow-up.

### Credit card accounts (schema 6, 0.9.0)

Schema 6 rebuilds the `accounts` table in one transaction to allow the
`credit_card` type. Foreign keys are disabled while the table is rebuilt so
that dependent entries are kept, checked before the commit, and enabled again.
Existing accounts are copied unchanged. The encrypted pre-upgrade copy is
named after schema 5.

Credit card entries, like bank entries, are rows of
`bank_entries`. For a card, `amount_cents` is the change in the amount
owed: `charge` and `fee` are positive, and `payment` and `refund` are
negative. Cleared and reconciled flags, transfer links, and reconcile history
are shared. Card history is stored with entry kind `bank`, because it uses
the same row ids, and its snapshot adds `account_type: credit_card`; the
entry kind of the card is the `type` field. Net worth subtracts card balances.

## Authentication

The whole app is gated from day one (Stephen's requirement).

- **Single user (Decided).** Exactly one user, created by the first-run setup
  wizard. No default credentials, no registration, no user management, no
  add-user UI. The schema enforces one row: `auth_user.id` has
  `CHECK (id = 1)`.
- **Gate.** `AppController` shows the setup dialog (first run) or the sign-in
  dialog. Nothing is decrypted until the correct password is entered. The main
  window is created only after a successful sign-in and is destroyed on lock.
- **Password hash.** libsodium argon2id (`crypto_pwhash_str`, interactive
  limits: 64 MiB, 2 passes). Minimum length 10 characters. Hashes are upgraded
  on sign-in if parameters change.
- **Session.** Held in memory only; every launch starts locked. **Lock** on
  the toolbar locks explicitly. Idle-timeout auto-lock defaults to 15 minutes
  and watches keyboard, mouse and wheel activity.
- **Idle-lock setting.** **Account > Settings…** opens a Settings dialog with a
  **Security** section. The action uses `QAction::PreferencesRole`, so macOS
  places it in the application menu. **Lock after** offers 5, 15 (default), 30
  or 60 minutes; auto-lock cannot be disabled. The choice is stored as
  `idle_lock_minutes` in the encrypted database's `settings` table. A missing
  or invalid stored value, including the previously accepted 0, means 15
  minutes. Saving a change immediately updates the existing idle timer and
  countdown, measured from the last user activity.
- **Idle-lock countdown.** The same `AppController` timer that enforces the idle
  lock runs every second and updates a permanent status bar label, such as
  "Locks in 12 min". Under one minute it shows seconds. In the last 60 seconds,
  a non-modal inline banner in the Ledger A style shows "Locking in 60 s",
  counts down, and offers **Stay Unlocked**. That button, or any activity seen
  by the existing activity filter, resets the idle timer and hides the banner.
  At zero the app locks as before, destroying the main window and its countdown.
- **Lockout.** After 4 failed attempts, the 5th locks sign-in for 30 s, and
  each further failure doubles the wait, capped at 1 hour. Because the encrypted ledger cannot be read before sign-in, the counter and
  deadline are stored in a small sidecar file (`zledger.sqlite.lockout`),
  which contains no ledger data. Restarting does not reset them.
  A successful sign-in resets the counter.
- **TOTP (Decided: optional, off by default).** RFC 6238, HMAC-SHA1, 6 digits,
  30-second step, +/-1 step tolerance, replay protection through the last used
  step. Implemented and tested against the RFC 6238 test vectors. The user
  turns it on from settings (settings UI still to come). The TOTP secret is
  stored inside the encrypted database. Two-factor codes do not unlock the
  encryption key; the password does, and the code is checked afterward.
- **At-rest encryption (Decided, implemented).** The whole serialized SQLite
  database is encrypted with libsodium
  `crypto_secretstream_xchacha20poly1305`. The key is derived from the sign-in
  password with argon2id using a random salt separate from the salt in the
  password hash. The decrypted database exists only in memory
  (`sqlite3_deserialize`), with SQLite temporary storage also in memory. Every
  save writes a new ciphertext with a fresh stream header through an atomic
  file replacement. Changes are saved as they are made and again on lock and
  on exit. Locking wipes the key with `sodium_memzero` and closes the in-memory
  database. A wrong password or a tampered file is rejected without changing
  the file. Changing the password re-encrypts the file under a new key and
  salt. A lock file prevents two instances from opening the same ledger.
  SQLCipher was not chosen because standard Qt builds do not include a
  SQLCipher driver; libsodium is already a dependency on Linux and macOS.
  Forgetting the password makes the ledger unrecoverable.

**Comparison with the self-hosted web apps.** EquityTracker has no user
login: it relies on binding to localhost / the tailnet, and its JSON API uses
app-level bearer tokens (only a SHA-256 hash is stored). Flask-WTF provides
CSRF protection for its forms. Other self-hosted apps that do have sign-in
use server-side sessions over HTTPS. A desktop app has no network surface, so
zledger's gate protects against someone using the unlocked computer or
reading the file, not against remote attackers.

## Additional fields (Decided)

- Bank: category, computed running balance (shown on the bank page), an optional
  transfer reference between accounts (`transfers` table), which does not
  require or create a paired entry.
- Brokerage: price per share, fees, cash amount; extra types interest,
  reinvested dividend, split, transfer in/out, fee.
- Cleared and reconciled are separate flags.


## Account and entry editing (0.2.0)

Accounts can be added, edited, and deleted. A new account is appended to the
user-set order. Deleting an account asks for confirmation and is blocked while
the account has any entries; the message includes the entry count. The account
type cannot be changed while the account has entries, because bank and
brokerage entries are stored separately. The dialog disables the type selector
and explains why. The name and starting balance remain editable.

Edit Account is available from the Account menu (Ctrl+E), the context menus of
the sidebar and summary table, double-clicking a summary row, and the button in
each account screen header. Summary values themselves remain read-only.

Entries can be added, edited, and deleted on both account types. The add editor
starts with today's date. Tab moves between fields, Enter saves and starts the
next entry, and Esc cancels. Invalid dates, amounts with more than two decimal
places, and share quantities with more than six decimal places are rejected
with an inline error. The entry editor has a Cleared checkbox. Its
Reconciled checkbox is read-only, because only finishing a reconcile marks an
entry reconciled. The bank register shows the running balance, and
the brokerage register shows running cash.

Leaving the symbol field or finishing editing it starts a debounced background
quote fetch through the quote provider, unless a fresh quote is cached or that
symbol is already being fetched. Saving the entry also fetches the symbol.
The fetch uses the quote provider and cache. The window stays usable while the fetch runs. If the fetch
fails, the cached price, carried-forward close, or cost-basis fallback is kept,
and a holding is never valued at zero just because a quote is missing.

Every change is written through the encrypted save path: the database stays in
memory, and the file on disk is replaced atomically with ciphertext.

### Register context menu (0.7.1)

Right-clicking a row in the bank or brokerage register selects that row and
opens a menu with Edit Entry…, Delete Entry…, Duplicate Entry and,
from 0.8.0, History…. Like the
account context menus, the keyboard context-menu key opens it for the selected
row. The menu remembers the entry id when it opens, and every action applies to
that entry. Edit Entry… runs the same `editEntry()` as double-clicking, and
Delete Entry… runs `deleteEntry()` with its confirmation and reconciled-entry
warning.

The opening-balance row is not an entry and cannot be edited or deleted from
the register, so it shows no menu. Right-clicking empty space shows nothing.

Duplicate Entry opens the New Entry dialog for the same account, dated today,
and saves nothing until Save is pressed. A bank entry copies its type, number,
description, amount, category, and notes. It does not copy the entry id,
cleared or reconciled state, or the transfer link, which identifies the
original transfer. A brokerage entry has no cleared or reconciled state; it
copies its type, description, holding, shares, price per share, cost basis,
fees, cash amount override, and notes. Amounts stay exact to the cent. If the
user changes the brokerage symbol or holding name before saving, the new entry
is linked to the holding that the changed fields name.

## Update mechanism

Implemented in 0.3.0, following the zwriter updater. No release has been published.
Publishing a release needs Stephen's yes.

### Check for updates

**Help > Check for Updates…** reads the latest GitHub release for
`sbj-ee/zledger` (`/releases/latest`, which is the latest non-draft,
non-prerelease) and compares its tag with the running version using semantic
versioning. A prerelease sorts before the matching release.

Decided by Stephen on 2026-12-28: the startup check is on by default, matching zwriter. It can be turned off
with **Help > Check for Updates at Startup**. When enabled, it runs at startup
if the previous check is at least a day old. A version the user skipped is not
offered again by the startup check until a newer version is published. A manual
check still reports it.

### Choose the download

One function, `selectPackageAsset()`, chooses the package by platform and CPU
architecture. The app and the tests use that function.

- Linux amd64: `zledger_<version>_amd64.deb`
- macOS Apple Silicon: `zledger-<version>-Darwin.dmg`

On macOS x86_64 (Intel), the updater reports that the release has no build for
macOS x86_64, even if an older Intel DMG is attached to that release.

If the matching package is missing, the updater says
`zledger vX.Y.Z has no build for <platform/arch>.`

### Download and verify

The signed `SHA256SUMS`, `SHA256SUMS.minisig`, and the selected package are
downloaded to a temporary directory. The minisign signature is checked with
libsodium against the public key embedded at build time
(from `packaging/minisign.pub`, or overridden by `ZLEDGER_UPDATE_PUBLIC_KEY`).
With no key configured, the updater refuses to install and says so.
The package hash must match the signed `SHA256SUMS`. A missing signature, a bad
signature, or a hash mismatch stops the install.

See "Release signing" below for how `SHA256SUMS` is signed.

### Release signing

zledger has its own minisign key, as zproject and GitMgr each have their own.
Stephen approved creating this key for the first zledger release on 2026-12-28.
The secret key is never printed. The key ID is `59D6A54D8885181B`. The public key is committed as
`packaging/minisign.pub` and embedded in builds.

The publish job runs in zledger's GitHub `release` environment
(`environment: release`). That environment holds `MINISIGN_SECRET_KEY` (the
whole secret key file) and `MINISIGN_PASSWORD`. Before publishing, the job
verifies the signature against `packaging/minisign.pub` and refuses to publish
an unsigned release. The environment requires Stephen's approval and accepts only `v*` tags.

### Install

- Linux: copy the verified `.deb` into a fresh private (0700) directory and
  recheck its SHA256 against the signed SHA256SUMS. If `pkexec` is on `PATH`,
  run `pkexec /usr/bin/apt-get install -y <private copy>` asynchronously behind
  a modal progress dialog. apt may note that it reads the private file as root
  without its sandbox; this notice is harmless. On success, offer to restart
  `/usr/bin/zledger` after the normal backup, save, and close of the ledger.
  If `pkexec` is missing (or exits 126 or 127) or apt fails, show the manual
  `sudo apt install ./<file>` command and the kept package's path. zledger never
  opens the `.deb` with a desktop application.
- macOS: copy the verified DMG into a private temporary folder and check its
  SHA256 again. Mount it read-only with `hdiutil attach` in a private folder,
  check the app's bundle identifier and that its version matches the release
  and is newer than the installed one, and copy it with `ditto` into a private
  staging folder beside the installed app. Check the copy and its code
  signature, detach the image, and exchange the installed and staged apps with
  `renamex_np(RENAME_SWAP)` (or two renames on file systems that don't support
  it). Commands run with argument lists, never through a shell. Then offer to
  restart. The previous app stays in the staging folder until the new version
  starts and signs in; if the new version can't start, the previous app is
  restored. If the location isn't writable, the app is translocated or running
  from a disk image, or any installation step fails, open the verified DMG so
  zledger.app can be dragged to Applications. Quarantine attributes are
  preserved.

### Temporary update files

The updater cleans temporary files at startup (even if startup update checks are
off) and before starting a download. It removes unverified
`zledger-update-*` directories that are at least 24 hours old, and it never
removes the active download.

After a download passes verification, the updater keeps its directory for the
user to install and writes a `.zledger-keep` marker containing the version, file
name, and time. Startup and pre-download cleanup skip every directory with this
marker, regardless of age. Only after a new verified package has been saved and
marked does the updater remove earlier kept packages whose version is the same
or older, leaving the newest verified package. A failed download or a failure to
write the new marker deletes no kept packages. Downloading an older version does
not delete a newer kept package.

Cleanup lists directories with `QDir::NoSymLinks` and skips any symlink without
following or removing it. Before deleting a directory, it confirms that the
resolved canonical path is directly inside the canonical temporary directory.
Nested symlinks are removed as links only; their targets are not touched.

### Release assets

The release workflow builds:

- Linux amd64 on `ubuntu-24.04`
- macOS arm64 on `macos-15`

An asset gate runs after those builds and before publishing.
`scripts/release-asset-gate.sh` fails if either package is missing or if an
unexpected package is present, and it checks the DMG. CI calls the same script
for the DMG it builds. The published release contains exactly four assets: the
`.deb`, the arm64 `.dmg`, `SHA256SUMS`, and `SHA256SUMS.minisig`.

### macOS bundles

Each macOS DMG holds a self-contained `zledger.app`, following zwriter. When
`cpack -G DragNDrop` stages the app, `cmake/MacDeploy.cmake.in` runs
`macdeployqt`, which copies the Qt frameworks and plugins (including
`platforms/libqcocoa` and `sqldrivers/libqsqlite`) into the bundle. libsodium is
copied into `Contents/Frameworks` if `macdeployqt` did not copy it. The script
then removes rpaths that point outside the bundle, gives the main binary the
rpath `@executable_path/../Frameworks`, rewrites install names and dependencies
to `@executable_path/...`, writes `Contents/Resources/qt.conf`, and ad-hoc signs
the app with `codesign --force --deep -s -`.

`scripts/check-macos-bundle.sh` fails if any Mach-O file in the bundle links,
names, or searches a path other than `@rpath`, `@executable_path`,
`@loader_path`, `/System`, or `/usr/lib`, or if the cocoa plugin, the SQLite
driver, `qt.conf`, or libsodium is missing, a symlink in the plugins or
frameworks points outside the app, or the signature does not verify. It reads
only the arm64 slice (`otool -L -arch arm64`) and checks with `lipo -archs` that
every binary has that slice.
`scripts/check-macos-dmg.sh` mounts a DMG, fails if it is under 10 MiB (the
unbundled 0.3.0 DMGs were about 320 KB), runs the bundle check, and smoke
launches the bundled binary with `--version` and `QT_QPA_PLATFORM=offscreen`.
The macOS CI job, the macOS release job, and the release asset gate run it,
so an unbundled DMG fails before a release is published. The publish job signs `SHA256SUMS` and fails
before creating the release if any package, `SHA256SUMS`, or
`SHA256SUMS.minisig` is missing. `tst_update` runs in CI and checks that the workflow's uploaded, gated, and
published files match `selectPackageAsset()`. `scripts/check-release-assets.sh`
also runs in the release workflow.
