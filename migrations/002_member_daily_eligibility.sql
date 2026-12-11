ALTER TABLE flame_members
  ADD COLUMN IF NOT EXISTS eligible_from_day DATE;

UPDATE flame_members m
SET eligible_from_day = (
  (m.joined_at AT TIME ZONE ch.timezone)::date + 1
)
FROM flame_chats ch
WHERE ch.id = m.chat_id
  AND m.eligible_from_day IS NULL;

ALTER TABLE flame_members
  ALTER COLUMN eligible_from_day SET NOT NULL;

CREATE INDEX IF NOT EXISTS flame_members_daily_eligibility_idx
  ON flame_members(chat_id, eligible_from_day)
  WHERE eligible = TRUE;
