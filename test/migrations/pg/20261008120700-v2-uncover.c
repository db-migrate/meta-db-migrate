/** The indexes the migration before made, removed - and learned with their options. */
#include <db_migrate.h>

static int migrate(schema_t *db) {
  db->removeIndex("v2_kennels", "v2_kennels_cover");
  return db->removeIndex("v2_kennels", "v2_kennels_order");
}

DBM_MIGRATION_V2(migrate)
