#include <sqlite3.h>
#include <stdio.h>

int main(void) {
  sqlite3* db = NULL;
  if (sqlite3_open(":memory:", &db) != SQLITE_OK) return 1;
  if (sqlite3_exec(db,
      "CREATE TABLE objects(id INTEGER PRIMARY KEY, payload TEXT);",
      NULL, NULL, NULL) != SQLITE_OK) return 2;

  sqlite3_stmt* insert = NULL;
  if (sqlite3_prepare_v2(db,
      "INSERT INTO objects(id, payload) VALUES(?1, ?2);", -1,
      &insert, NULL) != SQLITE_OK) return 3;
  for (int i = 0; i < 5000; ++i) {
    char payload[64];
    (void)snprintf(payload, sizeof(payload), "record-%08d-allocation-lifetime", i);
    sqlite3_bind_int(insert, 1, i);
    sqlite3_bind_text(insert, 2, payload, -1, SQLITE_TRANSIENT);
    if (sqlite3_step(insert) != SQLITE_DONE) return 4;
    sqlite3_reset(insert);
    sqlite3_clear_bindings(insert);
  }
  sqlite3_finalize(insert);

  if (sqlite3_exec(db,
      "CREATE INDEX objects_payload ON objects(payload);"
      "UPDATE objects SET payload = payload || '-updated' WHERE id % 3 = 0;"
      "DELETE FROM objects WHERE id % 5 = 0;",
      NULL, NULL, NULL) != SQLITE_OK) return 5;

  sqlite3_stmt* query = NULL;
  if (sqlite3_prepare_v2(db,
      "SELECT count(*), coalesce(sum(id), 0) FROM objects;", -1,
      &query, NULL) != SQLITE_OK) return 6;
  if (sqlite3_step(query) != SQLITE_ROW) return 7;
  const long long rows = sqlite3_column_int64(query, 0);
  const long long sum = sqlite3_column_int64(query, 1);
  sqlite3_finalize(query);
  sqlite3_close(db);
  printf("sqlite_version=%s rows=%lld sum=%lld\n",
      sqlite3_libversion(), rows, sum);
  return rows == 4000 && sum == 10000000 ? 0 : 8;
}
