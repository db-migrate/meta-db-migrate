#ifndef DB_MIGRATE_DEFINED
#define DB_MIGRATE_DEFINED

/**
 * db-migrate, for programs written in meta.
 *
 * A migration is a file of meta with an `up` and a `down` in it:
 *
 *   #include <db_migrate.h>
 *
 *   static int up(migrator_t *db) {
 *     return db->createTable("pets", {
 *       id:   {type: "int", primaryKey: true, autoIncrement: true},
 *       name: {type: "string", notNull: true},
 *     });
 *   }
 *
 *   static int down(migrator_t *db) {
 *     return db->dropTable("pets");
 *   }
 *
 *   DBM_MIGRATION(up, down)
 *
 * The specs are documents rather than structs on purpose. What a column can
 * say belongs to whichever driver is connected - `engine` means something to
 * MySQL and nothing to PostgreSQL - and a struct would have to know every
 * key of every driver. A `json_t` only has to carry them, which is what the
 * JavaScript always did, and meta writes `{...}` as one where a `json_t` is
 * wanted.
 *
 * This header is read by meta and by the C compiler, so it is plain C. The
 * methods are spelled `migrator_t__name`, which meta reads as `db->name(...)`.
 *
 * Errors stick. The first call that fails records why, and every call after it
 * on the same migrator does nothing and answers -1 - so a migration can be
 * written as the straight list of steps it is, and the one that went wrong is
 * still the one reported. The walker asks afterwards and rolls back. A
 * migration that wants to stop early returns what the failing call gave it.
 */

#include <meta_json.h>
#include <meta_sql.h>
#include <meta_text.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

#define DBM_VERSION "0.7.0"

/**
 * One number for what this library hands across to a program built against
 * its headers - dbm_migration_t, dbm_options_t, dbm_work_t and the rest -
 * as meta's META_RUNTIME_ABI is for its runtime. An object built against
 * headers of another number asks for a symbol the library does not define,
 * and the linker says so by name instead of the program misreading a struct:
 *
 *     undefined reference to `dbm_needs_abi_2'
 *
 * Raised whenever such a type changes its layout or its meaning. The SBOM
 * of a release names it as db-migrate:abi. 2: driver_t's addIndex takes the
 * index's options as a document, and says which of them it has; driver_t
 * ends in reserved slots, which later additions take without a new number.
 */
#define DBM_ABI 2

extern const char dbm_needs_abi_2;

__attribute__((used)) static const char *const dbmNeedsAbi__ =
    &dbm_needs_abi_2;

typedef struct driver_t driver_t;

/**
 * Growing text, for the SQL a driver writes.
 *
 * Plain C because a driver's override takes one and a header has to be able
 * to say so. `put` appends, `name` appends an identifier the way this driver
 * quotes them, and `literal` a string constant the way it quotes those.
 */
typedef struct {
  char *text;
  size_t length;
  size_t room;
  bool failed;
} dbm_text_t;

void dbm_text_t__put(dbm_text_t *self, const char *text);
void dbm_text_t__putn(dbm_text_t *self, const char *text, size_t length);

/** A `TEXT` template, appended: `sql.append(TEXT\`(${length})\`)`. */
void dbm_text_t__append(dbm_text_t *self, text_t piece);

void dbm_text_t__release(dbm_text_t *self);

/**
 * A line to a stream, written as a template: `dbmSay(stderr, TEXT\`[ERROR]
 * ${name}: ${why}\n\`)`. The type of each hole picks its conversion, so
 * there is no format string to disagree with the arguments.
 */
void dbmSay(FILE *to, text_t line);

/** A template into a fixed buffer; answers the length it wanted, as snprintf. */
size_t dbmWrite(char *into, size_t room, text_t text);

/**
 * node's --log-level: which of `[INFO]`, `[WARN]`, `[ERROR]` and the
 * statements (`sql`) dbmSay lets through - `"sql|warn"`. Lines without one
 * of those marks (usage, the version) always go out.
 */
enum { DBM_LOG_INFO = 1, DBM_LOG_WARN = 2, DBM_LOG_ERROR = 4, DBM_LOG_SQL = 8 };

void dbmSetLogLevel(const char *levels);
bool dbmLogs(int level);

/**
 * Where the lines go that would go to standard output and standard error:
 * a program with a log of its own - an nginx module - hands them to it.
 * `level` is the line's mark (DBM_LOG_INFO, ...), 0 for one without; `line`
 * has no newline at its end. --log-level still decides which lines come.
 * It may be called from the lock's heartbeat thread. NULL goes back to the
 * streams.
 */
typedef void (*dbm_logger_t)(int level, const char *line);

void dbmSetLogger(dbm_logger_t logger);

/** The last `[ERROR]` line said, without its mark, or "". */
const char *dbmLastError(void);

/**
 * The first line of an -up.sql that only runs without --ignore-on-init, as
 * `create --sql-file --ignore-on-init` writes it.
 */
#define DBM_IGNORE_ON_INIT_MARK "-- db-migrate: ignore-on-init"

/** What `up` and `down` are handed. */
typedef struct {
  driver_t *driver;

  /** Nothing is sent; every statement is written to standard output. */
  bool dryRun;

  /**
   * Run with --ignore-on-init: the database already has what the migrations
   * made, and they are only being recorded. A migration written for that
   * returns from `up` early: `if (db->ignoreOnInit) return 0;`
   */
  bool ignoreOnInit;

  /** The first thing that went wrong, and the reason every later call is a no-op. */
  char error[512];
  bool failed;
} migrator_t;

/* ------------------------------------------------------------- schema */

int migrator_t__createTable(migrator_t *self, const char *table, json_t spec);
int migrator_t__dropTable(migrator_t *self, const char *table);
int migrator_t__dropTableIfExists(migrator_t *self, const char *table);
int migrator_t__renameTable(migrator_t *self, const char *from, const char *to);

int migrator_t__addColumn(migrator_t *self, const char *table,
                          const char *column, json_t spec);
int migrator_t__removeColumn(migrator_t *self, const char *table,
                             const char *column);
int migrator_t__renameColumn(migrator_t *self, const char *table,
                             const char *from, const char *to);
int migrator_t__changeColumn(migrator_t *self, const char *table,
                             const char *column, json_t spec);

/**
 * `columns` is an array of names: `db->addIndex("pets", "pets_name",
 * ["name"])`. A column may also be node's `{name, DESC, opclass}` -
 * `{name: "born", DESC: true}` - or, on MySQL, `{name, length}` for a prefix.
 */
int migrator_t__addIndex(migrator_t *self, const char *table, const char *name,
                         json_t columns);
int migrator_t__addUniqueIndex(migrator_t *self, const char *table,
                               const char *name, json_t columns);

/**
 * An index with what it says besides its columns, node's addIndex with an
 * options object - every key optional:
 *
 *   db->addIndexWith("files", "files_by_dir", ["dir", "name"],
 *                    {unique: true, where: "deleted_at IS NULL",
 *                     storing: ["size", "mime"]});
 *
 * - `unique`: as addUniqueIndex
 * - `where`: a partial index; the predicate is SQL, written as it is
 *   (PostgreSQL, CockroachDB, SQLite)
 * - `storing`: columns kept in the index, read without the table - a
 *   covering index: CockroachDB's STORING, PostgreSQL's INCLUDE (11 and up)
 * - `inverted`: CockroachDB's INVERTED index
 *
 * A database that cannot say one of them refuses the index with a reason,
 * as it refuses an option it does not know.
 */
int migrator_t__addIndexWith(migrator_t *self, const char *table,
                             const char *name, json_t columns, json_t options);
int migrator_t__removeIndex(migrator_t *self, const char *table,
                            const char *name);

/**
 * `mapping` is `{local: "foreign"}` - the column here to the column there -
 * and `rules` may say `{onDelete: "CASCADE", onUpdate: "RESTRICT"}`.
 */
int migrator_t__addForeignKey(migrator_t *self, const char *table,
                              const char *referenced, const char *name,
                              json_t mapping, json_t rules);
int migrator_t__removeForeignKey(migrator_t *self, const char *table,
                                 const char *name);

/* --------------------------------------------------------------- data */

/** `db->insert("pets", {name: "kurbel", age: 3})` */
int migrator_t__insert(migrator_t *self, const char *table, json_t row);

/** A statement written by hand. Taken by value and released here. */
int migrator_t__run(migrator_t *self, sql_t query);

/** Text sent as it is, for what the SQL literal cannot hold: DDL, `DO $$`. */
int migrator_t__runSql(migrator_t *self, const char *text);

/**
 * The rows a query answers, as an array of objects keyed by column name.
 *
 *   json_t pets = db->all(SQL`select id, name from pets`);
 *   defer pets.release();
 *
 *   for (int i = 0; i < pets.count(); ++i)
 *     greet(pets[i].name);
 *
 * The query is taken by value and released here. The rows are the caller's.
 */
json_t migrator_t__all(migrator_t *self, sql_t query);

/* ------------------------------------------------------------ the rest */

/** Whether a call has failed, and why. */
bool migrator_t__hasFailed(migrator_t *self);
const char *migrator_t__lastError(migrator_t *self);

/** Fails the migration on purpose: `return db->fail(TEXT\`no ${table}\`);` */
int migrator_t__fail(migrator_t *self, text_t why);

/** "pg", "sqlite3" - for a migration that has to differ by database. */
const char *migrator_t__dialect(migrator_t *self);

/* ---------------------------------------------------------- migrations */

typedef int (*dbm_step_t)(migrator_t *db);

/**
 * What a v2 migration is handed - node's `_meta: {version: 2}`.
 *
 * A v2 migration has no `down`. Every change it makes is learned: the schema
 * it builds is kept in node's state table, and so is how to undo each step,
 * which is what `down` - and a rollback when one fails halfway - runs
 * backwards. That is why it may only change the schema: a statement written
 * by hand cannot be undone by anybody but the person who wrote it, so there
 * is no `runSql` here, as there is none in node's v2.
 *
 *   static int migrate(schema_t *db) {
 *     db->createTable("pets", {id: {type: "int", primaryKey: true}});
 *     return db->addIndex("pets", "pets_id_idx", ["id"]);
 *   }
 *
 *   DBM_MIGRATION_V2(migrate)
 *
 * Every table it creates gets a column `__dbmigrate__flag`, as node's do.
 */
typedef struct schema_t schema_t;

/** What db->adopt() answers: the instructions declaring objects, adopting. */
typedef struct {
  schema_t *db;
} schema_adopt_t;

typedef int (*dbm_v2_t)(schema_t *db);

int schema_t__createTable(schema_t *self, const char *table, json_t spec);
int schema_t__dropTable(schema_t *self, const char *table);

/**
 * With { irreversible: true }, a drop of an object the schema does not know -
 * made by a v1 migration or by hand - is sent and recorded as one that cannot
 * be undone: down refuses the migration, and a failure does not roll it back.
 */
int schema_t__dropTableWith(schema_t *self, const char *table, json_t options);
int schema_t__removeForeignKeyWith(schema_t *self, const char *table,
                                   const char *name, json_t options);

/**
 * Objects made outside v2 migrations, declared to the schema without sending
 * anything - db->adopt()->createTable("legacy", {...}). Afterwards v2
 * migrations treat them as their own; undoing the migration forgets them
 * again and leaves them in the database. node's db.adopt.
 */
schema_adopt_t *schema_t__adopt(schema_t *self);
int schema_adopt_t__createTable(schema_adopt_t *self, const char *table,
                                json_t spec);
int schema_adopt_t__addColumn(schema_adopt_t *self, const char *table,
                              const char *column, json_t spec);
int schema_adopt_t__addIndex(schema_adopt_t *self, const char *table,
                             const char *name, json_t columns);
int schema_adopt_t__addUniqueIndex(schema_adopt_t *self, const char *table,
                                   const char *name, json_t columns);
int schema_adopt_t__addIndexWith(schema_adopt_t *self, const char *table,
                                 const char *name, json_t columns,
                                 json_t options);
int schema_adopt_t__addForeignKey(schema_adopt_t *self, const char *table,
                                  const char *referenced, const char *name,
                                  json_t mapping, json_t rules);
int schema_t__renameTable(schema_t *self, const char *from, const char *to);
int schema_t__addColumn(schema_t *self, const char *table, const char *column,
                        json_t spec);
int schema_t__removeColumn(schema_t *self, const char *table,
                           const char *column);

/**
 * A NOT NULL column cannot be dropped without saying how it comes back:
 * `{columnStrategy: "defaultValue", passthrough: {defaultValue: 0}}` adds it
 * again with that default, `{columnStrategy: "delay"}` renames it out of the
 * way instead of dropping it, as node does.
 */
int schema_t__removeColumnWith(schema_t *self, const char *table,
                               const char *column, json_t options);
int schema_t__renameColumn(schema_t *self, const char *table, const char *from,
                           const char *to);
int schema_t__changeColumn(schema_t *self, const char *table,
                           const char *column, json_t spec);
int schema_t__addIndex(schema_t *self, const char *table, const char *name,
                       json_t columns);
int schema_t__addUniqueIndex(schema_t *self, const char *table,
                             const char *name, json_t columns);

/**
 * As migrator_t's addIndexWith. The options are learned as node 1.8.2 keeps
 * them - `u`, `v` (inverted), `w` (where) - and the stored columns under `s`,
 * so an index removed by a later migration, or with its table, comes back
 * with all of them. Columns written as `{name, DESC, opclass}` are kept as
 * they are in `c`, as node's cockroachdb driver keeps them.
 */
int schema_t__addIndexWith(schema_t *self, const char *table, const char *name,
                           json_t columns, json_t options);
int schema_t__removeIndex(schema_t *self, const char *table, const char *name);
int schema_t__addForeignKey(schema_t *self, const char *table,
                            const char *referenced, const char *name,
                            json_t mapping, json_t rules);
int schema_t__removeForeignKey(schema_t *self, const char *table,
                               const char *name);

/**
 * A table or column the application stops using, marked in this migration's
 * release - node's db.deprecateTable and db.deprecateColumn. With the next
 * release it is renamed out of the way, after `releases` of them (4) it is
 * dropped: with {drop: "auto"} by itself, otherwise when a migration calls
 * dropDeprecated. A NOT NULL column is relaxed first.
 *
 *   db->deprecateTableWith("legacy_orders", {releases: 2, drop: "auto"});
 *   db->deprecateColumn("users", "fax");
 */
int schema_t__deprecateTable(schema_t *self, const char *table);
int schema_t__deprecateTableWith(schema_t *self, const char *table,
                                 json_t options);
int schema_t__deprecateColumn(schema_t *self, const char *table,
                              const char *column);
int schema_t__deprecateColumnWith(schema_t *self, const char *table,
                                  const char *column, json_t options);

/** Every deprecation that is due dropped - or the one named, due or not. */
int schema_t__dropDeprecated(schema_t *self);
int schema_t__dropDeprecatedTable(schema_t *self, const char *table);
int schema_t__dropDeprecatedColumn(schema_t *self, const char *table,
                                   const char *column);

bool schema_t__hasFailed(schema_t *self);
const char *schema_t__lastError(schema_t *self);
int schema_t__fail(schema_t *self, text_t why);

/**
 * What a dml migration is handed - node's `_meta: {version: 2, type: 'dml'}`.
 *
 * A dml migration changes data instead of the schema, and every instruction
 * is a step recorded with what reverts it, as a v2 migration's are:
 *
 *   static int migrate(dml_t *db) {
 *     db->updateWith("pets", {kind: "dog"}, {kind: "hound"}, {batch: 500});
 *     db->deleteWith("pets", {kind: "fish"}, {mode: "soft", column: "deleted_at"});
 *     return db->insert("kinds", [{name: "dog"}, {name: "cat"}]);
 *   }
 *
 *   DBM_MIGRATION_DML(migrate)
 *
 * - insert: the rows carry the step in their __dbmigrate__flag column, and
 *   reverting deletes them again
 * - update, delete: the rows are copied into a backup table first and
 *   restored from it; then changed in batches by their key, with the progress
 *   kept, so an interrupted run continues where it stopped
 * - delete in soft mode: the rows stay, with the time in a column of yours
 *   and a mark in their flag; purge deletes them for good later
 * - runSql: reverted by the SQL given with {revert: "..."}
 *
 * `where` is an object - {status: "old", id: [1, 2], gone: null} - a SQL
 * text, or [sql, params] with `?` for the parameters. Each step, and each
 * batch of one, runs in a transaction of its own unless the migration says
 * {transactions: false}. Anything with {irreversible: true} runs without
 * being recorded for reverting, and the migration can not be reverted then.
 */
typedef struct dml_t dml_t;

typedef int (*dbm_dml_t)(dml_t *db);

/** Rows as objects, an array of them, or {columns, data}. */
int dml_t__insert(dml_t *self, const char *table, json_t rows);
int dml_t__insertWith(dml_t *self, const char *table, json_t rows,
                      json_t options);

/** Column names, and one row of values or an array of them. */
int dml_t__insertColumns(dml_t *self, const char *table, json_t columns,
                         json_t values);
int dml_t__insertColumnsWith(dml_t *self, const char *table, json_t columns,
                             json_t values, json_t options);

/** Options: batch, key ("id" or ["a", "b"]), irreversible. */
int dml_t__update(dml_t *self, const char *table, json_t set, json_t where);
int dml_t__updateWith(dml_t *self, const char *table, json_t set, json_t where,
                      json_t options);

/**
 * Options: mode "copy" (the default) or "soft"; batch, key, irreversible;
 * in soft mode column, value (CURRENT_TIMESTAMP by default) and purge - true,
 * or {releases, drop} - for purging the rows with a later release.
 */
int dml_t__delete(dml_t *self, const char *table, json_t where);
int dml_t__deleteWith(dml_t *self, const char *table, json_t where,
                      json_t options);

/**
 * The rows deleted in soft mode, deleted for good: by the migration named,
 * or by all of them with NULL. It can not be reverted. Options: key, batch.
 */
int dml_t__purge(dml_t *self, const char *table, const char *migration);
int dml_t__purgeWith(dml_t *self, const char *table, const char *migration,
                     json_t options);

/** {revert: "sql"} or {revert: ["sql", [params]]}, or {irreversible: true}. */
int dml_t__runSql(dml_t *self, const char *sql, json_t options);

/** The same with parameters, `?` in the SQL. */
int dml_t__runSqlWith(dml_t *self, const char *sql, json_t params,
                      json_t options);

/**
 * The backups of update and delete dropped: of the migrations they are due
 * for, or of the one named, due or not. Those migrations can not be
 * reverted afterwards, and neither can this one.
 */
int dml_t__dropBackups(dml_t *self, const char *migration);

/** Reading is no step: rows as objects. */
json_t dml_t__all(dml_t *self, sql_t query);

int dml_t__fail(dml_t *self, text_t why);
bool dml_t__hasFailed(dml_t *self);

/**
 * Makes a migration that is known only by its file into one that can run -
 * the launcher compiles it and opens it, and its DBM_MIGRATION fills in `up`
 * and `down`. Answers whether that worked, having said why when it did not.
 */
typedef bool (*dbm_load_t)(const char *file, const char *name);

typedef struct {
  /** As node db-migrate records it: the file name without `.c`, after a `/`. */
  char name[256];
  dbm_step_t up;
  dbm_step_t down;

  /** For one registered by `dbmRegisterLazily`: where it is and how to load it. */
  char file[1024];
  dbm_load_t load;

  /**
   * A migration written as SQL rather than as code: what `up` and `down`
   * send, in place of the two functions. Owned by the entry.
   */
  char *upSql;
  char *downSql;

  /** A v2 migration: one function, and `down` is learned from it. */
  dbm_v2_t migrate;

  /**
   * A v1 migration that runs without the transaction around it - node's
   * `_meta.transactions: false`, for what cannot run inside one, such as
   * PostgreSQL's CREATE INDEX CONCURRENTLY. Its record is written on its own.
   */
  bool noTransaction;

  /**
   * What a v2 migration that a previous run left unfinished does next -
   * node's `_meta.recovery`: "skip" (NULL) leaves the steps that ran and
   * carries on after them, "rollback" undoes them and runs it again.
   */
  const char *recovery;

  /** A dml migration: one function, and every step records its revert. */
  dbm_dml_t dml;

  /** node's `_meta.release`: the label of the release it starts, or NULL. */
  const char *release;

  /** node's `_meta.background`, for a dml migration run by `work`, and
      `_meta.blocking`: the jobs after it wait until it is done. */
  bool background;
  bool blocking;

  /** What is wrong with its `_meta`, said when it would run, or NULL. */
  const char *invalid;
} dbm_migration_t;

/**
 * Called by `DBM_MIGRATION` before main runs - or when a shared object
 * holding the migration is opened, which is how the development launcher
 * loads one it has just compiled. The name comes from the file.
 */
void dbmRegister(const char *file, dbm_step_t up, dbm_step_t down);

/**
 * A migration known by its file and not loaded yet, named by `as` - a path
 * ending in `migrations/[scope/]<name>.c`, which may differ from `file` when
 * the directory is called something else.
 *
 * Which ones have to run is the database's to say, and the walker loads
 * exactly those - so a project with three hundred migrations and a database
 * at the two hundred and ninety-ninth compiles one of them, not three
 * hundred.
 */
void dbmRegisterLazily(const char *as, const char *file, dbm_load_t load);

/** Makes sure a migration's steps are there, loading it if it was registered lazily. */
bool dbmLoaded(const dbm_migration_t *migration);

/**
 * A migration written as SQL: `migrations/sqls/<name>-up.sql` and
 * `<name>-down.sql`, the files node db-migrate's `create --sql-file` makes.
 * `file` is any path whose last part is the migration's name, with or without
 * `-up.sql`; the texts are copied.
 */
void dbmRegisterSql(const char *file, const char *up, const char *down);

/**
 * A loader for `dbmRegisterLazily`: reads `<name>-up.sql` and the
 * `-down.sql` beside it. A missing down file is a migration that cannot be
 * undone, which `down` then says rather than doing nothing.
 */
bool dbmLoadSqlFiles(const char *upFile, const char *name);

/**
 * A migration in one SQL file, as db-migrate-plugin-sql writes them: a line
 * `-- up`, its SQL, and optionally a line `-- down` and its SQL - nothing
 * but comments before the first, no section twice. Each section trimmed,
 * as a new string; a missing down is "". False, with the reason.
 */
bool dbmSqlSections(const char *text, const char *file, char **up,
                    char **down, char *why, size_t room);

/** A loader for `dbmRegisterLazily`: one such file. */
bool dbmLoadSqlMigration(const char *file, const char *name);

/* --------------------------------------------------------------- seeds */

/**
 * A static seed - data for development and tests, run again whenever asked:
 *
 *   static int seed(seed_t *db) {
 *     return db->insert("owners", [{id: 1, name: "Ann"}]);
 *   }
 *   DBM_SEED(seed)
 *
 * in seeds/<name>.c. It inserts into tables made by v2 migrations, marking
 * every row, so running it again or `seed down` removes them first.
 */
typedef struct seed_t seed_t;
typedef int (*dbm_seed_fn)(seed_t *db);

void dbmRegisterSeed(const char *file, dbm_seed_fn seed);

#define DBM_SEED(seed)                                                         \
  __attribute__((constructor)) static void dbmRegisterThisSeed__(void) {     \
    dbmRegisterSeed(__FILE__, seed);                                           \
  }

/** Rows in any of node's forms: an object, an array of them, {columns, data}. */
int seed_t__insert(seed_t *self, const char *table, json_t rows);

/** Column names, and one row of values or an array of them. */
int seed_t__insertColumns(seed_t *self, const char *table, json_t columns,
                          json_t values);

json_t seed_t__all(seed_t *self, sql_t query);
int seed_t__fail(seed_t *self, text_t why);

/**
 * A scope's config.json, compiled in by build-app.sh for a program that has
 * no migrations directory beside it; the file wins where there is one.
 */
void dbmRegisterScopeConfig(const char *scope, const char *json);
const char *dbmScopeConfig(const char *scope);

/** Every migration registered so far, sorted by name. */
const dbm_migration_t *dbmMigrations(size_t *count);

/** Forgets them, so a launcher can load a fresh set. */
void dbmForgetMigrations(void);

#define DBM_MIGRATION(up, down)                                                \
  __attribute__((constructor)) static void dbmRegisterThisFile__(void) {     \
    dbmRegister(__FILE__, up, down);                                           \
  }

void dbmRegisterWithoutTransaction(const char *file, dbm_step_t up,
                                   dbm_step_t down);

/** A v1 migration without the transaction around it. */
#define DBM_MIGRATION_NO_TRANSACTION(up, down)                                 \
  __attribute__((constructor)) static void dbmRegisterThisFile__(void) {     \
    dbmRegisterWithoutTransaction(__FILE__, up, down);                         \
  }

void dbmRegisterV2(const char *file, dbm_v2_t migrate);

#define DBM_MIGRATION_V2(migrate)                                              \
  __attribute__((constructor)) static void dbmRegisterThisFile__(void) {     \
    dbmRegisterV2(__FILE__, migrate);                                          \
  }

void dbmRegisterV2Recovering(const char *file, dbm_v2_t migrate,
                             const char *recovery);

/**
 * A v2 migration that says how it is resumed after an interrupted run -
 * `DBM_MIGRATION_V2_RECOVERY(migrate, "rollback")` - as node's
 * `_meta: {version: 2, recovery: 'rollback'}`.
 */
#define DBM_MIGRATION_V2_RECOVERY(migrate, recovery)                           \
  __attribute__((constructor)) static void dbmRegisterThisFile__(void) {     \
    dbmRegisterV2Recovering(__FILE__, migrate, recovery);                      \
  }

void dbmRegisterDml(const char *file, dbm_dml_t migrate);

#define DBM_MIGRATION_DML(migrate)                                             \
  __attribute__((constructor)) static void dbmRegisterThisFile__(void) {     \
    dbmRegisterDml(__FILE__, migrate);                                         \
  }

/**
 * What node's `_meta` says besides the version, given as an object to a
 * migration registered already: release, recovery, transactions, background
 * and type. The _WITH forms below are the way to say it:
 *
 *   DBM_MIGRATION_V2_WITH(migrate, {release: "r2", recovery: "rollback"})
 *   DBM_MIGRATION_DML_WITH(migrate, {transactions: false})
 */
void dbmRegisterMeta(const char *file, json_t meta);

#define DBM_MIGRATION_WITH(up, down, ...)                                      \
  __attribute__((constructor)) static void dbmRegisterThisFile__(void) {     \
    dbmRegister(__FILE__, up, down);                                           \
    dbmRegisterMeta(__FILE__, __VA_ARGS__);                                    \
  }

#define DBM_MIGRATION_V2_WITH(migrate, ...)                                    \
  __attribute__((constructor)) static void dbmRegisterThisFile__(void) {     \
    dbmRegisterV2(__FILE__, migrate);                                          \
    dbmRegisterMeta(__FILE__, __VA_ARGS__);                                    \
  }

#define DBM_MIGRATION_DML_WITH(migrate, ...)                                   \
  __attribute__((constructor)) static void dbmRegisterThisFile__(void) {     \
    dbmRegisterDml(__FILE__, migrate);                                         \
    dbmRegisterMeta(__FILE__, __VA_ARGS__);                                    \
  }

/* ------------------------------------------------------------- drivers */

/**
 * Opens a connection from a configuration object - one entry of a
 * database.json, already resolved. Answers NULL and writes the reason into
 * `why` when it cannot.
 */
typedef driver_t *(*dbm_open_t)(json_t config, char *why, size_t room);

/** A driver says it exists, by name. Called from its own constructor. */
void dbmRegisterDriver(const char *name, dbm_open_t open);

/**
 * Where drivers that are not linked in are loaded from, as
 * `libdbmigrate-<name>.so`. NULL - the default - loads nothing, which is
 * right for a program with its drivers compiled in; the launcher sets it.
 */
extern const char *dbmDriverDirectory;

/** Opens a connection with the driver the configuration names. */
driver_t *dbmOpen(json_t config, char *why, size_t room);

void dbmClose(driver_t *driver);

/* ------------------------------------------------------------- running */

/**
 * The commands, as the command line spells them.
 *
 *   up [name]       run what has not been run, up to and including name
 *   down [name]     undo the last one - or everything after name
 *   sync name       up or down, whichever reaches name
 *   reset           undo everything
 *   check           list what has not been run
 *
 * `-c n` limits up and down to n migrations. A name may be cut short: a
 * timestamp, or the start of one, is a destination too.
 *
 * Answers 0 when it did what was asked.
 */
int dbmUp(driver_t *driver, size_t count, const char *destination,
          bool dryRun);
int dbmDown(driver_t *driver, size_t count, const char *destination,
            bool dryRun);
int dbmReset(driver_t *driver, bool dryRun);
int dbmSync(driver_t *driver, const char *destination, bool dryRun);

/** node's `fix`: the state rebuilt from the v2 migrations that ran. */
int dbmFix(driver_t *driver, bool backup, bool dryRun);

/**
 * The scope the commands work in: "" or NULL for migrations/ itself, a
 * directory under it otherwise - what `up:billing` names.
 */
void dbmUseScope(const char *scope);

/** `--ignore-completed-migrations`: every command as if nothing had run. */
void dbmIgnoreCompleted(bool ignore);

/**
 * node's rc files merged - /etc, ~, the first .db-migraterc from here
 * upwards, $config, db-migrate_* variables - as one object, the caller's to
 * release.
 */
json_t dbmRunControl(void);
int dbmCheck(driver_t *driver);

/**
 * What is pending, the latest release, the lock and the migration it was
 * interrupted in, the background jobs, and what is deprecated or due to be
 * purged or dropped - node's `status`, as its text. Changes nothing.
 */
int dbmStatus(driver_t *driver);

/**
 * What dbmMigrateUp is told besides the connection; zeroed is node's
 * defaults: tables `migrations` and `migrations_state`, a lock taken over
 * after 60000 ms untouched, looked at every 1000 ms.
 */
typedef struct {
  const char *migrationTable;
  const char *stateTable;
  long lockTimeout;
  long lockInterval;
  bool verbose;

  /**
   * node's `deprecation` for the releases, as JSON - {"releases": 2,
   * "drop": "auto"} - or NULL for node's defaults, 4 releases, by hand.
   */
  const char *deprecation;
} dbm_options_t;

/**
 * Every migration this program has that the database has not run, as
 * `up` does it: a connection, a second one for node's state, the lock with
 * its heartbeat, the migrations, and everything closed again. For a program
 * that migrates itself when it starts, with the migrations compiled in.
 *
 * `config` is one connection, as an environment of database.json says it,
 * `tunnel` included; it is not released. Blocks until it is done. Answers 0,
 * or -1 with the reason in `why`.
 */
int dbmMigrateUp(json_t config, const dbm_options_t *options, char *why,
                 size_t room);

/**
 * How the background jobs are run - node's executeWork options; zeroed is
 * its defaults. `done` and `failed` say afterwards how it went.
 */
typedef struct {
  /** Jobs at once, each in a process of its own with its own connections (1). */
  long parallel;

  /** Milliseconds between two batches of a job (0), rows in a batch (1000). */
  long pause;
  long batch;

  /** Milliseconds between looking for jobs while there are none (5000). */
  long interval;

  /** A job its worker did not renew for this long is taken over (60000). */
  long timeout;

  /** Go on looking for jobs when there are none, until dbmWorkStop. */
  bool watch;

  /** Only say which jobs would run. */
  bool dryRun;

  long done;
  long failed;
} dbm_work_t;

/**
 * The background jobs run - node's executeWork, and `migrate work`. Blocks
 * until there are none, or with `watch` until dbmWorkStop; answers -1 with
 * the reason when a job failed or the worker could not go on.
 */
int dbmWork(json_t config, const dbm_options_t *options, dbm_work_t *work,
            char *why, size_t room);

/**
 * The jobs stopped after their current batch, to go on with the next run.
 * Safe in a signal handler.
 */
void dbmWorkStop(void);

/**
 * `db-migrate up -e dev --count 2`, read the way node db-migrate reads it:
 * database.json in the working directory or `--config`, the environment from
 * `-e` or `NODE_ENV` or `dev`, and `DATABASE_URL` when there is no file.
 */
int dbmCli(int argc, char **argv);

#endif
