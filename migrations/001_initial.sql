CREATE TABLE IF NOT EXISTS flame_users (
  id BIGSERIAL PRIMARY KEY,
  telegram_id BIGINT NOT NULL UNIQUE,
  username TEXT,
  first_name TEXT NOT NULL DEFAULT '',
  last_name TEXT,
  awaiting_support BOOLEAN NOT NULL DEFAULT FALSE,
  coins BIGINT NOT NULL DEFAULT 0 CHECK (coins >= 0),
  created_at TIMESTAMPTZ NOT NULL DEFAULT NOW(),
  updated_at TIMESTAMPTZ NOT NULL DEFAULT NOW()
);

CREATE TABLE IF NOT EXISTS flame_chats (
  id BIGSERIAL PRIMARY KEY,
  telegram_id BIGINT NOT NULL UNIQUE,
  kind TEXT NOT NULL CHECK (kind IN ('group','supergroup')),
  title TEXT,
  timezone TEXT NOT NULL DEFAULT 'Europe/Berlin',
  created_at TIMESTAMPTZ NOT NULL DEFAULT NOW()
);

CREATE TABLE IF NOT EXISTS flame_members (
  chat_id BIGINT NOT NULL REFERENCES flame_chats(id) ON DELETE CASCADE,
  user_id BIGINT NOT NULL REFERENCES flame_users(id) ON DELETE CASCADE,
  eligible BOOLEAN NOT NULL DEFAULT TRUE,
  joined_at TIMESTAMPTZ NOT NULL DEFAULT NOW(),
  PRIMARY KEY(chat_id,user_id)
);

CREATE TABLE IF NOT EXISTS flame_daily_activity (
  chat_id BIGINT NOT NULL REFERENCES flame_chats(id) ON DELETE CASCADE,
  user_id BIGINT NOT NULL REFERENCES flame_users(id) ON DELETE CASCADE,
  day_key DATE NOT NULL,
  created_at TIMESTAMPTZ NOT NULL DEFAULT NOW(),
  PRIMARY KEY(chat_id,user_id,day_key)
);

CREATE TABLE IF NOT EXISTS flame_streaks (
  chat_id BIGINT PRIMARY KEY REFERENCES flame_chats(id) ON DELETE CASCADE,
  current_days INTEGER NOT NULL DEFAULT 0,
  best_days INTEGER NOT NULL DEFAULT 0,
  last_day_key DATE,
  status TEXT NOT NULL DEFAULT 'ACTIVE'
);

CREATE TABLE IF NOT EXISTS flame_support_tickets (
  id BIGSERIAL PRIMARY KEY,
  user_id BIGINT NOT NULL REFERENCES flame_users(id) ON DELETE CASCADE,
  message TEXT NOT NULL,
  status TEXT NOT NULL DEFAULT 'OPEN',
  created_at TIMESTAMPTZ NOT NULL DEFAULT NOW()
);
CREATE INDEX IF NOT EXISTS flame_support_open_idx ON flame_support_tickets(status,created_at);

CREATE TABLE IF NOT EXISTS flame_telegram_updates (
  update_id BIGINT PRIMARY KEY,
  received_at TIMESTAMPTZ NOT NULL DEFAULT NOW()
);

CREATE TABLE IF NOT EXISTS flame_wallet_transactions (
  id BIGSERIAL PRIMARY KEY,
  user_id BIGINT NOT NULL REFERENCES flame_users(id) ON DELETE CASCADE,
  delta BIGINT NOT NULL CHECK (delta <> 0),
  reason TEXT NOT NULL,
  idempotency_key TEXT NOT NULL UNIQUE,
  balance_after BIGINT NOT NULL CHECK (balance_after >= 0),
  created_at TIMESTAMPTZ NOT NULL DEFAULT NOW()
);
CREATE INDEX IF NOT EXISTS flame_wallet_user_history_idx
  ON flame_wallet_transactions(user_id, created_at DESC);
