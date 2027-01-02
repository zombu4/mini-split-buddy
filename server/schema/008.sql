-- Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
-- Server 1.1.0: work that a server stop or a database failure must not lose. recompute_from marks a rule whose next
-- time is to be computed again after a zone or place change, recompute_rev counts those changes. filter_event is the
-- filter reminder still to be consumed, on a rule the last one it fired for. notice_outbox holds the notices still to
-- be delivered, one an event. The two indexes on marks serve the engine's sweeps. The step can be repeated.
ALTER TABLE automations ADD COLUMN IF NOT EXISTS recompute_from BIGINT NULL,
  ADD COLUMN IF NOT EXISTS recompute_rev BIGINT UNSIGNED NOT NULL DEFAULT 0,
  ADD COLUMN IF NOT EXISTS filter_event BIGINT NULL,
  ADD INDEX IF NOT EXISTS recompute_from (recompute_from);
ALTER TABLE dongle_settings ADD COLUMN IF NOT EXISTS filter_event BIGINT NULL,
  ADD INDEX IF NOT EXISTS filter_event (filter_event);

CREATE TABLE IF NOT EXISTS notice_outbox (
  id         BIGINT UNSIGNED NOT NULL AUTO_INCREMENT PRIMARY KEY,
  account_id BIGINT UNSIGNED NOT NULL,
  ref        CHAR(16) CHARACTER SET ascii NOT NULL,
  event      VARCHAR(48) NOT NULL,
  at         BIGINT NOT NULL,
  text       VARCHAR(200) NOT NULL,
  channels   VARCHAR(16) NULL,                    -- to be delivered, NULL: the account's switches
  done       VARCHAR(255) CHARACTER SET ascii NOT NULL DEFAULT '',   -- channels and subscriptions that are finished
  UNIQUE KEY (ref, event),
  KEY (at),
  FOREIGN KEY (account_id) REFERENCES accounts (id) ON DELETE CASCADE,
  FOREIGN KEY (ref) REFERENCES devices (ref) ON DELETE CASCADE
) ENGINE=InnoDB CHARACTER SET utf8mb4 COLLATE utf8mb4_general_ci;

-- Each schema file records itself.
INSERT INTO schema_version (version, applied) VALUES (8, UNIX_TIMESTAMP());
