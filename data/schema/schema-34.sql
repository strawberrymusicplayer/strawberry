ALTER TABLE %allsongstables ADD COLUMN explicit INTEGER NOT NULL DEFAULT 0;

UPDATE schema_version SET version=34;
