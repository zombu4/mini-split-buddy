-- Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
-- Server 1.0.0-rc5: the sign-up switch and its daily cap, the administrator's second factor and three new kinds of
-- audit row. The step can be repeated: a run cut before it recorded itself does it again.
CREATE TABLE IF NOT EXISTS settings (
  name  VARCHAR(32) NOT NULL PRIMARY KEY,
  value VARCHAR(64) NOT NULL
) ENGINE=InnoDB CHARACTER SET utf8mb4 COLLATE utf8mb4_general_ci;

-- Sign-up is closed until the administrator opens it.
INSERT IGNORE INTO settings (name, value) VALUES ('signup', 'off');

-- One row for each account a sign-up made, kept one day: what the daily cap counts.
CREATE TABLE IF NOT EXISTS signup_log (
  at      BIGINT NOT NULL,
  address VARCHAR(45) NOT NULL,
  KEY (address, at),
  KEY (at)
) ENGINE=InnoDB;

ALTER TABLE accounts ADD COLUMN IF NOT EXISTS totp_secret VARBINARY(20) NULL,
  ADD COLUMN IF NOT EXISTS totp_last_step BIGINT NULL;

-- Recovery codes of the second factor, each used once. Only their hashes are kept.
CREATE TABLE IF NOT EXISTS recovery_codes (
  account_id BIGINT UNSIGNED NOT NULL,
  code_hash  BINARY(32) NOT NULL,
  PRIMARY KEY (account_id, code_hash),
  FOREIGN KEY (account_id) REFERENCES accounts (id) ON DELETE CASCADE
) ENGINE=InnoDB;

ALTER TABLE audit MODIFY action ENUM('disable','enable','delete','unblock','release','signup_on','signup_off') NOT NULL;

-- Each schema file records itself.
INSERT INTO schema_version (version, applied) VALUES (4, UNIX_TIMESTAMP());
