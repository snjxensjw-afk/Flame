import { ChatKind, PrismaClient } from "@prisma/client";

type ActivityInput = {
  chatId: string;
  chatKind: ChatKind;
  chatTitle?: string;
  userId: string;
  username?: string;
  firstName?: string;
  timezone?: string;
  at?: Date;
};

function localDayKey(date: Date, timezone: string): string {
  const parts = new Intl.DateTimeFormat("en-CA", {
    timeZone: timezone,
    year: "numeric",
    month: "2-digit",
    day: "2-digit"
  }).formatToParts(date);
  const part = (type: string) => parts.find((item) => item.type === type)?.value ?? "";
  return `${part("year")}-${part("month")}-${part("day")}`;
}

function previousDayKey(dayKey: string): string {
  const [year, month, day] = dayKey.split("-").map(Number);
  const date = new Date(Date.UTC(year, month - 1, day - 1));
  return date.toISOString().slice(0, 10);
}

export async function recordMessage(prisma: PrismaClient, input: ActivityInput) {
  const now = input.at ?? new Date();

  return prisma.$transaction(async (tx) => {
    const chat = await tx.chat.upsert({
      where: { telegramId: input.chatId },
      create: {
        telegramId: input.chatId,
        kind: input.chatKind,
        title: input.chatTitle,
        timezone: input.timezone ?? process.env.DEFAULT_TIMEZONE ?? "Europe/Berlin"
      },
      update: { title: input.chatTitle ?? undefined }
    });

    const user = await tx.user.upsert({
      where: { telegramId: input.userId },
      create: { telegramId: input.userId, username: input.username, firstName: input.firstName },
      update: { username: input.username, firstName: input.firstName }
    });

    await tx.chatMember.upsert({
      where: { chatId_userId: { chatId: chat.id, userId: user.id } },
      create: { chatId: chat.id, userId: user.id, eligible: true },
      update: {}
    });

    const dayKey = localDayKey(now, chat.timezone);
    await tx.dailyActivity.upsert({
      where: { chatId_userId_dayKey: { chatId: chat.id, userId: user.id, dayKey } },
      create: { chatId: chat.id, userId: user.id, dayKey },
      update: {}
    });

    const eligibleCount = await tx.chatMember.count({
      where: { chatId: chat.id, eligible: true }
    });
    const activeCount = await tx.dailyActivity.count({
      where: { chatId: chat.id, dayKey, user: { memberships: { some: { chatId: chat.id, eligible: true } } } }
    });

    if (eligibleCount < 2 || activeCount < eligibleCount) {
      return { completed: false, dayKey, activeCount, eligibleCount };
    }

    const streak = await tx.streak.upsert({
      where: { chatId: chat.id },
      create: { chatId: chat.id, currentDays: 0, bestDays: 0 },
      update: {}
    });

    if (streak.lastDayKey === dayKey) {
      return { completed: true, alreadyCounted: true, dayKey, activeCount, eligibleCount, currentDays: streak.currentDays };
    }

    const nextDays = streak.lastDayKey === previousDayKey(dayKey) ? streak.currentDays + 1 : 1;
    const updated = await tx.streak.update({
      where: { id: streak.id },
      data: {
        status: "ACTIVE",
        currentDays: nextDays,
        bestDays: Math.max(streak.bestDays, nextDays),
        lastDayKey: dayKey
      }
    });

    return { completed: true, alreadyCounted: false, dayKey, activeCount, eligibleCount, currentDays: updated.currentDays };
  });
}
