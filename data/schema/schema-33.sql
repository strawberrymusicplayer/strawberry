ALTER TABLE playlists ADD COLUMN sort_column INTEGER NOT NULL DEFAULT -1;

ALTER TABLE playlists ADD COLUMN sort_order INTEGER NOT NULL DEFAULT 0;

UPDATE schema_version SET version=33;
