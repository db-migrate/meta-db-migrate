/**
 * An index on a prefix of a text column, and a column in descending order -
 * node's mysql driver's `{name, length}`, and `DESC`.
 */
#include <db_migrate.h>

static int up(migrator_t *db) {
  return db->addIndex("audit", "audit_note_prefix",
                      [{name: "note", length: 10}, {name: "id", DESC: true}]);
}

static int down(migrator_t *db) {
  return db->removeIndex("audit", "audit_note_prefix");
}

DBM_MIGRATION(up, down)
