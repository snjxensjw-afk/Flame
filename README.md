# Flame 🔥

Flame is a Telegram activity-streak bot. The active backend is being implemented in **C++20**. The Telegram Mini App lives in `web/index.html` and is served by the same C++ service at `/app`.

## Active architecture

- C++20 HTTP backend using Boost.Beast
- PostgreSQL with libpqxx
- Telegram Bot API using libcurl
- Telegram Mini App authentication using server-side HMAC verification of Telegram `initData`
- Docker deployment on Render
- SQL schema managed from `migrations/`

The older TypeScript/Prisma scaffold remains in the repository as legacy material; it is not used by the active Render deployment or C++ CI build.

## Mini App\n\n- Open the app at `https://<your-render-service>.onrender.com/app`.\n- The bot automatically uses `RENDER_EXTERNAL_URL + /app` when `WEBAPP_URL` is empty. Set `WEBAPP_URL` only when using a custom domain or a separate static host.\n- Telegram `initData` is sent to the C++ API and verified server-side; the page never trusts `initDataUnsafe` for authentication.\n- The home dashboard reads the real profile, group streaks, participant progress and wallet balance. The wallet page reads the transaction ledger. Streak restoration displays a server-calculated quote and only submits a debit after explicit confirmation.\n- The group leaderboard is loaded from PostgreSQL when opened: the top three appear on the podium and every remaining active member is listed below, ordered by distinct active days.
- Achievement progress is calculated from persisted activity and membership history. Unlocks and their first-unlocked timestamps are stored in `flame_user_achievements`.
- On startup the bot configures the persistent private-chat Mini App menu button and registers `/start`, `/help`, `/join`, `/leave` and `/status` commands.\n\n## Implemented in the C++ backend

- `/start` creates/updates a Flame profile using the user's real Telegram ID, name and username.
- No separate anonymous Flame account is needed.
- The start menu includes Mini App entry (when `WEBAPP_URL` is configured), support, rules and privacy links.
- `/api/me` validates Telegram Mini App `initData` and returns the signed-in profile.
- `/api/groups` returns the authenticated user's group streaks and today's participant progress, including the numeric flame count, human-readable total duration, best duration and calculated restoration price.
- `/api/groups/{telegram_id}/members` returns the roster only to an active member of that group.
- `/api/profile/{telegram_id}` returns a registered user's profile only when the requester and target are both active members of at least one shared Flame group.
- Group streak participation through `/join`, `/leave` and `/status`.
- Daily activity is counted only for opted-in members. The day boundary uses each chat's configured timezone.
- Telegram webhook updates are deduplicated only after successful processing, so failed processing can be retried; old deduplication records are pruned after seven days.
- Support tickets are rate-limited per user to one per minute.
- Support messages are stored as tickets; per-admin notifications enter a PostgreSQL transactional outbox with leases, retry backoff and delivery tracking. The summary and original-message copy have separate delivery state so a failed copy does not resend a successfully delivered summary. Admin replies and ticket-closure notices are also committed to a durable user-notification outbox and retried after Telegram/API failures or service restarts. Admins can reply with `/reply TICKET_ID message` and close with `/close TICKET_ID` in a private chat.
- The expiry worker runs inside the C++ service and records the broken streak length/timestamp for restoration.
- Paid group streak restoration first exposes GET /api/groups/{telegram_id}/restore/quote, which calculates the broken streak length and price on the server without charging. POST /api/groups/{telegram_id}/restore requires explicit confirmation with the quoted days and cost; the backend recalculates both under lock and rejects stale quotes before charging.
- Wallet changes use a transaction-scoped idempotency key and an append-only ledger. Reusing a key with different parameters is rejected.
- Restoration costs FLAME_RESTORE_COINS_PER_DAY per day in the interrupted streak (default 10); a 30-day streak therefore costs 300 coins. FLAME_RESTORE_WINDOW_HOURS defaults to 24 and is limited to 1–168 hours.
- Optional FLAME_DAILY_REWARD_COINS credits each eligible member when the group completes its daily streak; the same ledger/idempotency guarantees apply. It is disabled until configured.
- Draft pages are served at `/legal/terms` and `/legal/privacy`.

## Telegram limitations

- Telegram bots cannot read arbitrary private conversations between two people. Private profile linking and Mini App identity are supported, but personal-chat streak tracking requires a Telegram-supported integration that explicitly delivers those messages.
- Group tracking requires the bot to receive ordinary group messages. Configure bot privacy settings in BotFather or grant the required group permissions, then add/re-add the bot if Telegram asks.
- Members must explicitly opt in with `/join`.
- A friend profile can be looked up only after that person has registered with Flame at least once. If they have no Telegram username, their profile link uses their Telegram ID deep link.

## Environment

Copy `.env.example` to `.env` for local work and configure:

- `DATABASE_URL` — PostgreSQL connection URI
- `BOT_TOKEN` — token from BotFather
- `TELEGRAM_WEBHOOK_SECRET` — secret token for Telegram webhook verification
- `PUBLIC_API_URL` — optional public HTTPS origin override; on Render the service automatically uses `RENDER_EXTERNAL_URL`
- `WEBAPP_URL` — hosted Mini App URL
- `SUPPORT_ADMIN_IDS` — comma-separated numeric Telegram IDs of support admins
- `FLAME_RESTORE_COINS_PER_DAY` — restoration price per interrupted streak day (default 10 Flame Coins)
- `FLAME_RESTORE_WINDOW_HOURS` — restoration period after expiry (defaults to 24)
- `FLAME_DAILY_REWARD_COINS` — optional reward per eligible participant after daily group completion
- `FLAME_SUPPORT_OUTBOX_POLL_SECONDS` — support outbox polling interval in seconds (defaults to 15; range 1–300)
- `FLAME_SUPPORT_OUTBOX_RETRY_SECONDS` — first retry delay in seconds; subsequent failures use exponential backoff (defaults to 15; range 1–3600)
- `DEFAULT_TIMEZONE` — IANA timezone for newly registered groups (defaults to `Europe/Berlin`)
- `PORT` — HTTP port (defaults to 3000)

The C++ service applies pending versioned SQL migrations on startup and configures the Telegram webhook automatically when `BOT_TOKEN`, a public service URL and `TELEGRAM_WEBHOOK_SECRET` are set. On Render, the public URL is read from Render's `RENDER_EXTERNAL_URL`; `PUBLIC_API_URL` is only an override. `/health` checks process availability; `/ready` also checks PostgreSQL connectivity.

## Local build

Requirements: CMake, a C++20 compiler, Boost.System, OpenSSL, libcurl, libpqxx, PostgreSQL client libraries, and nlohmann-json.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
./build/flame-api
```

Or build/run with Docker:

```bash
docker build -t flame-api .
docker run --env-file .env -p 3000:3000 flame-api
```

## Render deployment

Deploy the Blueprint in `render.yaml`. Configure `BOT_TOKEN`, `WEBAPP_URL`, `PUBLIC_API_URL`, `SUPPORT_ADMIN_IDS`, and the chosen coin economy values. Render generates `TELEGRAM_WEBHOOK_SECRET`. The service sets the webhook on startup. GitHub checks must pass before Render auto-deploys.

**Important:** the current Blueprint uses Render Free plans for initial testing only. Render Free Postgres expires 30 days after creation and does not provide backups; Free web services also spin down after inactivity. Upgrade the database and web service to suitable paid plans before a real public launch.

## Release readiness

The backend CI covers C++ compilation, repeatable PostgreSQL migrations, wallet constraints/idempotency, restore quote and confirmed debit behavior, Telegram webhook authentication, support delivery retry after a simulated Telegram outage, admin replies and ticket closure, queued notification delivery after a process restart, and production Docker image construction. A green CI run is required before Render auto-deploys.

The Render Blueprint is configured for an initial test deployment using Free plans. Free Postgres expires after 30 days and does not provide backups; Free web services can spin down after inactivity. Do not use this configuration as the long-term production data tier. Legal pages are still drafts, and data export/deletion workflows and final legal review remain before public launch.
