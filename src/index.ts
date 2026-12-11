import "dotenv/config";
import express from "express";
import { Bot, InlineKeyboard, webhookCallback } from "grammy";
import { PrismaClient } from "@prisma/client";
import { recordMessage } from "./activity";

const prisma = new PrismaClient();
const app = express();
app.use(express.json({ limit: "256kb" }));

const port = Number(process.env.PORT ?? 3000);
const token = process.env.BOT_TOKEN;

app.get("/health", (_req, res) => res.status(200).json({ ok: true, service: "flame-api" }));

if (token) {
  const bot = new Bot(token);

  bot.command("start", async (ctx) => {
    const webAppUrl = process.env.WEBAPP_URL;
    if (webAppUrl) {
      const keyboard = new InlineKeyboard().webApp("Открыть Flame 🔥", webAppUrl);
      await ctx.reply("🔥 Добро пожаловать в Flame! Открой мини-приложение, чтобы посмотреть свои огоньки.", { reply_markup: keyboard });
      return;
    }
    await ctx.reply("🔥 Добро пожаловать в Flame! Добавьте меня в группу, чтобы начать общий огонёк.");
  });

  bot.command("help", async (ctx) => {
    await ctx.reply("Огонёк группы засчитывается, когда каждый участник, подключённый к серии, написал хотя бы одно сообщение за календарный день.");
  });

  bot.on("message", async (ctx) => {
    const chat = ctx.chat;
    const sender = ctx.from;
    if (!sender || sender.is_bot) return;
    if (chat.type !== "group" && chat.type !== "supergroup") return;
    if ("text" in ctx.message && ctx.message.text.startsWith("/")) return;

    const result = await recordMessage(prisma, {
      chatId: String(chat.id),
      chatKind: chat.type === "group" ? "GROUP" : "SUPERGROUP",
      chatTitle: "title" in chat ? chat.title : undefined,
      userId: String(sender.id),
      username: sender.username,
      firstName: sender.first_name
    });

    if (result.completed && !result.alreadyCounted) {
      await ctx.reply(`🔥 Огонёк группы: ${result.currentDays} дн. Все участники отметились сегодня!`);
    }
  });

  const secret = process.env.TELEGRAM_WEBHOOK_SECRET;
  app.post("/telegram/webhook", async (req, res, next) => {
    if (secret && req.header("x-telegram-bot-api-secret-token") !== secret) {
      res.sendStatus(401);
      return;
    }
    try {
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
