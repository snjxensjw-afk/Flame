import "dotenv/config";
import express from "express";
import { Bot, webhookCallback } from "grammy";
import { PrismaClient } from "@prisma/client";

const prisma = new PrismaClient();
const app = express();
app.use(express.json({ limit: "256kb" }));

const port = Number(process.env.PORT ?? 3000);
const token = process.env.BOT_TOKEN;

app.get("/health", (_req, res) => res.status(200).json({ ok: true, service: "flame-api" }));

if (token) {
  const bot = new Bot(token);
  bot.command("start", async (ctx) => {
    await ctx.reply("🔥 Добро пожаловать в Flame! Здесь будут жить ваши огоньки.");
  });
  bot.command("help", async (ctx) => {
    await ctx.reply("Добавьте Flame в группу или откройте Mini App, чтобы начать серию общения.");
  });

  const secret = process.env.TELEGRAM_WEBHOOK_SECRET;
  app.post("/telegram/webhook", async (req, res, next) => {
    if (secret && req.header("x-telegram-bot-api-secret-token") !== secret) {
      res.sendStatus(401);
      return;
    }
    try {
      const updateId = req.body?.update_id;
      if (typeof updateId === "number") {
        try {
          await prisma.telegramUpdate.create({ data: { updateId: BigInt(updateId) } });
        } catch (error) {
          if ((error as { code?: string }).code === "P2002") {
            res.sendStatus(200);
            return;
          }
          throw error;
        }
      }
      await webhookCallback(bot, "express")(req, res, next);
    } catch (error) {
      next(error);
    }
  });
} else {
  app.post("/telegram/webhook", (_req, res) => res.status(503).json({ error: "BOT_TOKEN is not configured" }));
}

app.use((error: unknown, _req: express.Request, res: express.Response, _next: express.NextFunction) => {
  console.error("Unhandled request error", error);
  res.status(500).json({ error: "Internal server error" });
});

const server = app.listen(port, () => console.log(`Flame API listening on :${port}`));
const shutdown = async () => {
  server.close();
  await prisma.$disconnect();
};
process.on("SIGINT", shutdown);
process.on("SIGTERM", shutdown);
