# Flame 🔥

Telegram group streak bot with an early Mini App interface.

## Current MVP behavior
- Group and supergroup messages are recorded when Telegram delivers them to the bot.
- Each sender who has written in a group is currently enrolled as an eligible participant.
- A calendar day completes when every enrolled participant has sent at least one non-command message that day.
- Daily boundaries use the chat's configured IANA timezone (default: Europe/Berlin).
- Duplicate messages from the same user on the same day do not create extra activity records.
- The Mini App in `web/` is currently a visual prototype and does not yet load live account data.

## Important Telegram limitation
The current Bot API implementation does **not** track ordinary conversations between two people in their private Telegram DMs. A bot cannot read arbitrary private chats. Private-chat tracking would require a supported Telegram Business integration and explicit authorization; it is not implemented yet.

## Stack
- Node.js 20+
- TypeScript + Express + grammY
- PostgreSQL + Prisma
- Static Telegram Mini App prototype in `web/`

## Local development
1. Copy `.env.example` to `.env`.
2. Set `DATABASE_URL`, `BOT_TOKEN`, and `TELEGRAM_WEBHOOK_SECRET`.
3. Install dependencies: `npm install`.
4. Generate Prisma client: `npm run db:generate`.
5. Apply the initial schema: `npm run db:migrate`.
6. Start the API: `npm run dev`.

## Deployment
Deploy the API as a Render Web Service with managed PostgreSQL. Set Telegram's webhook URL to `https://YOUR_API_HOST/telegram/webhook` and use the same secret in Render and Telegram's webhook configuration. Serve `web/` as a static site and configure its URL as the Telegram Mini App URL.

## Not production-ready yet
Before launch, implement Telegram Mini App init-data validation, participant join/leave synchronization, durable streak expiry and restoration, wallet transaction endpoints, privacy controls, rate limits, database migrations, and automated tests. The current schema push script is suitable only for early development; production should use reviewed Prisma migrations.
