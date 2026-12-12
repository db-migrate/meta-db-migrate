#ifndef DB_MIGRATE_COCKROACHDB_DEFINED
#define DB_MIGRATE_COCKROACHDB_DEFINED

/**
 * What only CockroachDB has, as methods of `migrator_t` and `schema_t` -
 * and everything PostgreSQL has, because CockroachDB speaks it: sequences
 * and enums come in with this header too.
 */

#include "pg.h"

/** `db->changePrimaryKey("pets", ["owner_id", "id"])` */
int migrator_t__changePrimaryKey(migrator_t *self, const char *table,
                                 json_t columns);

/**
 * The options createTable takes, on a table that is there - node's
 * setTableOptions:
 *
 *   db->setTableOptions("sessions", {expire: "expires_at",
 *                                    ttlJobCron: "@hourly"});
 *   db->setTableOptions("sessions", {expireAfter: null});
 *
 * - `expire`: when a row is due, a column's name or `{raw: "an expression"}`
 * - `expireAfter`: an interval after which every row is, `"30 days"`
 * - `ttlJobCron`: when the job that removes them runs
 *
 * null resets an option; with nothing left that expires rows, the row TTL
 * is turned off as a whole. An option not named stays as it is.
 */
int migrator_t__setTableOptions(migrator_t *self, const char *table,
                                json_t options);

/**
 * The same in a v2 migration. The options the table had are recorded, so
 * undoing it - down, or a rollback - sets them back, as node's learner does:
 * `{"t":0,"a":"setTableOptions","c":[table, {expireAfter: null, ...}]}`.
 */
int schema_t__setTableOptions(schema_t *self, const char *table,
                              json_t options);

#endif
