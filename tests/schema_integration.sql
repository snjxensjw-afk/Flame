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

ROLLBACK;
