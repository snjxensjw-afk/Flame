ALTER TABLE flame_support_tickets
  ADD COLUMN IF NOT EXISTS telegram_update_id BIGINT;

CREATE UNIQUE INDEX IF NOT EXISTS flame_support_tickets_telegram_update_uidx
  ON flame_support_tickets(telegram_update_id)
  WHERE telegram_update_id IS NOT NULL;
