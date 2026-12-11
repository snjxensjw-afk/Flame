import "dotenv/config";
import { PrismaClient } from "@prisma/client";

const prisma = new PrismaClient();

function dayKey(date: Date, timezone: string): string {
  const parts = new Intl.DateTimeFormat("en-CA", {
    timeZone: timezone,
    year: "numeric",
    month: "2-digit",
    day: "2-digit"
  }).formatToParts(date);
  const part = (type: string) => parts.find((item) => item.type === type)?.value ?? "";
  return `${part("year")}-${part("month")}-${part("day")}`;
}

function previousDay(key: string): string {
  const [year, month, day] = key.split("-").map(Number);
  return new Date(Date.UTC(year, month - 1, day - 1)).toISOString().slice(0, 10);
}

async function main() {
  const chats = await prisma.chat.findMany({
    select: { id: true, timezone: true }
  });
  let broken = 0;

  for (const chat of chats) {
    const today = dayKey(new Date(), chat.timezone);
    const yesterday = previousDay(today);
    const result = await prisma.streak.updateMany({
      where: {
        chatId: chat.id,
        status: "ACTIVE",
        currentDays: { gt: 0 },
        lastDayKey: { lt: yesterday }
      },
      data: { status: "BROKEN", currentDays: 0 }
    });
    broken += result.count;
  }

  console.log(`Flame expiry worker: marked ${broken} streak(s) as broken.`);
}

main()
  .catch((error) => {
    console.error("Streak expiry failed", error);
    process.exitCode = 1;
  })
  .finally(async () => {
    await prisma.$disconnect();
  });
