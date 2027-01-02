-- Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
-- Server 1.1.0: the hour's pause of a dongle's automations outlives a server restart. paused_until is when it ends
-- (Unix seconds). pause_notices holds the notice of each pause that is not in notice_outbox yet, one an event. The
-- step can be repeated.
ALTER TABLE dongle_settings ADD COLUMN IF NOT EXISTS paused_until BIGINT NULL;

CREATE TABLE IF NOT EXISTS pause_notices (
  ref   CHAR(16) CHARACTER SET ascii NOT NULL,
  event VARCHAR(48) NOT NULL,
  text  VARCHAR(200) NOT NULL,
  PRIMARY KEY (ref, event),
  FOREIGN KEY (ref) REFERENCES devices (ref) ON DELETE CASCADE
) ENGINE=InnoDB CHARACTER SET utf8mb4 COLLATE utf8mb4_general_ci;

-- Each schema file records itself.
INSERT INTO schema_version (version, applied) VALUES (9, UNIX_TIMESTAMP());
