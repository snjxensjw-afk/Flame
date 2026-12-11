import { ChatKind, PrismaClient } from "@prisma/client";

export type MembershipInput = {
  chatId: string;
  chatKind: ChatKind;
  chatTitle?: string;
  userId: string;
  username?: string;
  firstName?: string;
};

export async function setParticipation(prisma: PrismaClient, input: MembershipInput, eligible: boolean) {
  return prisma.$transaction(async (tx) => {
    const chat = await tx.chat.upsert({
      where: { telegramId: input.chatId },
      create: {
        telegramId: input.chatId,
        kind: input.chatKind,
        title: input.chatTitle,
        timezone: process.env.DEFAULT_TIMEZONE ?? "Europe/Berlin"
      },
      update: { title: input.chatTitle ?? undefined }
    });

    const user = await tx.user.upsert({
      where: { telegramId: input.userId },
      create: { telegramId: input.userId, username: input.username, firstName: input.firstName },
      update: { username: input.username, firstName: input.firstName }
    });

    return tx.chatMember.upsert({
      where: { chatId_userId: { chatId: chat.id, userId: user.id } },
      create: { chatId: chat.id, userId: user.id, eligible },
      update: { eligible }
    });
  });
}
