CREATE TABLE IF NOT EXISTS rooms (
  code TEXT PRIMARY KEY,
  host TEXT NOT NULL,
  guest TEXT,
  rev INTEGER NOT NULL,
  state TEXT NOT NULL,
  changed INTEGER NOT NULL
);
CREATE INDEX IF NOT EXISTS rooms_expiry ON rooms(changed);
