import "dotenv/config";
import express from "express";
import { Bot, Context, InlineKeyboard, webhookCallback } from "grammy";
import { PrismaClient } from "@prisma/client";
import { recordMessage } from "./activity";
import { setParticipation } from "./membership";

const prisma = new PrismaClient();
const app = express();
app.use(express.json({ limit: "256kb" }));

const port = Number(process.env.PORT ?? 3000);
const token = process.env.BOT_TOKEN;
const secret = process.env.TELEGRAM_WEBHOOK_SECRET;

app.get("/health", (_req, res) => res.status(200).json({ ok: true, service: "flame-api" }));
app.get("/ready", async (_req, res) => {
  try {
    await prisma.$queryRaw`SELECT 1`;
    res.status(200).json({ ok: true, database: "connected" });
  } catch {
    res.status(503).json({ ok: false, database: "unavailable" });
  }
});

if (token) {
  const bot = new Bot(token);

  // Telegram may retry webhook deliveries. Persist update IDs so the same update
  // cannot award activity or advance a streak twice.
  bot.use(async (ctx, next) => {
    const updateId = ctx.update.update_id;
    try {
      await prisma.telegramUpdate.create({ data: { updateId: BigInt(updateId) } });
    } catch (error) {
      if ((error as { code?: string }).code === "P2002") return;
      throw error;
    }
    try {
      await next();
    } catch (error) {
      await prisma.telegramUpdate.deleteMany({ where: { updateId: BigInt(updateId) } });
      throw error;
    }
  });

  function groupInput(ctx: Context) {
    const chat = ctx.chat;
    const user = ctx.from;
    if (!user || (chat.type !== "group" && chat.type !== "supergroup")) return null;
    return {
      chatId: String(chat.id),
      chatKind: chat.type === "group" ? "GROUP" as const : "SUPERGROUP" as const,
      chatTitle: chat.title,
      userId: String(user.id),
      username: user.username,
      firstName: user.first_name
    };
  }

  bot.command("start", async (ctx) => {
    const webAppUrl = process.env.WEBAPP_URL;
    if (webAppUrl) {
      const keyboard = new InlineKeyboard().webApp("Открыть Flame 🔥", webAppUrl);
      await ctx.reply("🔥 Добро пожаловать в Flame! Открой мини-приложение, чтобы посмотреть свои огоньки.", { reply_markup: keyboard });
      return;
    }
    await ctx.reply("🔥 Добро пожаловать в Flame! Добавьте меня в группу, чтобы начать общий огонёк.");
  });

  bot.command("join", async (ctx) => {
    const input = groupInput(ctx);
    if (!input) {
      await ctx.reply("Команда /join работает внутри группы.");
      return;
    }
    await setParticipation(prisma, input, true);
    await ctx.reply("🔥 Ты присоединился к огоньку! Теперь твои сообщения будут учитываться.");
  });

  bot.command("leave", async (ctx) => {
    const input = groupInput(ctx);
    if (!input) {
      await ctx.reply("Команда /leave работает внутри группы.");
      return;
    }
    await setParticipation(prisma, input, false);
    await ctx.reply("Ты вышел из огонька. Твои сообщения больше не учитываются.");
  });

  bot.command("status", async (ctx) => {
    const input = groupInput(ctx);
    if (!input) {
      await ctx.reply("Статус огонька группы можно посмотреть внутри группы.");
      return;
    }
    const chat = await prisma.chat.findUnique({
      where: { telegramId: input.chatId },
      include: { streaks: true, members: { where: { eligible: true } } }
    });
    if (!chat) {
      await ctx.reply("В этой группе огонёк ещё не создан. Напиши /join, чтобы начать.");
      return;
    }
    const user = await prisma.user.findUnique({
      where: { telegramId: input.userId },
      select: { id: true }
    });
    const enrolled = user ? chat.members.some((member) => member.userId === user.id) : false;
    const streak = chat.streaks[0];
    await ctx.reply(`🔥 Огонёк: ${streak?.currentDays ?? 0} дн.\nУчастников: ${chat.members.length}\nТвой статус: ${enrolled ? "участвуешь" : "не участвуешь"}\n/join — вступить, /leave — выйти.`);
  });

  bot.command("help", async (ctx) => {
    await ctx.reply("Команды Flame:\n/join — вступить в огонёк группы\n/leave — выйти из огонька\n/status — посмотреть серию и участников.\nСерия засчитывается, когда каждый участник огонька отправил хотя бы одно сообщение за календарный день.");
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
      chatTitle: chat.title,
      userId: String(sender.id),
      username: sender.username,
      firstName: sender.first_name
    });

    if (result.tracked && result.completed && !result.alreadyCounted) {
      await ctx.reply(`🔥 Огонёк группы: ${result.currentDays} дн. Все участники отметились сегодня!`);
    }
  });

  app.post("/telegram/webhook", async (req, res, next) => {
    if (!secret || req.header("x-telegram-bot-api-secret-token") !== secret) {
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
