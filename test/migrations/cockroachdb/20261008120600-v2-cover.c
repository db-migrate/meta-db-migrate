/**
 * A covering, partial, unique index and an inverted one from a v2 migration,
 * which the next one removes: undoing that creates them again with
 * everything they said - STORING, WHERE, INVERTED - and with their columns
 * as they were written: in their order, and with an operator class.
 */
#include <db_migrate.h>

static int migrate(schema_t *db) {

  db->addColumn("v2_kennels", "traits", {type: "jsonb"});
  db->addIndexWith("v2_kennels", "v2_kennels_cover", ["name"],
                   {unique: true, where: "capacity > 0",
                    storing: ["capacity", "traits"]});

  db->addIndex("v2_kennels", "v2_kennels_order",
               [{name: "capacity", DESC: true}, {name: "name", DESC: false}]);
  db->addIndexWith("v2_kennels", "v2_kennels_trgm",
                   [{name: "name", opclass: "gin_trgm_ops"}], {inverted: true});

  return db->addIndexWith("v2_kennels", "v2_kennels_traits", ["traits"],
                          {inverted: true});
}

DBM_MIGRATION_V2(migrate)
