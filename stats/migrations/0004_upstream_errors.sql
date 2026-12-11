-- What GitHub answered when the Worker passed an update file on and it went wrong (src/update.ts):
-- the first answer and the one retry's. Nothing about the console or the client. The daily cron
-- deletes rows older than 180 days, like the logs.
CREATE TABLE upstream_errors (
  id       INTEGER PRIMARY KEY AUTOINCREMENT,
  at       TEXT    NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ', 'now')),
  version  TEXT    NOT NULL,  -- "2.1.0"
  ext      TEXT    NOT NULL,  -- "cia" | "3dsx"
  range    INTEGER NOT NULL,  -- 1: the request had a Range header (a resume)
  status1  INTEGER NOT NULL,  -- HTTP status of the first try; 0: no answer
  status2  INTEGER NOT NULL   -- the retry's, as above; 200/206: the console got its file
);
CREATE INDEX upstream_errors_at ON upstream_errors (at);
