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
    const chat = await tx.chat.findUnique({ where: { telegramId: input.chatId } });
    if (!chat) return { tracked: false as const, reason: "not_enrolled" as const };

    const user = await tx.user.findUnique({ where: { telegramId: input.userId } });
    if (!user) return { tracked: false as const, reason: "not_enrolled" as const };

    const membership = await tx.chatMember.findUnique({
      where: { chatId_userId: { chatId: chat.id, userId: user.id } }
    });
    if (!membership?.eligible) return { tracked: false as const, reason: "not_enrolled" as const };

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
      where: {
        chatId: chat.id,
        dayKey,
        user: { memberships: { some: { chatId: chat.id, eligible: true } } }
      }
    });

    if (eligibleCount < 2 || activeCount < eligibleCount) {
      return { tracked: true as const, completed: false as const, dayKey, activeCount, eligibleCount };
    }

    const streak = await tx.streak.upsert({
      where: { chatId: chat.id },
      create: { chatId: chat.id, currentDays: 0, bestDays: 0 },
      update: {}
    });

    if (streak.lastDayKey === dayKey) {
      return {
        tracked: true as const, completed: true as const, alreadyCounted: true as const,
        dayKey, activeCount, eligibleCount, currentDays: streak.currentDays
      };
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

    return {
      tracked: true as const, completed: true as const, alreadyCounted: false as const,
      dayKey, activeCount, eligibleCount, currentDays: updated.currentDays
    };
  }, { isolationLevel: "Serializable" });
}
