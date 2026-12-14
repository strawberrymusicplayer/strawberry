CREATE INDEX IF NOT EXISTS idx_playlist_items_playlist_uuid ON playlist_items (playlist, uuid);

UPDATE schema_version SET version=32;
