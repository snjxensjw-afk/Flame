# Flame 🔥

Telegram group streak bot. The current development focus is backend logic; the Mini App is only a placeholder and is not being expanded yet.

## Current backend behavior
- A person explicitly joins a group streak with `/join`; `/leave` opts out.
- Only opted-in participants count toward that group's daily streak.
- Every enrolled participant must send at least one non-command message per local calendar day.
- Duplicate Telegram webhook update IDs are ignored.
- Chat timezone is stored in the database; new chats default to `Europe/Berlin`.
- An hourly Render cron worker marks a streak broken after a full missed calendar day.
- `/status` reports the current streak and enrolled participant count.

## Telegram limitations and setup
- This Bot API implementation tracks groups and supergroups only. It does not read arbitrary private DMs.
- Telegram bots must be able to receive ordinary group messages. For group-wide tracking, disable Privacy Mode for the bot via BotFather (or grant appropriate admin permissions), then re-add the bot if Telegram requires it.
- Members must use `/join` to opt in. This avoids silently enrolling every person who ever sends a message.
- Telegram `/start` creates or updates the Flame profile using the real Telegram ID, username, first name and last name; no separate anonymous account is created.\n- Mini App identity is verified server-side from Telegram `initData` at `GET /api/me` (send it as a Bearer token). Expired or invalid data is rejected.\n- The support button stores a support ticket and forwards it to Telegram IDs listed in `SUPPORT_ADMIN_IDS` (comma-separated). If the list is empty, the ticket is still saved in the database.\n- Draft legal pages are served at `/legal/terms` and `/legal/privacy`. They are placeholders and must be reviewed and completed by the project owner before public launch.\n- The Mini App interface is not being expanded until backend work is complete.

## Stack
- Node.js 20+
- TypeScript + Express + grammY
- PostgreSQL + Prisma
- Render web service and hourly cron worker

## Local development
1. Copy `.env.example` to `.env`.
2. Set `DATABASE_URL`, `BOT_TOKEN`, and `TELEGRAM_WEBHOOK_SECRET`.
3. Install dependencies: `npm install`.
4. Generate Prisma client: `npm run db:generate`.
5. Apply the early development schema: `npm run db:migrate`.
6. Start the API: `npm run dev`.

## Deployment
Deploy the Render Blueprint from `render.yaml`. Configure Telegram's webhook URL as `https://YOUR_API_HOST/telegram/webhook`, using the generated `TELEGRAM_WEBHOOK_SECRET`. Set `WEBAPP_URL` to the hosted Mini App URL, `PUBLIC_API_URL` to the public API origin, and `SUPPORT_ADMIN_IDS` to a comma-separated list of trusted admin Telegram numeric IDs.

## Not production-ready yet
Flame still needs automated tests, durable and reviewed SQL migrations, race-condition retry handling, complete participant removal handling, Flame Coins earning/spending and restoration flows, Telegram Mini App init-data validation, and operational monitoring. The current `db:push` command is for early development only; do not use it as a long-term production migration strategy.
