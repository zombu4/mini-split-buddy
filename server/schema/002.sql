-- Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
-- signup_pending marks the account of a sign-up whose dongle is not linked yet. The transaction that links a dongle
-- clears it. A marked account older than a token's life was cut off by a stop of the web app and is removed.
-- The step can be repeated: a run cut before it recorded itself does it again.
ALTER TABLE accounts ADD COLUMN IF NOT EXISTS signup_pending BOOLEAN NOT NULL DEFAULT FALSE;

-- Each schema file records itself.
INSERT INTO schema_version (version, applied) VALUES (2, UNIX_TIMESTAMP());
