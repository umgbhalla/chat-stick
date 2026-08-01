-- Durable control-page uploads. R2 is preferred when bound; this keeps the
-- setup usable with a D1-only Cloudflare token, with a 1 MB application limit.
CREATE TABLE IF NOT EXISTS uploads (
  device_id TEXT NOT NULL,
  name TEXT NOT NULL,
  content_type TEXT NOT NULL,
  size INTEGER NOT NULL,
  content BLOB NOT NULL,
  updated_at TEXT DEFAULT (datetime('now')),
  PRIMARY KEY (device_id, name)
);

CREATE INDEX IF NOT EXISTS idx_uploads_device_updated
  ON uploads(device_id, updated_at);
