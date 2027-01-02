-- Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
-- First schema of the database "msb". Applied once by the installer with the administrator login; the web app's user
-- has SELECT, INSERT, UPDATE and DELETE only. All times are seconds since 1970 in UTC.
-- Comments stand on lines of their own or end a line, and no text holds "--" or ";": the tests split on them.

-- People. User name and e-mail address are unique without regard to case (the collation).
CREATE TABLE accounts (
  id              BIGINT UNSIGNED NOT NULL AUTO_INCREMENT PRIMARY KEY,
  username        VARCHAR(32) NOT NULL,
  email           VARCHAR(254) NOT NULL,
  email_confirmed BOOLEAN NOT NULL DEFAULT FALSE,
  password_hash   VARCHAR(255) NOT NULL,           -- argon2id
  is_admin        BOOLEAN NOT NULL DEFAULT FALSE,
  disabled        BOOLEAN NOT NULL DEFAULT FALSE,
  deleting        BOOLEAN NOT NULL DEFAULT FALSE,  -- finished at the next start if the web app stopped meanwhile
  created         BIGINT NOT NULL,
  last_signin     BIGINT NULL,
  UNIQUE KEY (username),
  UNIQUE KEY (email)
) ENGINE=InnoDB CHARACTER SET utf8mb4 COLLATE utf8mb4_general_ci;

-- Dongles. id is the 16 byte login name, ref the random name pages and apps use.
CREATE TABLE devices (
  id             BINARY(16) NOT NULL PRIMARY KEY,
  ref            CHAR(16) CHARACTER SET ascii NOT NULL,
  account_id     BIGINT UNSIGNED NOT NULL,
  state          ENUM('adding','linked','removing','needs_key') NOT NULL,
  name           VARCHAR(64) NOT NULL DEFAULT '',
  firmware       VARCHAR(32) NOT NULL DEFAULT '',
  protocol       INT NOT NULL DEFAULT 0,
  created        BIGINT NOT NULL,
  last_seen      BIGINT NULL,
  blocked_until  BIGINT NULL,                      -- end of a timed block
  standing_block BOOLEAN NOT NULL DEFAULT FALSE,   -- a third block within 24 hours
  last_block     BIGINT NULL,
  prev_block     BIGINT NULL,
  UNIQUE KEY (ref),
  KEY (account_id),
  FOREIGN KEY (account_id) REFERENCES accounts (id) ON DELETE CASCADE
) ENGINE=InnoDB CHARACTER SET utf8mb4 COLLATE utf8mb4_general_ci;

-- Browser sessions. Only hashes of the cookie and of the CSRF token are kept.
CREATE TABLE sessions (
  token_hash BINARY(32) NOT NULL PRIMARY KEY,
  account_id BIGINT UNSIGNED NOT NULL,
  csrf_hash  BINARY(32) NOT NULL,
  created    BIGINT NOT NULL,
  last_used  BIGINT NOT NULL,
  KEY (account_id),
  FOREIGN KEY (account_id) REFERENCES accounts (id) ON DELETE CASCADE
) ENGINE=InnoDB;

-- Tokens of apps, listed and revocable on the account page.
CREATE TABLE app_tokens (
  id         BIGINT UNSIGNED NOT NULL AUTO_INCREMENT PRIMARY KEY,
  account_id BIGINT UNSIGNED NOT NULL,
  token_hash BINARY(32) NOT NULL,
  name       VARCHAR(64) NOT NULL,
  created    BIGINT NOT NULL,
  last_used  BIGINT NOT NULL,
  UNIQUE KEY (token_hash),
  KEY (account_id),
  FOREIGN KEY (account_id) REFERENCES accounts (id) ON DELETE CASCADE
) ENGINE=InnoDB CHARACTER SET utf8mb4 COLLATE utf8mb4_general_ci;

-- One-time tokens sent by mail. new_email holds an address that waits for its confirmation.
CREATE TABLE mail_tokens (
  token_hash BINARY(32) NOT NULL PRIMARY KEY,
  account_id BIGINT UNSIGNED NOT NULL,
  purpose    ENUM('confirm','reset') NOT NULL,
  new_email  VARCHAR(254) NULL,
  expiry     BIGINT NOT NULL,
  KEY (account_id),
  FOREIGN KEY (account_id) REFERENCES accounts (id) ON DELETE CASCADE
) ENGINE=InnoDB CHARACTER SET utf8mb4 COLLATE utf8mb4_general_ci;

-- What an administrator did. No foreign key: a row outlives the account it names.
CREATE TABLE audit (
  id          BIGINT UNSIGNED NOT NULL AUTO_INCREMENT PRIMARY KEY,
  time        BIGINT NOT NULL,
  admin_id    BIGINT UNSIGNED NOT NULL,
  admin_user  VARCHAR(32) NOT NULL,
  action      ENUM('disable','enable','delete','unblock') NOT NULL,
  target_id   BIGINT UNSIGNED NOT NULL,
  target_user VARCHAR(32) NOT NULL,
  dongles     INT NOT NULL,
  address     VARCHAR(45) NOT NULL,
  KEY (time)
) ENGINE=InnoDB CHARACTER SET utf8mb4 COLLATE utf8mb4_general_ci;

-- Refused sign-ins with their address, kept 7 days.
CREATE TABLE refused_signins (
  at      BIGINT NOT NULL,
  address VARCHAR(45) NOT NULL,
  KEY (at)
) ENGINE=InnoDB;

CREATE TABLE schema_version (
  version INT NOT NULL PRIMARY KEY,
  applied BIGINT NOT NULL
) ENGINE=InnoDB;

-- Each schema file records itself.
INSERT INTO schema_version (version, applied) VALUES (1, UNIX_TIMESTAMP());
