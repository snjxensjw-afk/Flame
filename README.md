# Flame 🔥

Telegram streak bot and Telegram Mini App.

## Product rules
- Supports eligible private chats only where Telegram actually delivers authorized updates, and groups where the bot is added with suitable message access.
- A streak day completes only after every eligible participant sends at least one qualifying message during that day.
- Daily boundaries use the chat's configured IANA timezone.
- Restores use Flame Coins and are recorded in an immutable wallet ledger.
- The Bot API cannot monitor arbitrary private conversations. Never promise tracking for chats the bot cannot access.

## Stack
- Node.js 20+
- TypeScript + Express
- PostgreSQL + Prisma
- Telegram Bot API webhook
- React + Vite Mini App

## Local development
1. Copy `.env.example` to `.env`.
2. Set `DATABASE_URL`, `BOT_TOKEN`, and `WEBAPP_URL`.
3. Install dependencies: `npm install`.
4. Generate Prisma client: `npm run db:generate`.
5. Apply migrations: `npm run db:migrate`.
6. Start the API: `npm run dev`.

## Deployment
Deploy the API as a Render Web Service and attach managed PostgreSQL. Set Telegram's webhook to `/telegram/webhook`. Never commit secrets.

## MVP status
This project is being implemented incrementally. Before production, complete Telegram Mini App init-data validation, webhook secret validation, durable daily scheduling, timezone and daylight-saving edge cases, rate limits, privacy controls, and integration tests.
