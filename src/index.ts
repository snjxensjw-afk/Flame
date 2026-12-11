import "dotenv/config";
import express from "express";
import { createHmac, timingSafeEqual } from "node:crypto";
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
const publicUrl = (process.env.PUBLIC_API_URL ?? "").replace(/\/$/, "");
const supportAdmins = (process.env.SUPPORT_ADMIN_IDS ?? "")
  .split(",").map((id) => id.trim()).filter((id) => /^\d+$/.test(id));

app.get("/health", (_req, res) => res.status(200).json({ ok: true, service: "flame-api" }));
app.get("/ready", async (_req, res) => {
  try {
    await prisma.$queryRaw`SELECT 1`;
    res.status(200).json({ ok: true, database: "connected" });
  } catch {
    res.status(503).json({ ok: false, database: "unavailable" });
  }
});

// Draft legal pages. The project owner must review and complete the policy details before launch.
app.get("/legal/terms", (_req, res) => res.type("html").send(`<!doctype html><html lang="ru"><meta charset="utf-8"><meta name="viewport" content="width=device-width"><title>Правила Flame</title><body><main><h1>Правила проекта Flame</h1><p>Flame помогает создавать серии активности между участниками Telegram-чатов.</p><h2>Использование</h2><p>Используйте Flame уважительно, не отправляйте спам и не пытайтесь нарушать работу сервиса.</p><h2>Аккаунт</h2><p>Профиль Flame связан с Telegram ID. Вы отвечаете за действия, совершённые через ваш Telegram-аккаунт.</p><h2>Изменения и доступность</h2><p>Функции могут изменяться. Сервис предоставляется в текущем виде; отдельные функции могут быть временно недоступны.</p><p><strong>Черновик:</strong> перед публичным запуском владелец проекта должен добавить контакты, возрастные условия, порядок удаления аккаунта и применимые юридические сведения.</p></main></body></html>`));
app.get("/legal/privacy", (_req, res) => res.type("html").send(`<!doctype html><html lang="ru"><meta charset="utf-8"><meta name="viewport" content="width=device-width"><title>Конфиденциальность Flame</title><body><main><h1>Политика конфиденциальности Flame</h1><p>Flame использует данные Telegram, необходимые для работы сервиса.</p><h2>Какие данные обрабатываются</h2><p>Telegram ID, имя, фамилия и username (если они доступны), сведения об участии в огоньках, ежедневная активность и обращения в поддержку.</p><h2>Для чего</h2><p>Данные используются для входа по Telegram, отображения профиля, подсчёта серий и обработки обращений в поддержку.</p><h2>Передача и хранение</h2><p>Данные хранятся в базе данных проекта и передаются Telegram при отправке сообщений ботом. Не отправляйте в поддержку пароли, коды входа или другие секреты.</p><p><strong>Черновик:</strong> владелец проекта должен указать юридическое лицо/контакт оператора, сроки хранения, порядок удаления данных, хостинг и перечень обработчиков до запуска.</p></main></body></html>`));

function validateTelegramInitData(initData: string) {
  if (!token || !initData || initData.length > 8192) return null;
  const params = new URLSearchParams(initData);
  const hash = params.get("hash");
  const authDate = Number(params.get("auth_date"));
  if (!hash || !/^[a-f0-9]{64}$/i.test(hash) || !Number.isFinite(authDate)) return null;
  if (Math.abs(Date.now() / 1000 - authDate) > 86400) return null;
  const checkString = [...params.entries()].filter(([key]) => key !== "hash")
    .sort(([a], [b]) => a.localeCompare(b)).map(([key, value]) => `${key}=${value}`).join("\n");
  const secretKey = createHmac("sha256", "WebAppData").update(token).digest();
  const expected = createHmac("sha256", secretKey).update(checkString).digest();
  const supplied = Buffer.from(hash, "hex");
  if (supplied.length !== expected.length || !timingSafeEqual(supplied, expected)) return null;
  try {
    const user = JSON.parse(params.get("user") ?? "null");
    if (!user || !Number.isSafeInteger(user.id)) return null;
    return { user, authDate };
  } catch { return null; }
}

app.get("/api/me", async (req, res) => {
  const raw = req.header("authorization")?.replace(/^Bearer\s+/i, "") ?? "";
  const verified = validateTelegramInitData(raw);
  if (!verified) return res.status(401).json({ error: "Invalid or expired Telegram initData" });
  const tg = verified.user;
  const user = await prisma.user.upsert({
    where: { telegramId: String(tg.id) },
    create: { telegramId: String(tg.id), username: tg.username ?? null, firstName: tg.first_name ?? null, lastName: tg.last_name ?? null },
    update: { username: tg.username ?? null, firstName: tg.first_name ?? null, lastName: tg.last_name ?? null }
  });
  return res.json({
    id: user.id, telegramId: user.telegramId, username: user.username,
    firstName: user.firstName, lastName: user.lastName, coins: user.coins
  });
});

app.get("/api/profile/:telegramId", async (req, res) => {
  const raw = req.header("authorization")?.replace(/^Bearer\\s+/i, "") ?? "";
  if (!validateTelegramInitData(raw)) return res.status(401).json({ error: "Unauthorized" });
  if (!/^\\d+$/.test(req.params.telegramId)) return res.status(400).json({ error: "Invalid Telegram ID" });
  const user = await prisma.user.findUnique({
    where: { telegramId: req.params.telegramId },
    select: { telegramId: true, username: true, firstName: true, lastName: true }
  });
  if (!user) return res.status(404).json({ error: "Profile not found" });
  return res.json({
    ...user,
    telegramUrl: user.username ? `https://t.me/${user.username}` : `tg://user?id=${user.telegramId}`
  });
});

if (token) {
  const bot = new Bot(token);

  // Telegram may retry webhook deliveries; ignore update IDs already processed.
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

  function mainKeyboard() {
    const keyboard = new InlineKeyboard();
    const webAppUrl = process.env.WEBAPP_URL;
    if (webAppUrl) keyboard.webApp("🚀 Зайти во Flame", webAppUrl).row();
    keyboard.text("💬 Поддержка", "support:start").row();
    if (publicUrl) keyboard.url("📜 Правила", `${publicUrl}/legal/terms`).row()
      .url("🔒 Конфиденциальность", `${publicUrl}/legal/privacy`);
    return keyboard;
  }

  bot.command("start", async (ctx) => {
    const tg = ctx.from;
    if (tg) {
      await prisma.user.upsert({
        where: { telegramId: String(tg.id) },
        create: { telegramId: String(tg.id), username: tg.username ?? null, firstName: tg.first_name, lastName: tg.last_name ?? null },
        update: { username: tg.username ?? null, firstName: tg.first_name, lastName: tg.last_name ?? null }
      });
    }
    await ctx.reply(
      `🔥 Привет, ${tg?.first_name ?? "друг"}! Это Flame — бот, который помогает поддерживать огоньки активности с друзьями. Общайтесь каждый день, сохраняйте серию и открывайте достижения. Приглашай друзей и следи, чтобы ваш огонёк не погас!`,
      { reply_markup: mainKeyboard() }
    );
  });

  bot.callbackQuery("support:start", async (ctx) => {
    if (ctx.from) {
      await prisma.user.upsert({
        where: { telegramId: String(ctx.from.id) },
        create: { telegramId: String(ctx.from.id), username: ctx.from.username ?? null, firstName: ctx.from.first_name, lastName: ctx.from.last_name ?? null, awaitingSupport: true },
        update: { username: ctx.from.username ?? null, firstName: ctx.from.first_name, lastName: ctx.from.last_name ?? null, awaitingSupport: true }
      });
    }
    await ctx.answerCallbackQuery();
    await ctx.reply("Напиши следующим сообщением, чем мы можем помочь. Оно будет отправлено команде поддержки.");
  });

  bot.command("join", async (ctx) => {
    const input = groupInput(ctx);
    if (!input) return void await ctx.reply("Команда /join работает внутри группы.");
    await setParticipation(prisma, input, true);
    await ctx.reply("🔥 Ты присоединился к огоньку! Теперь твои сообщения будут учитываться.");
  });

  bot.command("leave", async (ctx) => {
    const input = groupInput(ctx);
    if (!input) return void await ctx.reply("Команда /leave работает внутри группы.");
    await setParticipation(prisma, input, false);
    await ctx.reply("Ты вышел из огонька. Твои сообщения больше не учитываются.");
  });

  bot.command("status", async (ctx) => {
    const input = groupInput(ctx);
    if (!input) return void await ctx.reply("Статус огонька группы можно посмотреть внутри группы.");
    const chat = await prisma.chat.findUnique({
      where: { telegramId: input.chatId },
      include: { streaks: true, members: { where: { eligible: true } } }
    });
    if (!chat) return void await ctx.reply("В этой группе огонёк ещё не создан. Напиши /join, чтобы начать.");
    const user = await prisma.user.findUnique({ where: { telegramId: input.userId }, select: { id: true } });
    const enrolled = user ? chat.members.some((member) => member.userId === user.id) : false;
    const streak = chat.streaks[0];
    await ctx.reply(`🔥 Огонёк: ${streak?.currentDays ?? 0} дн.\nУчастников: ${chat.members.length}\nТвой статус: ${enrolled ? "участвуешь" : "не участвуешь"}\n/join — вступить, /leave — выйти.`);
  });

  bot.command("help", async (ctx) => {
    await ctx.reply("Команды Flame:\n/join — вступить в огонёк группы\n/leave — выйти из огонька\n/status — посмотреть серию и участников.\nВ личном чате используй кнопку поддержки или открой Mini App.");
  });

  bot.on("message", async (ctx) => {
    const sender = ctx.from;
    if (!sender || sender.is_bot) return;
    const chat = ctx.chat;

    if (chat.type === "private") {
      const user = await prisma.user.findUnique({ where: { telegramId: String(sender.id) } });
      if (user?.awaitingSupport) {
        const messageText = "text" in ctx.message ? ctx.message.text : "[Пользователь отправил не текстовое сообщение]";
        const ticket = await prisma.supportTicket.create({
          data: { userId: user.id, telegramId: String(sender.id), message: messageText }
        });
        await prisma.user.update({ where: { id: user.id }, data: { awaitingSupport: false } });
        for (const adminId of supportAdmins) {
          try {
            await bot.api.sendMessage(adminId, `📩 Обращение в поддержку #${ticket.id}\nОт: ${sender.first_name} ${sender.last_name ?? ""}\nTelegram ID: ${sender.id}\nUsername: ${sender.username ? "@" + sender.username : "не указан"}\n\n${messageText}`);
          } catch (error) {
            console.error("Could not deliver support ticket to admin", adminId, error);
          }
        }
        await ctx.reply(supportAdmins.length
          ? "✅ Обращение передано поддержке. Мы ответим, когда сможем."
          : "✅ Обращение сохранено. Команда поддержки ещё не подключена.");
      } else if ("text" in ctx.message && !ctx.message.text.startsWith("/")) {
        await ctx.reply("Привет! Нажми /start, чтобы открыть меню Flame, или выбери «Поддержка», чтобы написать команде.");
      }
      return;
    }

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
    if (!secret || req.header("x-telegram-bot-api-secret-token") !== secret) return void res.sendStatus(401);
    try { await webhookCallback(bot, "express")(req, res, next); }
    catch (error) { next(error); }
  });
} else {
  app.post("/telegram/webhook", (_req, res) => res.status(503).json({ error: "BOT_TOKEN is not configured" }));
}

app.use((error: unknown, _req: express.Request, res: express.Response, _next: express.NextFunction) => {
  console.error("Unhandled request error", error);
  res.status(500).json({ error: "Internal server error" });
});

const server = app.listen(port, () => console.log(`Flame API listening on :${port}`));
const shutdown = async () => { server.close(); await prisma.$disconnect(); };
process.on("SIGINT", shutdown);
process.on("SIGTERM", shutdown);
