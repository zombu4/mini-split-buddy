-- Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
-- Server 1.1.0: a rule's self clean puts the unit back as it was. before_state is the JSON of the settings the unit
-- had just before the clean, on its self_clean row. A setting to be put back is an ordinary row with step 'restore',
-- and its name may be as long as the dongle's extras keys are. The step can be repeated.
ALTER TABLE automation_pending MODIFY field VARCHAR(32) NOT NULL,
  ADD COLUMN IF NOT EXISTS before_state TEXT NULL;

-- Each schema file records itself.
INSERT INTO schema_version (version, applied) VALUES (6, UNIX_TIMESTAMP());
