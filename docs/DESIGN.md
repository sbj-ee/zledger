# zledger design

Version 0.1.0 (scaffold). Status of each item: **Spec** is from Stephen's
sketch, **Decided** is a later decision by Stephen, **Proposal** is a
suggestion (from Chief of Staff or this design) that Stephen has not confirmed.

## Screens

- **Summary (main screen, Spec).** Read-only list of every account with its
  current value, plus the grand total. Nothing on it can be edited: the table
  has editing disabled and every cell is non-editable.
- **Account screens (Spec).** One page per account, reached from the sidebar.
  Each account is a bank or brokerage account, and the two types use
  different colors (Spec). The scaffold uses muted blue accents for bank and
  muted green accents for brokerage.
- **Bank account (Spec).** Name and starting balance. Entries: date, type,
  number, description, amount, cleared/reconciled, notes.
- **Brokerage account (Spec).** Name and starting balance. Entries: date,
  type (buy/sell/div), description, symbol, shares, cost basis, notes.
- **Brokerage values on the summary use live quotes (Decided).**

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

## Stack

The z-app family stack: C++20, Qt 6 Widgets, CMake + Ninja, Qt Test run by
ctest with `QT_QPA_PLATFORM=offscreen`, libsodium (already used by ztodo and
zterminal). The version lives in `project(zledger VERSION ...)` and the
`VERSION` file; `scripts/check-version.sh` and
`scripts/check-version-increase.sh` follow zterminal. CI mirrors the family:
version consistency, version increase on pull requests, Linux amd64,
ASan + UBSan, macOS arm64. The release workflow builds the .deb and .dmg and
signs `SHA256SUMS` with minisign. No release, tag or signing key exists.

Targets: Linux amd64 and macOS Apple Silicon, like ztodo.

## Storage

One local SQLite file (`zledger.sqlite` in the application data folder)
through Qt SQL's QSQLITE driver. The schema version is kept in
`PRAGMA user_version`, and migrations run in a transaction on open.

- Money is integer **cents**; prices are integer **ten-thousandths** (1e-4,
  like EquityTracker's 4-decimal closes); share quantities are integer
  **millionths** (1e-6) for fractional shares. No floating point is stored.
- Tables: `accounts`, `bank_entries`, `brokerage_entries`, `transfers`
  (Proposal), `quotes` (last quote per symbol), `price_history` (daily
  closes, unique symbol + date), `price_gap_checks`, `settings`,
  `auth_user`, `auth_lockout`.

Amounts in bank entries are signed (deposits positive, payments negative).

## Valuation

- Bank value = starting balance + sum of entry amounts.
- Brokerage value = cash + sum over open positions of shares x current price.
  Cash = starting balance plus the cash effect of each entry.
- Positions use average cost.

## Live quotes

**Source.** EquityTracker gets quotes for free through **yfinance 1.9.0**,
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

A carried-forward or old price is shown with "stale as of <time>". Unit tests
cover carry-forward, the cost-basis fallback and gap backfill.

## Authentication

The whole app is gated from day one (Stephen's requirement).

- **Single user (Decided).** Exactly one user, created by the first-run setup
  wizard. No default credentials, no registration, no user management, no
  add-user UI. The schema enforces one row: `auth_user.id` has
  `CHECK (id = 1)`.
- **Gate.** `AppController` opens the database, then shows the setup dialog
  (first run) or the sign-in dialog. The main window is created only after a
  successful sign-in.
- **Password hash.** libsodium argon2id (`crypto_pwhash_str`, interactive
  limits: 64 MiB, 2 passes). Minimum length 10 characters. Hashes are upgraded
  on sign-in if parameters change.
- **Session.** Held in memory only; every launch starts locked. **Lock** on
  the toolbar locks explicitly. Idle-timeout auto-lock defaults to 15 minutes
  (`idle_lock_minutes`; 0 disables it) and watches keyboard, mouse and wheel
  activity.
- **Lockout.** After 4 failed attempts, the 5th locks sign-in for 30 s, and
  each further failure doubles the wait, capped at 1 hour. The counter and
  deadline are stored in `auth_lockout`, so restarting does not reset them.
  A successful sign-in resets the counter.
- **TOTP (optional, off by default).** RFC 6238, HMAC-SHA1, 6 digits,
  30-second step, +/-1 step tolerance, replay protection through the last used
  step. Implemented and tested against the RFC 6238 test vectors. The user
  turns it on from settings (settings UI still to come). The default (off) is
  Stephen's call. The TOTP secret is stored in the database; with at-rest
  encryption it would be protected too.
- **At-rest encryption (Proposal, not implemented).** The database is plain
  SQLite today, so anyone who can read the file can read the ledger (the
  password hash still resists guessing). Options: SQLCipher (needs a Qt SQL
  driver build), or encrypting the whole file with libsodium
  (`crypto_secretstream`, XChaCha20-Poly1305) using a key derived from the
  password with argon2id, decrypting to a private temporary file or using an
  in-memory database while unlocked. Whether to add it is Stephen's call.

**Comparison with the self-hosted web apps.** EquityTracker has no user
login: it relies on binding to localhost / the tailnet, and its JSON API uses
app-level bearer tokens (only a SHA-256 hash is stored). Flask-WTF provides
CSRF protection for its forms. Other self-hosted apps that do have sign-in
use server-side sessions over HTTPS. A desktop app has no network surface, so
zledger's gate protects against someone using the unlocked computer or
reading the file, not against remote attackers.

## Proposals adopted in the design and schema

- Bank: category, computed running balance (shown on the bank page), linked
  transfers between accounts (`transfers` table).
- Brokerage: price per share, fees, cash amount; extra types interest,
  reinvested dividend, split, transfer in/out, fee (allowed by the schema).

## Desktop or web

Desktop Qt is the default because zledger is part of the z-app family. A
self-hosted web app like EquityTracker (tailnet-only LXC) would be reachable
from any device on the tailnet and share that deployment model, but it needs
a server, HTTPS, session and CSRF handling, and network exposure controls.
The desktop app keeps the data on one machine and reuses the z-app build,
packaging and release flow. This choice is Stephen's.

## Open questions

- Sketch note "any other fields?": are more entry fields wanted?
- Is "Cleared / reconciled" one status or two flags? The schema has two flags.
- Should the summary list accounts in a fixed order or grouped by type?
