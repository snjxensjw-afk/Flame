CREATE INDEX IF NOT EXISTS flame_support_user_recent_idx
  ON flame_support_tickets(user_id, created_at DESC);

CREATE INDEX IF NOT EXISTS flame_telegram_updates_received_idx
  ON flame_telegram_updates(received_at);
