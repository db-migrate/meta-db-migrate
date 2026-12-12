#!/bin/sh
#
# CockroachDB's row TTL on a table that is there - setTableOptions, node's
# since db-migrate-cockroachdb 5.12.0: set and reset in v1 migrations, and
# in v2 migrations learned with what the table had before, so undoing one
# sets that back - after a rename and a drop as well. And the state moved
# between this and node's db-migrate both ways, when node-db-migrate and
# db-migrate-cockroachdb are checked out beside this one (NODE_DB_MIGRATE,
# NODE_CRDB), with their dependencies installed.
#
#   test/ttl.sh
#
# Needs the CockroachDB test/run.sh uses; its database is dbm_ttl.
set -u

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
top="$here/.."
work="$top/build/test-ttl"
meta="$top/build/meta-migrate"
node_dbm=${NODE_DB_MIGRATE:-$top/../node-db-migrate}
node_crdb=${NODE_CRDB:-$top/../cockroachdb}
failed=0

expect() {
  if [ "$2" = "$3" ]; then
    echo "ok       $1"
  else
    echo "FAIL     $1"
    echo "  wanted: $2"
    echo "  got:    $3"
    failed=$((failed + 1))
  fi
}

"$top/build.sh" >/dev/null || exit 1

sql() {
  psql "postgresql://root@127.0.0.1:56257/dbm_ttl?sslmode=disable" -tAq \
    -c "$1" 2>&1
}

fresh() {
  psql "postgresql://root@127.0.0.1:56257/defaultdb?sslmode=disable" -q \
    -c "drop database if exists dbm_ttl cascade" \
    -c "create database dbm_ttl" >/dev/null 2>&1
}

# a table's options as CockroachDB keeps them, "" for none
options() {
  sql "select coalesce(array_to_string(reloptions, ','), '') from pg_class
       where relname = '$1'"
}

record() {
  sql "select value from migrations_state where key = '$1'"
}

project() {
  rm -rf "$work/$1"
  mkdir -p "$work/$1/migrations"
  cat >"$work/$1/database.json" <<'EOF'
{"dev": {"driver": "cockroachdb", "host": "127.0.0.1", "port": 56257,
 "user": "root", "database": "dbm_ttl", "sslmode": "disable"}}
EOF
}

run() {
  (cd "$work/$1" && shift && "$meta" "$@" --lock-timeout 600 --lock-interval 100)
}

rm -rf "$work"
mkdir -p "$work"
cd "$work"

# ----------------------------------------------------------------- v1

fresh
project v1
cat >v1/migrations/20260101000000-sessions.c <<'EOF'
#include <db_migrate/cockroachdb.h>
static int up(migrator_t *db) {
  db->createTable("sessions", {
    columns: {id: {type: "int", primaryKey: true},
              expires_at: {type: "timestamptz", notNull: true,
                           defaultValue: {raw: "now() + INTERVAL '1 day'"}}},
    expireAfter: "30 days",
  });
  return db->setTableOptions("sessions", {expire: "expires_at",
                                          ttlJobCron: "@hourly"});
}
static int down(migrator_t *db) { return db->dropTable("sessions"); }
DBM_MIGRATION(up, down)
EOF
cat >v1/migrations/20260101000001-after.c <<'EOF'
#include <db_migrate/cockroachdb.h>
static int up(migrator_t *db) {
  return db->setTableOptions("sessions", {expireAfter: null});
}
static int down(migrator_t *db) {
  return db->setTableOptions("sessions", {expireAfter: "30 days"});
}
DBM_MIGRATION(up, down)
EOF

run v1 up -c 1 >v1.out 2>&1
expect "set on a table that is there, the column quoted as node quotes it" \
  "ttl='on',ttl_expire_after='30 days':::INTERVAL,ttl_expiration_expression='\"expires_at\"',ttl_job_cron='@hourly'" \
  "$(options sessions)"

run v1 up >v1.out 2>&1
expect "resetting the interval leaves the expression that is still there" \
  "ttl='on',ttl_expiration_expression='\"expires_at\"',ttl_job_cron='@hourly'" \
  "$(options sessions)"

cat >v1/migrations/20260101000002-off.c <<'EOF'
#include <db_migrate/cockroachdb.h>
static int up(migrator_t *db) {
  return db->setTableOptions("sessions", {expire: null});
}
static int down(migrator_t *db) {
  return db->setTableOptions("sessions", {expire: {raw: "expires_at + INTERVAL '1 hour'"}});
}
DBM_MIGRATION(up, down)
EOF
run v1 up >v1.out 2>&1
expect "with nothing left that expires rows the TTL is off as a whole" "" \
  "$(options sessions)"

run v1 down >v1.out 2>&1
expect "an expression written as it is, with raw" \
  "ttl='on',ttl_expiration_expression=e'expires_at + INTERVAL \\'1 hour\\''" \
  "$(options sessions)"

run v1 down >v1.out 2>&1
expect "and the interval beside it" \
  "ttl='on',ttl_expire_after='30 days':::INTERVAL,ttl_expiration_expression=e'expires_at + INTERVAL \\'1 hour\\''" \
  "$(options sessions)"

# refused, with the reason, before anything is sent
refused() {
  project refused
  cp v1/migrations/20260101000000-sessions.c refused/migrations/
  cat >refused/migrations/20260101000001-refused.c <<EOF
#include <db_migrate/cockroachdb.h>
static int up(migrator_t *db) { return db->setTableOptions("sessions", $1); }
static int down(migrator_t *db) { return 0; }
DBM_MIGRATION(up, down)
EOF
  fresh
  run refused up 2>&1 | grep -c "$2"
}

expect "an option nobody knows, in node's words" 1 \
  "$(refused '{expireAt: "x"}' 'setTableOptions: unknown table options expireAt')"
expect "a cron job with nothing that expires" 1 \
  "$(refused '{expire: null, expireAfter: null, ttlJobCron: "@daily"}' 'ttlJobCron needs rows that expire')"
expect "an expire that is neither a name nor raw" 1 \
  "$(refused '{expire: 3}' 'expire is a column')"

project lite
echo '{"dev": {"driver": "sqlite3", "filename": "dbm.sqlite"}}' \
  >lite/database.json
# a v2 migration's setTableOptions is the library's own; a v1 migration's
# is CockroachDB's driver's, and only there
cat >lite/migrations/20260101000000-lite.c <<'EOF'
#include <db_migrate/cockroachdb.h>
static int migrate(schema_t *db) {
  db->createTable("sessions", {id: {type: "int", primaryKey: true}});
  return db->setTableOptions("sessions", {expireAfter: "1 day"});
}
DBM_MIGRATION_V2(migrate)
EOF
expect "a database without table options refuses them, and rolls back" "1 0" \
  "$(run lite up 2>&1 | grep -c 'setTableOptions on sessions: sqlite3 has no table options to set') $(sqlite3 lite/dbm.sqlite "select count(*) from sqlite_master where name = 'sessions'")"

# ----------------------------------------------------------------- v2

fresh
project v2
cat >v2/migrations/20260101000000-create.c <<'EOF'
#include <db_migrate/cockroachdb.h>
static int migrate(schema_t *db) {
  return db->createTable("v2_sessions", {
    columns: {id: {type: "int", primaryKey: true},
              expires_at: {type: "timestamptz", notNull: true,
                           defaultValue: {raw: "now() + INTERVAL '1 day'"}}},
    expireAfter: "30 days",
  });
}
DBM_MIGRATION_V2(migrate)
EOF
cat >v2/migrations/20260101000001-expire.c <<'EOF'
#include <db_migrate/cockroachdb.h>
static int migrate(schema_t *db) {
  return db->setTableOptions("v2_sessions", {expire: "expires_at",
                                             ttlJobCron: "@hourly"});
}
DBM_MIGRATION_V2(migrate)
EOF
cat >v2/migrations/20260101000002-after.c <<'EOF'
#include <db_migrate/cockroachdb.h>
static int migrate(schema_t *db) {
  return db->setTableOptions("v2_sessions", {expireAfter: null});
}
DBM_MIGRATION_V2(migrate)
EOF
cat >v2/migrations/20260101000003-rename.c <<'EOF'
#include <db_migrate/cockroachdb.h>
static int migrate(schema_t *db) {
  return db->renameTable("v2_sessions", "v2_logins");
}
DBM_MIGRATION_V2(migrate)
EOF
cat >v2/migrations/20260101000004-drop.c <<'EOF'
#include <db_migrate/cockroachdb.h>
static int migrate(schema_t *db) {
  return db->dropTable("v2_logins");
}
DBM_MIGRATION_V2(migrate)
EOF

run v2 up 20260101000002 >v2.out 2>&1
expect "v2: set and reset" \
  "ttl='on',ttl_expiration_expression='\"expires_at\"',ttl_job_cron='@hourly'" \
  "$(options v2_sessions)"
expect "what the table did not have is recorded as null, as node does" \
  '{"i":{},"c":{},"f":{},"s":[{"t":0,"a":"setTableOptions","c":["v2_sessions",{"expire":null,"ttlJobCron":null}],"n":1}]}' \
  "$(record 20260101000001-expire)"
expect "what createTable was given is recorded too" \
  '{"i":{},"c":{},"f":{},"s":[{"t":0,"a":"setTableOptions","c":["v2_sessions",{"expireAfter":"30 days"}],"n":1}]}' \
  "$(record 20260101000002-after)"
schema() {
  record __dbmigrate_schema__
}
expect "the options set later are in the schema's e.o, the reset one gone" \
  "1 0" \
  "$(schema | grep -c '"e":{"o":{"v2_sessions":{"expire":"expires_at","ttlJobCron":"@hourly"}}}') $(schema | grep -c expireAfter)"

run v2 up >v2.out 2>&1
expect "a renamed table keeps them, a dropped one takes them into its record" \
  '{"columns":{"id":{"type":"int","primaryKey":true},"expires_at":{"type":"timestamptz","notNull":true,"defaultValue":{"raw":"now() + INTERVAL '"'"'1 day'"'"'"}}},"__dbmigrate__flag":{"type":"string"},"expire":"expires_at","ttlJobCron":"@hourly"} 0' \
  "$(record 20260101000004-drop | sed 's/^{"i":{},"c":{"v2_logins":\(.*\)},"f":{},"s":.*$/\1/') $(sql "select count(*) from migrations_state where key = '__dbmigrate_schema__' and value like '%v2_logins%'")"

run v2 down >v2.out 2>&1
expect "and comes back with them" \
  "ttl='on',ttl_expiration_expression='\"expires_at\"',ttl_job_cron='@hourly'" \
  "$(options v2_logins)"

run v2 down >/dev/null 2>&1
run v2 down >/dev/null 2>&1
expect "undone, the reset option is set again" \
  "ttl='on',ttl_expire_after='30 days':::INTERVAL,ttl_expiration_expression='\"expires_at\"',ttl_job_cron='@hourly'" \
  "$(options v2_sessions)"

run v2 down >/dev/null 2>&1
expect "and the ones the table did not have reset, the rest left" \
  "ttl='on',ttl_expire_after='30 days':::INTERVAL" "$(options v2_sessions)"
expect "the schema says what the table has, the interval now in e.o" 1 \
  "$(schema | grep -c '"e":{"o":{"v2_sessions":{"expireAfter":"30 days"}}}')"

run v2 up >/dev/null 2>&1
run v2 down -c 2 >/dev/null 2>&1
sql "delete from migrations_state where key = '20260101000002-after'" >/dev/null
sql "update migrations_state set value = '{}' where key = '__dbmigrate_schema__'" >/dev/null
run v2 fix >/dev/null 2>&1
expect "fix learns it again" \
  '{"i":{},"c":{},"f":{},"s":[{"t":0,"a":"setTableOptions","c":["v2_sessions",{"expireAfter":"30 days"}]}]}' \
  "$(record 20260101000002-after)"

run v2 reset >/dev/null 2>&1
expect "reset leaves nothing" "" "$(options v2_sessions)$(options v2_logins)"

# a step the driver refuses after it was learned rolls back
cat >v2/migrations/20260101000005-bad.c <<'EOF'
#include <db_migrate/cockroachdb.h>
static int migrate(schema_t *db) {
  db->createTable("v2_bad", {id: {type: "int", primaryKey: true}});
  return db->setTableOptions("v2_bad", {ttlJobCron: "@daily"});
}
DBM_MIGRATION_V2(migrate)
EOF
run v2 up >v2-bad.out 2>&1
expect "a v2 setTableOptions the database refuses is rolled back" "0 0" \
  "$(sql "select count(*) from pg_tables where tablename = 'v2_bad'") $(record __dbmigrate_schema__ | grep -c v2_bad)"
rm v2/migrations/20260101000005-bad.c

cat >v2/migrations/20260101000005-unknown.c <<'EOF'
#include <db_migrate/cockroachdb.h>
static int migrate(schema_t *db) {
  return db->setTableOptions("nowhere", {expireAfter: "1 day"});
}
DBM_MIGRATION_V2(migrate)
EOF
expect "a table the schema does not know is refused" 1 \
  "$(run v2 up 2>&1 | grep -c 'The table "nowhere" is unknown to the schema')"
run v2 reset >/dev/null 2>&1

# -------------------------------------------- node db-migrate and back

if [ ! -f "$node_dbm/bin/db-migrate" ] || [ ! -f "$node_crdb/index.js" ] ||
   ! command -v node >/dev/null; then
  echo "skipped  node db-migrate: no checkout of node-db-migrate and db-migrate-cockroachdb"
  echo
  echo "$failed failed"
  [ "$failed" -eq 0 ]
  exit
fi

project meta
mkdir -p node/migrations
cat >node/database.json <<EOF
{"dev": {"driver": {"require": "$node_crdb"}, "host": "127.0.0.1",
 "port": 56257, "user": "root", "database": "dbm_ttl"}}
EOF
echo '{"name": "ttl", "version": "1.0.0"}' >node/package.json

# the same three in both: a table, row TTL on it, and an index on it that
# the third removes - its columns written as objects
cat >node/migrations/20260102000000-table.js <<'EOF'
'use strict';
exports.migrate = async db => {
  await db.createTable('both', {
    columns: {
      id: { type: 'int', primaryKey: true },
      name: 'string',
      expires_at: { type: 'timestamptz' }
    }
  });
  await db.addIndex('both', 'both_order',
    [{ name: 'name', DESC: true }, { name: 'id', DESC: false }]);
};
exports._meta = { version: 2 };
EOF
cat >meta/migrations/20260102000000-table.c <<'EOF'
#include <db_migrate/cockroachdb.h>
static int migrate(schema_t *db) {
  db->createTable("both", {
    columns: {id: {type: "int", primaryKey: true}, name: "string",
              expires_at: {type: "timestamptz"}},
  });
  return db->addIndex("both", "both_order",
                      [{name: "name", DESC: true}, {name: "id", DESC: false}]);
}
DBM_MIGRATION_V2(migrate)
EOF
cat >node/migrations/20260102000001-ttl.js <<'EOF'
'use strict';
exports.migrate = async db => {
  await db.setTableOptions('both', { expireAfter: '7 days' });
};
exports._meta = { version: 2 };
EOF
cat >meta/migrations/20260102000001-ttl.c <<'EOF'
#include <db_migrate/cockroachdb.h>
static int migrate(schema_t *db) {
  return db->setTableOptions("both", {expireAfter: "7 days"});
}
DBM_MIGRATION_V2(migrate)
EOF
cat >node/migrations/20260102000002-unindex.js <<'EOF'
'use strict';
exports.migrate = async db => {
  await db.removeIndex('both', 'both_order');
};
exports._meta = { version: 2 };
EOF
cat >meta/migrations/20260102000002-unindex.c <<'EOF'
#include <db_migrate/cockroachdb.h>
static int migrate(schema_t *db) {
  return db->removeIndex("both", "both_order");
}
DBM_MIGRATION_V2(migrate)
EOF

run_node() { (cd "$work/node" && node "$node_dbm/bin/db-migrate" "$@"); }
run_meta() { (cd "$work/meta" && "$meta" "$@"); }

orderIndex() {
  sql "select coalesce((select indexdef from pg_indexes
       where indexname = 'both_order'), '')"
}

# $1 migrates, $2 undoes it from $1's state
transition() {
  fresh
  "run_$1" up >"$work/$1.up" 2>&1
  expect "$1 sets the TTL and removes the index" \
    "ttl='on',ttl_expire_after='7 days':::INTERVAL " \
    "$(options both) $(orderIndex)"

  "run_$2" down >"$work/$2.down" 2>&1
  expect "$2 creates the index again from $1's state, its columns in order" \
    "CREATE INDEX both_order ON dbm_ttl.public.\"both\" USING btree (name DESC, id ASC)" \
    "$(orderIndex)"

  "run_$2" down >>"$work/$2.down" 2>&1
  expect "and resets the TTL from $1's state" "" "$(options both)"

  "run_$2" down >>"$work/$2.down" 2>&1
  expect "and the rest" "0" \
    "$(sql "select count(*) from pg_tables where tablename = 'both'")"
}

echo "-- node db-migrate to this"
transition node meta
echo "-- this to node db-migrate"
transition meta node

echo
echo "$failed failed"
[ "$failed" -eq 0 ]
