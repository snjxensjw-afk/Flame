CREATE TABLE IF NOT EXISTS flame_user_achievements (
  user_id BIGINT NOT NULL REFERENCES flame_users(id) ON DELETE CASCADE,
  code TEXT NOT NULL,
  unlocked_at TIMESTAMPTZ NOT NULL DEFAULT NOW(),
  progress_at_unlock BIGINT NOT NULL CHECK (progress_at_unlock >= 0),
  PRIMARY KEY (user_id, code)
);

CREATE INDEX IF NOT EXISTS flame_user_achievements_unlocked_idx
  ON flame_user_achievements (user_id, unlocked_at DESC);
