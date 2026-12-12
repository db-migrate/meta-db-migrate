#ifndef DB_MIGRATE_DRIVER_DEFINED
#define DB_MIGRATE_DRIVER_DEFINED

/**
 * What a driver is, for the people writing one.
 *
 * db-migrate-base is a class drivers extend: it writes the SQL every database
 * agrees on, a driver overrides what its database says differently, and
 * `this._super(...)` reaches the generic version. Here the same thing is a
 * struct of functions:
 *
 *   driver_t *pg = dbmDriverNew("pg", sizeof(pg_t));
 *
 *   pg->runSql      = pgRunSql;          // what every driver has to bring
 *   pg->mapDataType = pgMapDataType;     // and what it says differently
 *
 * `dbmDriverNew` fills every slot with the generic version first, so a driver
 * only names the ones it changes. The generic versions are ordinary functions
 * declared below, so `_super` is calling one by name:
 *
 *   static const char *pgMapDataType(driver_t *self, const char *type) {
 *     if (strcmp(type, "datetime") == 0) return "TIMESTAMP";
 *     return dbmBaseMapDataType(self, type);
 *   }
 *
 * Every generic function reaches the others through `self`, the way the
 * JavaScript reached them through `this` - so `dbmBaseCreateTable` asks
 * `self->columnDef` for each column, and a driver that overrides only
 * `columnDef` changes what `createTable` writes. That is the whole of the
 * inheritance db-migrate ever used, and none of it needs a class.
 *
 * What differs from base: one signature per operation instead of the
 * arguments-sniffing overloads, results through the return value rather than
 * a callback, and capabilities as fields rather than `typeof` probes.
 */

#include "db_migrate.h"

#include <pthread.h>


/** Per column, what `columnDef` was asked to write and what it decided. */
typedef struct {
  /** The only primary key column, so the key goes on the column itself. */
  bool soleKey;
} dbm_column_options_t;

struct driver_t {

  /** "pg", "sqlite3" - what `migrator_t.dialect()` answers. */
  const char *name;

  /** Where the last failure is described. */
  char error[512];

  /** Set by the walker for a dry run; every statement is printed instead. */
  bool dryRun;

  /** Every statement is printed as well as sent - `--verbose`. */
  bool verbose;

  /** `--ignore-on-init`, handed to every migration as migrator_t's. */
  bool ignoreOnInit;

  /**
   * The statement that failed last, and what the database said about it
   * besides its message - node's err.sql, err.position and the diagnostic
   * fields, as `code: 42P07` lines. Cleared before every statement; a
   * driver fills the fields and the position, dbmSend the statement.
   */
  char *failedSql;
  long failedPosition;
  char failedFields[768];

  /**
   * Set by createTable and addColumn once their main statement went through,
   * before the foreign keys that follow it - node's driver signal. A v2
   * migration failing at that step then knows the table or column is there
   * and has to be undone. Cleared before every v2 step.
   */
  bool signaled;

  /**
   * Whether `removeColumn` may be given a recreation strategy for a NOT NULL
   * column - node's `_meta.supports.columnStrategies`.
   */
  bool columnStrategies;

  /**
   * The connection node's state is kept through, and the table it is kept
   * in. Set by the command line; v2 migrations and the lock need it.
   */
  struct dbm_state_t *state;

  /**
   * No transaction around a migration - `--non-transactional`, for what a
   * database refuses to do inside one, like PostgreSQL's CREATE INDEX
   * CONCURRENTLY. The record is still written after the migration.
   */
  bool noTransactions;

  /**
   * Set on the connection node's state is kept through: its statements one
   * at a time, because the lock's heartbeat writes through it from a thread
   * of its own, and no client library takes two at once.
   */
  pthread_mutex_t *serial;

  /** The table the walker keeps its records in. */
  const char *migrationTable;

  /**
   * Foreign keys are written into the column - `REFERENCES t (c)` - rather
   * than added afterwards with `ALTER TABLE ... ADD CONSTRAINT`, which SQLite
   * does not have. A capability rather than an override, because the generic
   * versions ask it in three places and none of them is a slot.
   */
  bool inlineForeignKeys;

  /**
   * What an index may say besides its columns, asked by the generic
   * `addIndex`, which refuses what the database does not have: a predicate
   * (`where`), INVERTED, and columns stored in the index (`storing`) under
   * the word written for them - CockroachDB's `STORING`, PostgreSQL's
   * `INCLUDE`, NULL where there is none.
   */
  bool partialIndexes;
  bool invertedIndexes;
  const char *indexStoring;

  /* ------------------------------------------- what a driver must bring */

  /** One or more statements, nothing back. 0 when every one of them worked. */
  int (*runSql)(driver_t *self, const char *text);

  /** A statement with parameters. `rows` may be NULL when nothing is wanted. */
  int (*query)(driver_t *self, const sql_t *query, json_t *rows);

  void (*close)(driver_t *self);

  /* -------------------------------- transactions, BEGIN/COMMIT by default */

  int (*startMigration)(driver_t *self);
  int (*endMigration)(driver_t *self);
  int (*abortMigration)(driver_t *self);

  /* ------------------------------------------ the pieces SQL is made of */

  /** `string` -> `VARCHAR`. Unknown names go through upper-cased. */
  const char *(*mapDataType)(driver_t *self, const char *type);

  /** An identifier, quoted the way this database quotes them. */
  void (*quoteName)(driver_t *self, dbm_text_t *out, const char *name);

  /** A string constant, quoted the way this database quotes them. */
  void (*quoteText)(driver_t *self, dbm_text_t *out, const char *text);

  /** `"name" VARCHAR (64) NOT NULL DEFAULT 'x'` for one column. */
  int (*columnDef)(driver_t *self, dbm_text_t *out, const char *table,
                   const char *column, json_t spec,
                   const dbm_column_options_t *options);

  /** What goes after the type: keys, NOT NULL, UNIQUE, DEFAULT. */
  int (*columnConstraint)(driver_t *self, dbm_text_t *out, const char *table,
                          const char *column, json_t spec,
                          const dbm_column_options_t *options);

  /** A value from a document, as a literal in SQL. */
  int (*valueLiteral)(driver_t *self, dbm_text_t *out, json_t value);

  /**
   * What goes after the closing parenthesis of a CREATE TABLE written as
   * `{columns: {...}, engine: "InnoDB"}` - MySQL's ENGINE and CHARSET,
   * CockroachDB's row TTL. Nothing by default.
   */
  int (*tableOptions)(driver_t *self, dbm_text_t *out, const char *table,
                      json_t spec);

  /* ---------------------------------------------------------- schema */

  int (*createTable)(driver_t *self, const char *table, json_t spec);
  int (*dropTable)(driver_t *self, const char *table, bool ifExists);
  int (*renameTable)(driver_t *self, const char *from, const char *to);

  int (*addColumn)(driver_t *self, const char *table, const char *column,
                   json_t spec);
  int (*removeColumn)(driver_t *self, const char *table, const char *column);
  int (*renameColumn)(driver_t *self, const char *table, const char *from,
                      const char *to);
  int (*changeColumn)(driver_t *self, const char *table, const char *column,
                      json_t spec);

  /**
   * `columns` are names or node's `{name, DESC, opclass}`, each written by
   * `indexColumn`. `options` is an object - `{unique, inverted, where,
   * storing}`, every key optional, `storing` a name or a list of them - or
   * nothing for a plain index. `where` is SQL, written as it is.
   */
  int (*addIndex)(driver_t *self, const char *table, const char *name,
                  json_t columns, json_t options);
  int (*removeIndex)(driver_t *self, const char *table, const char *name);

  int (*addForeignKey)(driver_t *self, const char *table,
                       const char *referenced, const char *name,
                       json_t mapping, json_t rules);
  int (*removeForeignKey)(driver_t *self, const char *table, const char *name);

  int (*insert)(driver_t *self, const char *table, json_t row);

  /* -------------------------------------------------------- databases */

  /** `db:create` and `db:drop`, on a connection that names no database. */
  int (*createDatabase)(driver_t *self, const char *name, bool ifNotExists);
  int (*dropDatabase)(driver_t *self, const char *name, bool ifExists);

  /* ------------------------------------------------------- bookkeeping */

  int (*createMigrationsTable)(driver_t *self);

  /** The ones already run, oldest first: rows of `{name: "/2026...-x"}`. */
  int (*loadedMigrations)(driver_t *self, json_t *names);

  int (*addMigrationRecord)(driver_t *self, const char *name);
  int (*deleteMigrationRecord)(driver_t *self, const char *name);

  /* ---------------------------------------------------------- reserved */

  /**
   * Room for what comes later, so that it does not move anything.
   *
   * A driver puts driver_t first in a struct of its own, so a field added
   * anywhere in here, even last, moves the driver's fields behind it, and a
   * driver built against the older header writes into the new one. That is
   * why ABI 2 had to be a new number. What is added from here on takes one
   * of these slots instead, from the front, as a member of the same size - a
   * function, a pointer, or a capability that fits in one - and the struct
   * keeps its size and every offset.
   *
   * A slot is zero until something fills it: dbmDriverNew allocates the
   * driver zeroed and, from the version that names a slot, puts the generic
   * function there. A driver built before that never touches it, and so has
   * the generic behaviour, which is what a driver that knows nothing about
   * a new operation should have.
   *
   * Taken so far, from the front, by 0.8: setTableOptions and indexColumn.
   */

  /**
   * Table options of a table that is there, set or reset - node's
   * setTableOptions: `{expireAfter: "30 days"}`, null resetting one. The
   * generic version refuses, as every database but CockroachDB has none.
   */
  int (*setTableOptions)(driver_t *self, const char *table, json_t options);

  /**
   * One column of an index, as `addIndex` lists them: a name, or node's
   * `{name, DESC, opclass, length}` - `DESC: true` for DESC, `false` for ASC,
   * an operator class, a prefix length. The generic version writes the name
   * and the order and refuses the rest; PostgreSQL's writes an operator class
   * as well, MySQL's a length - see dbmIndexColumn.
   */
  int (*indexColumn)(driver_t *self, dbm_text_t *out, const char *index,
                     json_t column);

  /* the slots still free */
  void *reserved[14];
};

/**
 * A driver with every slot set to the generic version, and `size` bytes for
 * the driver's own state behind it - `size` is the size of a struct whose
 * first member is a `driver_t`, the way C has always done inheritance.
 * `runSql`, `query` and `close` are left failing: no database agrees on those.
 */
driver_t *dbmDriverNew(const char *name, size_t size);

/**
 * Writes a reason into `self->error`. Answers -1, so a failure is one line:
 *
 *   return dbmFail(self, TEXT`index ${name} on ${table} with no columns`);
 */
int dbmFail(driver_t *self, text_t why);

/* the generic versions, for a driver to call as its `_super` */

const char *dbmBaseMapDataType(driver_t *self, const char *type);
void dbmBaseQuoteName(driver_t *self, dbm_text_t *out, const char *name);
void dbmBaseQuoteText(driver_t *self, dbm_text_t *out, const char *text);
int dbmBaseColumnDef(driver_t *self, dbm_text_t *out, const char *table,
                     const char *column, json_t spec,
                     const dbm_column_options_t *options);
int dbmBaseColumnConstraint(driver_t *self, dbm_text_t *out, const char *table,
                            const char *column, json_t spec,
                            const dbm_column_options_t *options);
int dbmBaseValueLiteral(driver_t *self, dbm_text_t *out, json_t value);
int dbmBaseTableOptions(driver_t *self, dbm_text_t *out, const char *table,
                        json_t spec);

/**
 * ` DEFAULT ...` for a column's `defaultValue`: a value, `{special:
 * "CURRENT_TIMESTAMP"}`, or `{raw: "now()"}` written as it is. For a driver
 * that writes its own constraints and still wants the same defaults.
 */
int dbmBaseDefault(driver_t *self, dbm_text_t *out, json_t value);

/** ` REFERENCES "t" ("c") ON DELETE ...`, for a driver with inline keys. */
int dbmBaseReferences(driver_t *self, dbm_text_t *out, const char *table,
                      const char *column, json_t key);

int dbmBaseStartMigration(driver_t *self);
int dbmBaseEndMigration(driver_t *self);
int dbmBaseAbortMigration(driver_t *self);

int dbmBaseCreateTable(driver_t *self, const char *table, json_t spec);
int dbmBaseDropTable(driver_t *self, const char *table, bool ifExists);
int dbmBaseRenameTable(driver_t *self, const char *from, const char *to);
int dbmBaseAddColumn(driver_t *self, const char *table, const char *column,
                     json_t spec);
int dbmBaseRemoveColumn(driver_t *self, const char *table, const char *column);
int dbmBaseRenameColumn(driver_t *self, const char *table, const char *from,
                        const char *to);
int dbmBaseAddIndex(driver_t *self, const char *table, const char *name,
                    json_t columns, json_t options);
int dbmBaseRemoveIndex(driver_t *self, const char *table, const char *name);
int dbmBaseSetTableOptions(driver_t *self, const char *table, json_t options);
int dbmBaseIndexColumn(driver_t *self, dbm_text_t *out, const char *index,
                       json_t column);

/**
 * An index column's name, whichever way it was written - `"name"` or
 * `{name: "name", DESC: true}` - or "" for anything else.
 */
const char *dbmIndexColumnName(json_t column);

/**
 * One index column written, with what of node's `{name, DESC, opclass,
 * length}` the database has - `DBM_INDEX_OPCLASS`, `DBM_INDEX_LENGTH` (a
 * prefix, MySQL's) - and the rest refused: the generic `indexColumn` is this
 * with 0, a driver's override names what it has.
 */
enum { DBM_INDEX_OPCLASS = 1, DBM_INDEX_LENGTH = 2 };

int dbmIndexColumn(driver_t *self, dbm_text_t *out, const char *index,
                   json_t column, unsigned has);

int dbmBaseAddForeignKey(driver_t *self, const char *table,
                         const char *referenced, const char *name,
                         json_t mapping, json_t rules);
int dbmBaseRemoveForeignKey(driver_t *self, const char *table,
                            const char *name);
int dbmBaseInsert(driver_t *self, const char *table, json_t row);

/**
 * A statement written with `?` for its parameters - node's runSql(sql,
 * params) - and the parameters as a JSON array, or nothing with `._node`
 * NULL. A `read` runs in a dry run as well: what is read decides what would
 * be written.
 */
int dbmQueryParams(driver_t *self, const char *text, json_t params,
                   json_t *rows, bool read);
int dbmBaseCreateDatabase(driver_t *self, const char *name, bool ifNotExists);
int dbmBaseDropDatabase(driver_t *self, const char *name, bool ifExists);

int dbmBaseCreateMigrationsTable(driver_t *self);
int dbmBaseLoadedMigrations(driver_t *self, json_t *names);
int dbmBaseAddMigrationRecord(driver_t *self, const char *name);
int dbmBaseDeleteMigrationRecord(driver_t *self, const char *name);

/**
 * The type a column spec names, whichever way it was written: `name:
 * "string"` and `name: {type: "string"}` are the same column.
 */
const char *dbmColumnType(json_t spec);

/* --------------------------------------------- node's state table */

/**
 * The key-value table node keeps its state in - key, value, run_on - read
 * and written the way node does it. `dbmKvGet` hands back a copy of the
 * value, or NULL when there is no such row; `dbmKvSwap` updates only when
 * the row still holds `expected`.
 */
int dbmKvCreate(driver_t *self, const char *table);
int dbmKvGet(driver_t *self, const char *table, const char *key, char **value);
int dbmKvInsert(driver_t *self, const char *table, const char *key,
                const char *value);
int dbmKvUpdate(driver_t *self, const char *table, const char *key,
                const char *value);
int dbmKvSwap(driver_t *self, const char *table, const char *key,
              const char *value, const char *expected);
int dbmKvDelete(driver_t *self, const char *table, const char *key);

/** Every row of `from` but the one keyed `except` added to `to`. */
int dbmKvCopy(driver_t *self, const char *from, const char *to,
              const char *except);

/* ---------------------------------------------------- node's state */

#include <pthread.h>

/**
 * What node db-migrate keeps in its state table, and the lock on it.
 *
 *   __dbmigrate_state__    {"s":{"step","fin","ID","date","n"}} - who holds
 *                          the lock, and how far the running migration got
 *   __dbmigrate_schema__   {"i","c","f","e"} - the schema v2 migrations built
 *   <migration name>       {"i","c","f","s"} - what one v2 migration changed,
 *                          and the steps that undo it
 *
 * Written through a connection of its own, so that what it says survives
 * the rollback of a migration's transaction.
 */
typedef struct dbm_state_t {
  driver_t *db;
  const char *table;
  long timeoutMs;
  long intervalMs;

  /** A session of the lock is running, and whether this process holds it. */
  bool active;
  bool owner;

  /** The lock row as last written and read back: the next swap's `expected`. */
  char *current;
  char id[64];

  /** The schema the v2 migrations built: `{i, c, f, e}`, as JSON. */
  void *schema;

  /**
   * The release the running migration belongs to, as node's internals have
   * it: its label (NULL for release 0), its index, every label's index as a
   * JSON object, and the project's `deprecation` options as JSON, or NULL.
   */
  const char *releaseLabel;
  long releaseCurrent;
  const char *releaseIndex;
  const char *deprecation;

  /** The statements on `db`, one at a time - what `db->serial` points at. */
  pthread_mutex_t statements;

  /** Writes from the heartbeat and from the walker, one at a time. */
  pthread_mutex_t writing;
  pthread_cond_t wake;
  pthread_t heartbeat;
  bool beating;
  bool stopping;
} dbm_state_t;

/** The state table made if it is not there, and the schema read from it. */
dbm_state_t *dbmStateOpen(driver_t *db, const char *table, long timeoutMs,
                          long intervalMs, bool dry);
void dbmStateClose(dbm_state_t *self);

/**
 * The migration lock, waited for while another process holds it, and taken
 * over when its holder has not touched it for the timeout. False when it
 * could not be had at all, with the reason said.
 */
bool dbmStateLock(dbm_state_t *self);
void dbmStateUnlock(dbm_state_t *self);
int dbmStateReloadSchema(dbm_state_t *self);

/** How far the running migration got: -1 leaves a field as it is. */
int dbmStateProgress(dbm_state_t *self, int step, int fin);

/**
 * Fields of the lock row set, as a JSON object - `{"done":3}` - and every
 * other field left as it is, node's included.
 */
int dbmStateMark(dbm_state_t *self, const char *changes);

/**
 * A v2 migration that a previous run left unfinished, as the lock row says:
 * the last step started, the last whose undoing was recorded, the last sent
 * to the database, whether it was rolling back, and whether its file changed
 * since. node's startMigration with `recover`.
 */
typedef struct {
  bool found;
  long step;
  long learned;
  long done;
  bool rollback;
  bool changed;
} dbm_interrupted_t;

/**
 * Starting a v2 migration: its record - `{i, c, f, s}`, made if there is
 * none - as a JSON text the caller frees, and the lock row saying which
 * migration runs which way (`op`: "up", "down", "fix") from step 0, with
 * its file's hash or NULL. With `interrupted`, an unfinished "up" of the
 * same migration is not started over but described there, for the caller to
 * resume; an unfinished other one is said and left.
 */
char *dbmStateBegin(dbm_state_t *self, const char *key, const char *op,
                    const char *hash, dbm_interrupted_t *interrupted);
int dbmStateSave(dbm_state_t *self, const char *key, const char *migration);
int dbmStateForget(dbm_state_t *self, const char *key);

/** The key of a migration's record: its file name, without a scope. */
const char *dbmKeyOf(const char *name);

/** A record as stored, `{i, c, f, s}` filled in, or a new one. */
yyjson_mut_doc *dbmRecordFrom(const char *text);

/** The file a migration was written in, hashed - node's `h` - or NULL. */
const char *dbmHashOf(const dbm_migration_t *migration, char hex[65]);

/* ------------------------------------------------------------ releases */

/** The key the steps of a release are recorded under, before its label. */
#define DBM_RELEASE_PREFIX "__dbmigrate_release__:"

/**
 * { releases, drop } checked as node checks them, and added to `into`, in
 * that order, unless it is NULL. -1 with node's words for what is wrong.
 */
int dbmReleaseOptions(json_t options, yyjson_mut_doc *doc, yyjson_mut_val *into,
                      char *why, size_t room);

/**
 * What applies to an entry: node's defaults - 4 releases, dropped by hand -
 * the project's `deprecation`, then the entry's own `o`.
 */
int dbmReleaseSettings(dbm_state_t *state, yyjson_mut_val *given,
                       long *releases, char drop[8], char *why, size_t room);

/** Releases since the one labelled `release` (NULL: release 0), at `index`. */
long dbmReleaseAge(dbm_state_t *state, long index, const char *release);

/** A deprecated table or column, as the schema's `d` says and the releases. */
typedef struct {
  bool column;
  char t[256];
  char c[256];

  /** What it is called now - renamed or not - and what renaming calls it. */
  char name[256];
  char to[256];
  bool renamed;

  /** The release it was deprecated in, and how many have passed since. */
  char r[256];
  bool hasRelease;
  long age;

  long releases;
  char drop[8];
} dbm_deprecated_t;

/**
 * Every deprecation whose table or column is still there, under one name or
 * the other, at release `index`. -1 when the project's options are wrong.
 */
long dbmDeprecations(dbm_state_t *state, long index, dbm_deprecated_t *into,
                     size_t room, char *why, size_t whyRoom);

/** `__dbm_deprecated_<name>_<time>`, the time of the deprecating migration. */
void dbmHiddenName(const char *name, const char *migration, char *into,
                   size_t room);

/**
 * What is due before the first migration of the release `label`, at
 * `index`, run as the migration `__dbmigrate_release__:<label>` - or with
 * `fix`, learned again.
 */
int dbmReleaseStart(driver_t *driver, dbm_state_t *state, const char *label,
                    long index, bool fix, char *why, size_t room);

/** -1, in node's words, when what the release ran can not be reverted. */
int dbmReleaseRevertible(dbm_state_t *state, const char *label, char *why,
                         size_t room);

/** The steps of the release reverted, after its first migration was. */
int dbmReleaseRevert(driver_t *driver, dbm_state_t *state, const char *label,
                     char *why, size_t room);

/** What is due for dropping or purging by hand, said. */
void dbmReleaseWarn(driver_t *driver, dbm_state_t *state);

/** For a release: a deprecation set or cleared, and one dropped. */
int dbmSchemaSetDeprecated(schema_t *db, const char *kind, const char *table,
                           const char *column, yyjson_mut_val *entry);
int dbmSchemaDropDeprecated(schema_t *db, const dbm_deprecated_t *item);

/** For a release: the soft deleted rows purged and the backups dropped that are due. */
int dbmDmlReleaseStart(driver_t *driver, dbm_state_t *state, const char *label,
                       char *why, size_t room);
void dbmDmlWarn(driver_t *driver, dbm_state_t *state);

/**
 * The connection a configuration names, and a second one for node's state
 * through `stateDriver` - the lock, the schema - as the commands use them.
 * NULL with the reason in `why`. Closed with dbmDisconnect.
 */
driver_t *dbmConnect(json_t config, const dbm_options_t *options,
                     bool readOnly, driver_t **stateDriver, char *why,
                     size_t room);
void dbmDisconnect(driver_t *driver, driver_t *stateDriver);

/**
 * For a job: the releases counted as up counts them, and the state told the
 * release of its migration.
 */
void dbmJobRelease(driver_t *driver, const dbm_migration_t *migration);

/* ----------------------------------------------------- background jobs */

#define DBM_JOBS "__dbmigrate_jobs__"

/** Milliseconds on a clock that only goes forward, and a wait of some. */
long dbmNow(void);
void dbmSleep(long ms);

/**
 * A change of the jobs row - `jobs` its jobs, `root` the row - answering
 * whether it changed anything. Run again when another worker wrote first.
 */
typedef bool (*dbm_jobs_mutation_t)(yyjson_mut_doc *doc, yyjson_mut_val *jobs,
                                    yyjson_mut_val *root, void *context);

int dbmJobsChange(dbm_state_t *state, dbm_jobs_mutation_t mutate,
                  void *context, char *why, size_t room);

/** The jobs row as JSON, `{"jobs":{}}` when there is none; NULL on failure. */
char *dbmJobsRead(dbm_state_t *state);

/** A background migration queued, or a failed one again, with its scope. */
int dbmJobsRegister(dbm_state_t *state, const char *name, const char *scope,
                    bool blocking, char *why, size_t room);

/** The scope of a job: its sc, or `fallback` for one registered without. */
const char *dbmJobScope(json_t job, const char *fallback);
int dbmJobsRemove(dbm_state_t *state, const char *name, char *why,
                  size_t room);

/**
 * The jobs paused for the migrations of the lock holder, and waited for
 * until the running ones stopped - those whose worker does not answer for
 * the lock timeout not - and resumed again.
 */
int dbmJobsPause(dbm_state_t *state, char *why, size_t room);
void dbmJobsResume(dbm_state_t *state);

/** Whether a migration holds the jobs paused; `seen` is the worker's memory. */
bool dbmJobsPaused(dbm_state_t *state, yyjson_mut_doc *seen);

/**
 * The first job to run, by name, into `name`: 1 when one was taken, 0 when
 * there is none, 2 while the jobs are paused, -1 on failure.
 */
int dbmJobsClaim(dbm_state_t *state, const char *id, yyjson_mut_doc *seen,
                 long timeout, char *name, size_t room, char *why,
                 size_t whyRoom);

/** A job a worker runs. */
typedef struct {
  dbm_state_t *state;
  char name[256];

  /** The worker's id, and whether another worker took the job over. */
  const char *id;
  bool lost;

  /** Set when the worker is to stop after the current batch. */
  volatile int *stopping;

  /** Between batches: a pause, and how many rows a batch has (0: 1000). */
  long pause;
  long batch;

  /** What the worker remembers of what it saw, for the timeouts. */
  yyjson_mut_doc *seen;
} dbm_job_t;

/** Fields of the job set, as a JSON object; null takes one away. */
int dbmJobUpdate(dbm_job_t *job, const char *changes, char *why, size_t room);

/** The job forgotten, its migration done. */
int dbmJobDone(dbm_job_t *job, char *why, size_t room);

/**
 * A background migration run as a job: continued where an interrupted run
 * stopped, its progress kept in the job. 0 when it ran, 1 when it stopped
 * to continue later, -1 when it failed - `rolledBack` says whether what it
 * did was reverted.
 */
int dbmRunJob(driver_t *driver, dbm_state_t *state,
              const dbm_migration_t *migration, dbm_job_t *job,
              bool *rolledBack, char *why, size_t room);

/** dml migrations, recorded and reverted the way node does it. */
int dbmUpDml(driver_t *driver, dbm_state_t *state,
             const dbm_migration_t *migration, char *why, size_t room);
int dbmDownDml(driver_t *driver, dbm_state_t *state,
               const dbm_migration_t *migration, char *why, size_t room);

/** v2 migrations, learned and undone the way node does it. */
int dbmUpV2(driver_t *driver, dbm_state_t *state,
            const dbm_migration_t *migration, char *why, size_t room);
int dbmEndV2(dbm_state_t *state, bool dry);
int dbmFixV2(driver_t *driver, dbm_state_t *state,
             const dbm_migration_t *migration, char *why, size_t room);

/**
 * `fix --backup-state`: the schema as it was written to
 * `<table>_b_<seconds>.dbmigrate`, and the table renamed to that name, before
 * an empty one is made - as node keeps a backup.
 */
int dbmStateBackup(dbm_state_t *self);

/** An empty schema, in memory, for `fix` to rebuild from. */
void dbmStateForgetSchema(dbm_state_t *self);
int dbmDownV2(driver_t *driver, dbm_state_t *state,
              const dbm_migration_t *migration, char *why, size_t room);

/**
 * The rows of an insert in every form node's takes - an object, an array of
 * them, { columns, data } with the values one after the other, or column
 * names with one row of values or an array of them - as an array of
 * objects. With the reason in `why` when they do not add up.
 */
json_t dbmRowsOf(json_t rows, json_t values, char *why, size_t room);

/**
 * `seed [name]`, `seed down [name]`, `seed reset`: the seeds this program
 * has run again, or what they inserted removed.
 */
int dbmSeed(driver_t *driver, dbm_state_t *state, const char *name,
            bool undo, bool dry, char *why, size_t room);

/** SHA-256 as 64 hex digits; a file's, or false when it cannot be read. */
void dbmSha256(const void *data, size_t length, char hex[65]);
bool dbmSha256File(const char *path, char hex[65]);

/** A diagnostic field of the last failure, `name: value`, when it says anything. */
void dbmFailedField(driver_t *self, const char *name, const char *value);

/**
 * A failed migration, said the way node says it since 1.0.0-beta.38: which
 * migration, which step (`instruction`, or NULL), the message, then the
 * statement with a marker under where the database said it went wrong, and
 * the driver's diagnostic fields.
 */
void dbmSayFailure(driver_t *self, const char *migration,
                   const char *instruction, const char *message);

/** Runs or, on a dry run, prints. The way every generic version sends SQL. */
int dbmSend(driver_t *self, dbm_text_t *sql);

/** The same for a statement with parameters, and the rows when they are wanted. */
int dbmQuery(driver_t *self, const sql_t *query, json_t *rows);

#endif
