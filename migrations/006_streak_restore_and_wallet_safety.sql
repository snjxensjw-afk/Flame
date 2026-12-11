ALTER TABLE flame_streaks
  ADD COLUMN IF NOT EXISTS broken_days INTEGER NOT NULL DEFAULT 0,
  ADD COLUMN IF NOT EXISTS broken_at TIMESTAMPTZ;

CREATE INDEX IF NOT EXISTS flame_streaks_broken_at_idx
  ON flame_streaks(broken_at)
  WHERE status = 'BROKEN';

CREATE OR REPLACE FUNCTION flame_wallet_ledger_immutable()
RETURNS trigger LANGUAGE plpgsql AS $$
BEGIN
  RAISE EXCEPTION 'Flame wallet ledger is append-only';
END;
$$;

DROP TRIGGER IF EXISTS flame_wallet_ledger_no_update ON flame_wallet_transactions;
CREATE TRIGGER flame_wallet_ledger_no_update
BEFORE UPDATE OR DELETE ON flame_wallet_transactions
FOR EACH ROW EXECUTE FUNCTION flame_wallet_ledger_immutable();

DO $flame$
BEGIN
  IF NOT EXISTS (SELECT 1 FROM pg_constraint WHERE conname='flame_streaks_broken_days_nonnegative') THEN
    ALTER TABLE flame_streaks ADD CONSTRAINT flame_streaks_broken_days_nonnegative CHECK (broken_days >= 0);
  END IF;
END $flame$;
