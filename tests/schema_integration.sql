\set ON_ERROR_STOP on
BEGIN;

INSERT INTO flame_users (telegram_id, first_name, coins)
VALUES (900000000001, 'CI integration user', 5)
ON CONFLICT (telegram_id) DO UPDATE SET coins = 5;

INSERT INTO flame_wallet_transactions
  (user_id, delta, reason, idempotency_key, balance_after)
SELECT id, -2, 'ci-test', 'ci-wallet-key-001', 3
FROM flame_users WHERE telegram_id = 900000000001
ON CONFLICT (idempotency_key) DO NOTHING;


INSERT INTO flame_chats (telegram_id, kind, title, timezone)
VALUES (-900000000001, 'supergroup', 'CI eligibility group', 'UTC')
ON CONFLICT (telegram_id) DO NOTHING;

INSERT INTO flame_members (chat_id, user_id, eligible, eligible_from_day)
SELECT c.id, u.id, TRUE, (CURRENT_DATE + 1)
FROM flame_chats c CROSS JOIN flame_users u
WHERE c.telegram_id = -900000000001 AND u.telegram_id = 900000000001
ON CONFLICT (chat_id, user_id) DO UPDATE
SET eligible = TRUE, eligible_from_day = EXCLUDED.eligible_from_day;

INSERT INTO flame_support_tickets (user_id,message,telegram_update_id)
SELECT id, 'CI support update idempotency', 700000000001
FROM flame_users WHERE telegram_id = 900000000001
ON CONFLICT (telegram_update_id) DO NOTHING;

INSERT INTO flame_support_tickets (user_id,message,telegram_update_id)
SELECT id, 'Duplicate CI support update', 700000000001
FROM flame_users WHERE telegram_id = 900000000001
ON CONFLICT (telegram_update_id) DO NOTHING;

DO $$
DECLARE
  ticket_count BIGINT;
BEGIN
  SELECT COUNT(*) INTO ticket_count
  FROM flame_support_tickets WHERE telegram_update_id = 700000000001;
  IF ticket_count <> 1 THEN
    RAISE EXCEPTION 'Duplicate Telegram support update created % tickets', ticket_count;
  END IF;
END $$;

DO $$
DECLARE
  today_count BIGINT;
  tomorrow_count BIGINT;
BEGIN
  SELECT COUNT(*) INTO today_count
  FROM flame_members
  WHERE chat_id = (SELECT id FROM flame_chats WHERE telegram_id = -900000000001)
    AND eligible = TRUE AND eligible_from_day <= CURRENT_DATE;

  SELECT COUNT(*) INTO tomorrow_count
  FROM flame_members
  WHERE chat_id = (SELECT id FROM flame_chats WHERE telegram_id = -900000000001)
    AND eligible = TRUE AND eligible_from_day <= CURRENT_DATE + 1;

  IF today_count <> 0 OR tomorrow_count <> 1 THEN
    RAISE EXCEPTION 'Next-day eligibility failed: today %, tomorrow %', today_count, tomorrow_count;
  END IF;
END $$;

DO $$
DECLARE
  uid BIGINT;
  balance BIGINT;
  ledger_count BIGINT;
BEGIN
  SELECT id, coins INTO uid, balance
  FROM flame_users WHERE telegram_id = 900000000001;

  IF balance <> 5 THEN
    RAISE EXCEPTION 'Unexpected starting balance: %', balance;
  END IF;

  SELECT COUNT(*) INTO ledger_count
  FROM flame_wallet_transactions
  WHERE user_id = uid AND idempotency_key = 'ci-wallet-key-001';

  IF ledger_count <> 1 THEN
    RAISE EXCEPTION 'Expected exactly one idempotent ledger row, got %', ledger_count;
  END IF;

  BEGIN
    INSERT INTO flame_wallet_transactions
      (user_id, delta, reason, idempotency_key, balance_after)
    VALUES (uid, 1, 'duplicate-key-test', 'ci-wallet-key-001', 6);
    RAISE EXCEPTION 'Duplicate idempotency key was accepted';
  EXCEPTION WHEN unique_violation THEN
    NULL;
  END;

  BEGIN
    UPDATE flame_users SET coins = -1 WHERE id = uid;
    RAISE EXCEPTION 'Negative wallet balance was accepted';
  EXCEPTION WHEN check_violation THEN
    NULL;
  END;
END $$;

DO $$
BEGIN
  IF to_regclass('flame_support_user_recent_idx') IS NULL THEN
    RAISE EXCEPTION 'Support rate-limit index is missing';
  END IF;
  IF to_regclass('flame_telegram_updates_received_idx') IS NULL THEN
    RAISE EXCEPTION 'Webhook update retention index is missing';
  END IF;
  IF NOT EXISTS (
    SELECT 1 FROM information_schema.columns
    WHERE table_name = 'flame_support_tickets' AND column_name = 'telegram_update_id'
  ) THEN
    RAISE EXCEPTION 'Support update idempotency column is missing';
  END IF;
END $$;

ROLLBACK;
