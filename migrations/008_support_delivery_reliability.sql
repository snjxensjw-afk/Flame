ALTER TABLE flame_support_outbox
  ADD COLUMN IF NOT EXISTS summary_sent_at TIMESTAMPTZ;

CREATE TABLE IF NOT EXISTS flame_support_user_outbox (
  id BIGSERIAL PRIMARY KEY,
  ticket_id BIGINT NOT NULL REFERENCES flame_support_tickets(id) ON DELETE CASCADE,
  recipient_telegram_id BIGINT NOT NULL,
  message_text TEXT NOT NULL,
  attempts INTEGER NOT NULL DEFAULT 0 CHECK (attempts >= 0),
  available_at TIMESTAMPTZ NOT NULL DEFAULT NOW(),
  lease_until TIMESTAMPTZ,
  delivered_at TIMESTAMPTZ,
  last_error TEXT,
  created_at TIMESTAMPTZ NOT NULL DEFAULT NOW()
);
CREATE INDEX IF NOT EXISTS flame_support_user_outbox_pending_idx
  ON flame_support_user_outbox(available_at,id) WHERE delivered_at IS NULL;
