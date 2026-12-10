-- Deterministic SQLite CLI workload. The table and connection remain live
-- through indexing and aggregation; update/delete form a later burst phase.
PRAGMA journal_mode=MEMORY;
PRAGMA temp_store=MEMORY;
CREATE TABLE records(id INTEGER PRIMARY KEY, group_id INTEGER, payload BLOB, note TEXT);
BEGIN;
WITH RECURSIVE seq(x) AS (SELECT 1 UNION ALL SELECT x+1 FROM seq WHERE x<400000)
INSERT INTO records
SELECT x, x%257, zeroblob(32+(x%128)), printf('record-%08d-%d',x,x%31)
FROM seq;
COMMIT;
CREATE INDEX records_group_id ON records(group_id, id);
SELECT group_id, count(*), sum(length(payload))
FROM records GROUP BY group_id ORDER BY group_id;
BEGIN;
UPDATE records SET payload=zeroblob(96), note=note||'-updated' WHERE id%3=0;
DELETE FROM records WHERE id%11=0;
COMMIT;
SELECT count(*), sum(length(payload)) FROM records;
