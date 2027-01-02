-- Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
-- Server 1.1.0-rc1: automations, website notices and Web Push. The web app's database user already has SELECT,
-- INSERT, UPDATE and DELETE on every table of the database (001.sql, the installer's grant).
-- The step can be repeated: a run cut before it recorded itself does it again. A ref column is ascii, as devices.ref
-- is, or its foreign key cannot be made in a utf8mb4 table.
ALTER TABLE accounts ADD COLUMN IF NOT EXISTS timezone VARCHAR(64) NULL,
  ADD COLUMN IF NOT EXISTS latitude DECIMAL(6,3) NULL,
  ADD COLUMN IF NOT EXISTS longitude DECIMAL(6,3) NULL,
  ADD COLUMN IF NOT EXISTS notify_web BOOLEAN NOT NULL DEFAULT TRUE,
  ADD COLUMN IF NOT EXISTS notify_push BOOLEAN NOT NULL DEFAULT FALSE,
  ADD COLUMN IF NOT EXISTS notify_mail BOOLEAN NOT NULL DEFAULT FALSE;

-- What the server keeps for one dongle beside its row. NULL zone or place: the account's.
CREATE TABLE IF NOT EXISTS dongle_settings (
  ref          CHAR(16) CHARACTER SET ascii NOT NULL PRIMARY KEY,
  timezone     VARCHAR(64) NULL,
  latitude     DECIMAL(6,3) NULL,
  longitude    DECIMAL(6,3) NULL,
  caps         TEXT NULL,                         -- the dongle's capability document as last reported
  run_seconds  BIGINT NOT NULL DEFAULT 0,         -- counted while connected
  filter_hours INT NULL,                          -- NULL: no reminder
  filter_told  BOOLEAN NOT NULL DEFAULT FALSE,
  clean_seen   BIGINT NULL,                       -- when a self clean was last seen running or ending
  FOREIGN KEY (ref) REFERENCES devices (ref) ON DELETE CASCADE
) ENGINE=InnoDB CHARACTER SET utf8mb4 COLLATE utf8mb4_general_ci;

-- One rule. body is the JSON of trigger, only_if, actions and notify.
CREATE TABLE IF NOT EXISTS automations (
  id          BIGINT UNSIGNED NOT NULL AUTO_INCREMENT PRIMARY KEY,
  account_id  BIGINT UNSIGNED NOT NULL,
  ref         CHAR(16) CHARACTER SET ascii NOT NULL,
  name        VARCHAR(64) NOT NULL,
  enabled     BOOLEAN NOT NULL DEFAULT TRUE,
  position    INT NOT NULL DEFAULT 0,
  body        TEXT NOT NULL,
  next_due    BIGINT NULL,                        -- clock and sun rules, UTC
  last_date   CHAR(10) NULL,                      -- local date of the last firing
  armed       BOOLEAN NULL,                       -- room rules: NULL is new
  last_fired  BIGINT NULL,
  last_result VARCHAR(120) NOT NULL DEFAULT '',
  KEY (next_due),
  KEY (account_id),
  KEY (ref),
  FOREIGN KEY (account_id) REFERENCES accounts (id) ON DELETE CASCADE,
  FOREIGN KEY (ref) REFERENCES devices (ref) ON DELETE CASCADE
) ENGINE=InnoDB CHARACTER SET utf8mb4 COLLATE utf8mb4_general_ci;

-- The newest due value of each setting that still has to reach a dongle.
CREATE TABLE IF NOT EXISTS automation_pending (
  ref           CHAR(16) CHARACTER SET ascii NOT NULL,
  field         VARCHAR(16) NOT NULL,
  value         VARCHAR(16) NOT NULL,             -- JSON
  automation_id BIGINT UNSIGNED NOT NULL,
  due           BIGINT NOT NULL,
  position      INT NOT NULL,
  only_power    VARCHAR(3) NULL,                  -- "on" or "off" while that condition is still to be judged
  sent_seq      INT NULL,
  sent_at       BIGINT NULL,
  sends         TINYINT NOT NULL DEFAULT 0,
  step          VARCHAR(8) NULL,                  -- of a clean sequence
  step_at       BIGINT NULL,
  PRIMARY KEY (ref, field),
  KEY (automation_id),
  FOREIGN KEY (ref) REFERENCES devices (ref) ON DELETE CASCADE,
  FOREIGN KEY (automation_id) REFERENCES automations (id) ON DELETE CASCADE
) ENGINE=InnoDB CHARACTER SET utf8mb4 COLLATE utf8mb4_general_ci;

-- Notices shown on the website.
CREATE TABLE IF NOT EXISTS user_notices (
  id         BIGINT UNSIGNED NOT NULL AUTO_INCREMENT PRIMARY KEY,
  account_id BIGINT UNSIGNED NOT NULL,
  at         BIGINT NOT NULL,
  ref        CHAR(16) CHARACTER SET ascii NULL,
  text       VARCHAR(200) NOT NULL,
  seen       BOOLEAN NOT NULL DEFAULT FALSE,
  KEY (account_id, id),
  KEY (at),
  FOREIGN KEY (account_id) REFERENCES accounts (id) ON DELETE CASCADE
) ENGINE=InnoDB CHARACTER SET utf8mb4 COLLATE utf8mb4_general_ci;

-- Browser and phone push. credential_hash is the session or app token that made the subscription.
CREATE TABLE IF NOT EXISTS push_subscriptions (
  id              BIGINT UNSIGNED NOT NULL AUTO_INCREMENT PRIMARY KEY,
  account_id      BIGINT UNSIGNED NOT NULL,
  credential_hash BINARY(32) NOT NULL,
  endpoint_hash   BINARY(32) NOT NULL,
  endpoint        VARCHAR(512) NOT NULL,
  p256dh          VARCHAR(100) NOT NULL,
  auth            VARCHAR(40) NOT NULL,
  created         BIGINT NOT NULL,
  UNIQUE KEY (endpoint_hash),
  KEY (account_id),
  KEY (credential_hash),
  FOREIGN KEY (account_id) REFERENCES accounts (id) ON DELETE CASCADE
) ENGINE=InnoDB CHARACTER SET utf8mb4 COLLATE utf8mb4_general_ci;

-- Each schema file records itself.
INSERT INTO schema_version (version, applied) VALUES (5, UNIX_TIMESTAMP());
