ALTER TABLE devices ADD COLUMN albumcover_copy INTEGER NOT NULL DEFAULT 1;

ALTER TABLE devices ADD COLUMN albumcover_type INTEGER NOT NULL DEFAULT 0;

ALTER TABLE devices ADD COLUMN albumcover_max_size INTEGER NOT NULL DEFAULT 0;

UPDATE schema_version SET version=31;
