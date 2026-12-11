ALTER TABLE flame_support_tickets
  ADD COLUMN IF NOT EXISTS closed_at TIMESTAMPTZ;

CREATE TABLE IF NOT EXISTS flame_support_outbox (
  id BIGSERIAL PRIMARY KEY,
  ticket_id BIGINT NOT NULL REFERENCES flame_support_tickets(id) ON DELETE CASCADE,
  admin_telegram_id BIGINT NOT NULL,
  message_text TEXT NOT NULL,
  source_chat_id BIGINT NOT NULL,
  source_message_id BIGINT NOT NULL DEFAULT 0,
  attempts INTEGER NOT NULL DEFAULT 0 CHECK (attempts >= 0),
  available_at TIMESTAMPTZ NOT NULL DEFAULT NOW(),
  lease_until TIMESTAMPTZ,
  delivered_at TIMESTAMPTZ,
  last_error TEXT,
  created_at TIMESTAMPTZ NOT NULL DEFAULT NOW(),
  UNIQUE(ticket_id,admin_telegram_id)
);
CREATE INDEX IF NOT EXISTS flame_support_outbox_pending_idx
  ON flame_support_outbox(available_at,id) WHERE delivered_at IS NULL;

CREATE TABLE IF NOT EXISTS flame_support_ticket_messages (
  id BIGSERIAL PRIMARY KEY,
  ticket_id BIGINT NOT NULL REFERENCES flame_support_tickets(id) ON DELETE CASCADE,
  author_telegram_id BIGINT NOT NULL,
  body TEXT NOT NULL,
  created_at TIMESTAMPTZ NOT NULL DEFAULT NOW()
);
