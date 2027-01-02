-- Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
-- Server 1.1.0: what must still be known after a server restart. switched_at is when an automation last switched a
-- dongle's unit on or off (the compressor's pause counts from it; -1: a switching command is under way, or it is not
-- known); manual is a person's command that is under way, as JSON; observed_at, on a self_clean row, is when the
-- running clean was last seen. The step can be repeated.
-- A dongle there before this step gets -1 (the column's first default), a later one NULL.
ALTER TABLE dongle_settings ADD COLUMN IF NOT EXISTS switched_at BIGINT NULL DEFAULT -1,
  ADD COLUMN IF NOT EXISTS manual TEXT NULL;
ALTER TABLE dongle_settings ALTER COLUMN switched_at SET DEFAULT NULL;
INSERT IGNORE INTO dongle_settings (ref, switched_at) SELECT ref, -1 FROM devices;
ALTER TABLE automation_pending ADD COLUMN IF NOT EXISTS observed_at BIGINT NULL;
-- A clean that runs during the upgrade: last seen when the dongle's clean was last noted, where that belongs to it,
-- else when it was first seen running.
UPDATE automation_pending p LEFT JOIN dongle_settings s ON s.ref = p.ref
  SET p.observed_at = IF(s.clean_seen BETWEEN p.step_at AND p.step_at
        + IF(JSON_VALUE(s.caps, '$.protocol') = 'Midea', 2699, 4499), s.clean_seen, p.step_at)
  WHERE p.field = 'self_clean' AND p.step = 'running' AND p.observed_at IS NULL;

-- Each schema file records itself.
INSERT INTO schema_version (version, applied) VALUES (7, UNIX_TIMESTAMP());
