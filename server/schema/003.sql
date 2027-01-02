-- Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
-- temp_unit is the unit in which the web app shows the account's temperatures. Accounts from before the step show
-- Fahrenheit, as new ones do.
-- The step can be repeated: a run cut before it recorded itself does it again.
ALTER TABLE accounts ADD COLUMN IF NOT EXISTS temp_unit ENUM('F','C') NOT NULL DEFAULT 'F';

-- Each schema file records itself.
INSERT INTO schema_version (version, applied) VALUES (3, UNIX_TIMESTAMP());
