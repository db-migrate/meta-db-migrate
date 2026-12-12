/**
 * CockroachDB: PostgreSQL's driver, with CockroachDB's differences.
 *
 * node's db-migrate-cockroachdb extends db-migrate-pg's `base`, and this
 * does the same: `dbmPgConnect` hands back a driver with every PostgreSQL
 * slot set, and the slots below are replaced. What PostgreSQL does here
 * differently is reached as its own function, the way `_super` was.
 *
 * What differs:
 *
 * - types: `uuid`, `jsonb`, `float` and `timestamptz` are CockroachDB's own
 *   words, an `enum` column names its type, and a `computed` column is an
 *   expression rather than a type, STORED or VIRTUAL
 * - a key that counts itself up may be a UUID, filled by gen_random_uuid()
 * - `CURRENT_TIMESTAMP()` and `NOW()` are function calls, and a column may
 *   say what it becomes `ON UPDATE`
 * - an index belongs to its table: `DROP INDEX "t"@"i"`, it keeps the
 *   columns it stores with `STORING` rather than `INCLUDE`, and it may be
 *   `INVERTED`
 * - a table may expire its rows: `{columns: ..., expireAfter: "30 days"}`,
 *   and `setTableOptions` sets or resets that on a table that is there
 * - `changePrimaryKey`, which PostgreSQL has no single statement for
 *
 * And one thing that is the database's, not the driver's. A table created in
 * a transaction can be changed and written in it straight away. A table that
 * already existed cannot: a column added to it is not usable until the
 * transaction commits - `column "slug" does not exist` - and a column dropped
 * from it still holds on to its type. Measured on v24.3 with both schema
 * changers. Creating an enum and using it, in a new table or a new column, is
 * one transaction; so is dropping a table and then its enum. Adding a column
 * to an existing table and filling it are two migrations, and so are dropping
 * a column and then the enum it used.
 */
#include "pg_driver.h"

#include <db_migrate/cockroachdb.h>

#include <stdio.h>
#include <string.h>

static const char *crdbMapDataType(driver_t *self, const char *type) {

  /* CockroachDB's own, written as they are */
  if (type in {"float", "uuid", "jsonb", "timestamptz", "FLOAT", "UUID",
               "JSONB", "TIMESTAMPTZ"})
    return NULL;

  return dbmPgMapDataType(self, type);
}

/**
 * The expression a special default or ON UPDATE value stands for here.
 * `CURRENT_TIMESTAMP` is a function in CockroachDB, and `NOW` was always
 * one.
 */
static int crdbExpression(driver_t *self, dbm_text_t *out, json_t value) {

  if (strcmp(value.kind(), "object") == 0) {

    const char *special = value.special;

    if (strcmp(special, "CURRENT_TIMESTAMP") == 0) {
      out->put("CURRENT_TIMESTAMP()");
      return 0;
    }

    if (strcmp(special, "NOW") == 0) {
      out->put("NOW()");
      return 0;
    }

    const char *raw = value.raw;

    if (raw[0] != '\0') {
      out->put(raw);
      return 0;
    }

    return dbmFail(self, TEXT`a value that is an object but says neither \`special\` nor \`raw\``);
  }

  return self->valueLiteral(self, out, value);
}

static int crdbColumnConstraint(driver_t *self, dbm_text_t *out,
                                const char *table, const char *column,
                                json_t spec,
                                const dbm_column_options_t *options) {

  (void)table;
  (void)column;

  if (spec.primaryKey.truth() && options->soleKey)
    out->put(" PRIMARY KEY");

  if (spec.notNull.truth())
    out->put(" NOT NULL");

  if (spec.unique.truth())
    out->put(" UNIQUE");

  /* a uuid key fills itself, which is what `autoIncrement` means for one */
  if (spec.autoIncrement.truth() &&
      dbmColumnType(spec) in {"uuid", "UUID"}) {
    out->put(" DEFAULT gen_random_uuid()");
  } else if (!spec.defaultValue.isNothing() ||
             strcmp(spec.defaultValue.kind(), "null") == 0) {
    out->put(" DEFAULT ");

    if (crdbExpression(self, out, spec.defaultValue))
      return -1;
  }

  if (!spec.onUpdate.isNothing()) {
    out->put(" ON UPDATE ");

    if (crdbExpression(self, out, spec.onUpdate))
      return -1;
  }

  return 0;
}

static int crdbColumnDef(driver_t *self, dbm_text_t *out, const char *table,
                         const char *column, json_t spec,
                         const dbm_column_options_t *options) {

  const char *type = dbmColumnType(spec);

  /* `{type: "enum", enumName: "size"}` - the column's type is the enum */
  if (type in {"enum", "ENUM"}) {

    const char *named = spec.enumName;

    if (named[0] == '\0')
      return dbmFail(self, TEXT`the enum column ${table}.${column} does not say which enum - \`enumName\``);

    self->quoteName(self, out, column);
    out->put(" ");
    self->quoteName(self, out, named);
    return self->columnConstraint(self, out, table, column, spec, options);
  }

  /**
   * `{type: "computed", computedType: "int", function: "a + b", stored:
   * true}` - a column that is an expression over the others. The function
   * is the migration author's own SQL, trusted the way `runSql` is. Kept in
   * the row with `stored: true`, computed when read otherwise - VIRTUAL,
   * which CockroachDB wants said: `AS (...)` alone it refuses.
   */
  if (type in {"computed", "COMPUTED"}) {

    const char *of = spec.computedType;
    const char *function = spec.function;
    const char *mapped = self->mapDataType(self, of);

    if (of[0] == '\0' || function[0] == '\0')
      return dbmFail(self, TEXT`the computed column ${table}.${column} needs \`computedType\` and \`function\``);

    self->quoteName(self, out, column);
    out->put(" ");
    out->put(mapped != NULL ? mapped : of);
    out->put(" AS (");
    out->put(function);
    out->put(spec.stored.truth() ? ") STORED" : ") VIRTUAL");
    return self->columnConstraint(self, out, table, column, spec, options);
  }

  /* a uuid key is a uuid, not a SERIAL */
  if (spec.autoIncrement.truth() && type in {"uuid", "UUID"}) {
    self->quoteName(self, out, column);
    out->put(" UUID");
    return self->columnConstraint(self, out, table, column, spec, options);
  }

  return dbmPgColumnDef(self, out, table, column, spec, options);
}

/** An index is reached through its table: `"t"@"i"`. */
static int crdbRemoveIndex(driver_t *self, const char *table,
                           const char *name) {

  dbm_text_t sql = {0};
  defer sql.release();

  sql.put("DROP INDEX ");

  if (table != NULL && table[0] != '\0') {
    self->quoteName(self, &sql, table);
    sql.put("@");
  }

  self->quoteName(self, &sql, name);

  return dbmSend(self, &sql);
}

/**
 * PostgreSQL's ALTER COLUMN, and then `unique`, which CockroachDB keeps as a
 * constraint named `<table>_<column>_key` - added, or dropped with its index.
 */
static int crdbChangeColumn(driver_t *self, const char *table,
                            const char *column, json_t spec) {

  bool unique = !spec.unique.isNothing();
  char key[256];

  /* everything but `unique`, if there is anything but `unique` */
  if (spec.count() > (unique ? 1 : 0) &&
      dbmPgChangeColumn(self, table, column, spec))
    return -1;

  if (!unique)
    return 0;

  dbm_text_t sql = {0};
  defer sql.release();

  dbmWrite(key, sizeof key, TEXT`${table}_${column}_key`);

  if (spec.unique.truth()) {
    sql.put("ALTER TABLE ");
    self->quoteName(self, &sql, table);
    sql.put(" ADD CONSTRAINT ");
    self->quoteName(self, &sql, key);
    sql.put(" UNIQUE (");
    self->quoteName(self, &sql, column);
    sql.put(")");
  } else {
    sql.put("DROP INDEX ");
    self->quoteName(self, &sql, table);
    sql.put("@");
    self->quoteName(self, &sql, key);
    sql.put(" CASCADE");
  }

  return dbmSend(self, &sql);
}

/** Whether `text` is a plain name - a column - rather than an expression. */
static bool plainName(const char *text) {

  if (!((text[0] >= 'a' && text[0] <= 'z') ||
        (text[0] >= 'A' && text[0] <= 'Z') || text[0] == '_'))
    return false;

  for (const char *at = text + 1; *at != '\0'; ++at)
    if (!((*at >= 'a' && *at <= 'z') || (*at >= 'A' && *at <= 'Z') ||
          (*at >= '0' && *at <= '9') || *at == '_'))
      return false;

  return true;
}

/**
 * `ttl_expiration_expression`'s value, a string constant holding SQL. A
 * column's name is written as one, quoted - `'"expires_at"'` - as node's
 * driver does; `{raw: "..."}` is an expression written as it is. Anything
 * else written as text is taken for an expression too, as before node knew
 * `raw`: node reads such a value as a column's name.
 */
static int crdbExpire(driver_t *self, dbm_text_t *out, json_t expire) {

  if (strcmp(expire.kind(), "object") == 0) {

    const char *raw = expire.raw;

    if (raw[0] == '\0')
      return dbmFail(self, TEXT`expire is a column's name or {raw: "an expression"}`);

    self->quoteText(self, out, raw);
    return 0;
  }

  const char *named = expire.text();

  if (strcmp(expire.kind(), "string") != 0 || named[0] == '\0')
    return dbmFail(self, TEXT`expire is a column's name or {raw: "an expression"}`);

  if (!plainName(named)) {
    self->quoteText(self, out, named);
    return 0;
  }

  dbm_text_t name = {0};
  defer name.release();

  self->quoteName(self, &name, named);

  if (name.failed || name.text == NULL)
    return dbmFail(self, TEXT`out of memory writing a statement`);

  self->quoteText(self, out, name.text);
  return 0;
}

/** The table options node's createTable and setTableOptions take, and their names here. */
static const char *const ttlKeys[] = {"expire", "expireAfter", "ttlJobCron"};
static const char *const ttlParameters[] = {
    "ttl_expiration_expression", "ttl_expire_after", "ttl_job_cron"};

/** `ttl_expire_after = '30 days'`: one option and its value. */
static int crdbTtlSetting(driver_t *self, dbm_text_t *out, int at,
                          json_t value) {

  out->put(ttlParameters[at]);
  out->put(" = ");

  if (at == 0)
    return crdbExpire(self, out, value);

  if (strcmp(value.kind(), "string") != 0 || value.text()[0] == '\0')
    return dbmFail(self, TEXT`${ttlKeys[at]} is text`);

  self->quoteText(self, out, value.text());
  return 0;
}

/**
 * Row expiry: `expire` saying when a row is due - a column, or `{raw}` for
 * an expression - `expireAfter` an interval after which every row is, and
 * `ttlJobCron` when the job that removes them runs.
 */
static int crdbTableOptions(driver_t *self, dbm_text_t *out, const char *table,
                            json_t spec) {

  bool first = true;

  (void)table;

  for (int at = 0; at < (int)countof(ttlKeys); ++at) {

    json_t value = spec[ttlKeys[at]];

    if (value.isNothing())
      continue;

    out->put(first ? " WITH (" : ", ");
    first = false;

    if (crdbTtlSetting(self, out, at, value))
      return -1;
  }

  if (!first)
    out->put(")");

  return 0;
}

/**
 * Which of the options that expire rows the table has now, as CockroachDB
 * keeps them: `{ttl='on',ttl_expiration_expression='...'}`.
 */
static int crdbExpiring(driver_t *self, const char *table, bool has[2]) {

  dbm_text_t name = {0};
  defer name.release();

  self->quoteName(self, &name, table);

  json_t params = [];
  json_t rows;

  params.push(name.text != NULL ? name.text : "");

  int answer = dbmQueryParams(self,
                              "SELECT array_to_string(reloptions, ',') AS o "
                              "FROM pg_class WHERE oid = ?::REGCLASS",
                              params, &rows, true);

  params.release();

  if (answer != 0)
    return -1;

  const char *options = rows.count() > 0 ? rows[0].o.text() : "";

  has[0] = strstr(options, "ttl_expiration_expression=") != NULL;
  has[1] = strstr(options, "ttl_expire_after=") != NULL;

  rows.release();
  return 0;
}

/**
 * node's setTableOptions: the options createTable takes, set on a table
 * that is there - null resets one. Set first, then reset, so one option can
 * take another's place. Nothing left that expires rows turns the row TTL off
 * as a whole, which is what CockroachDB wants for it - asked of the table,
 * not only of the call, so an expression stays when the interval beside it
 * goes.
 */
static int crdbSetTableOptions(driver_t *self, const char *table,
                               json_t options) {

  if (strcmp(options.kind(), "object") != 0)
    return dbmFail(self, TEXT`setTableOptions on ${table}: the options are an object - {expire, expireAfter, ttlJobCron}`);

  for (option in options)
    if (!(option.keyOf() in {"expire", "expireAfter", "ttlJobCron"}))
      return dbmFail(self, TEXT`setTableOptions: unknown table options ${option.keyOf()}`);

  bool set[3] = {false, false, false};
  bool reset[3] = {false, false, false};
  int sets = 0;
  int resets = 0;

  for (int at = 0; at < (int)countof(ttlKeys); ++at) {

    const char *kind = options[ttlKeys[at]].kind();

    if (strcmp(kind, "null") == 0) {
      reset[at] = true;
      ++resets;
    } else if (strcmp(kind, "nothing") != 0) {
      set[at] = true;
      ++sets;
    }
  }

  if (sets == 0 && resets == 0)
    return 0;

  /* whether anything expires rows afterwards, when this takes something away */
  bool off = false;

  if (reset[0] || reset[1]) {

    bool has[2] = {true, true};

    /* a table this dry run only pretended to make cannot be asked */
    if (crdbExpiring(self, table, has) && !self->dryRun)
      return -1;

    off = !(set[0] || (has[0] && !reset[0]) || set[1] ||
            (has[1] && !reset[1]));
  }

  dbm_text_t sql = {0};
  defer sql.release();

  if (off) {

    if (set[2])
      return dbmFail(self, TEXT`setTableOptions on ${table}: ttlJobCron needs rows that expire, and nothing would - expire or expireAfter`);

    sql.put("ALTER TABLE ");
    self->quoteName(self, &sql, table);
    sql.put(" RESET (ttl)");
    return dbmSend(self, &sql);
  }

  if (sets > 0) {

    bool first = true;

    sql.put("ALTER TABLE ");
    self->quoteName(self, &sql, table);
    sql.put(" SET (");

    for (int at = 0; at < (int)countof(ttlKeys); ++at) {

      if (!set[at])
        continue;

      if (!first)
        sql.put(", ");
      first = false;

      if (crdbTtlSetting(self, &sql, at, options[ttlKeys[at]]))
        return -1;
    }

    sql.put(")");

    if (dbmSend(self, &sql))
      return -1;
  }

  if (resets > 0) {

    dbm_text_t again = {0};
    defer again.release();

    bool first = true;

    again.put("ALTER TABLE ");
    self->quoteName(self, &again, table);
    again.put(" RESET (");

    for (int at = 0; at < (int)countof(ttlKeys); ++at) {

      if (!reset[at])
        continue;

      if (!first)
        again.put(", ");
      first = false;

      again.put(ttlParameters[at]);
    }

    again.put(")");

    if (dbmSend(self, &again))
      return -1;
  }

  return 0;
}

/* ------------------------------------------------------------------ */
/* what only CockroachDB has                                          */
/* ------------------------------------------------------------------ */

/**
 * `db->changePrimaryKey("pets", ["owner_id", "id"])`. CockroachDB says this
 * in one statement and rebuilds the table behind it; PostgreSQL has no such
 * statement, so it is refused there by name.
 */
int migrator_t__changePrimaryKey(migrator_t *self, const char *table,
                                 json_t columns) {

  dbm_text_t sql = {0};
  defer sql.release();

  if (self->failed)
    return -1;

  if (strcmp(self->driver->name, "cockroachdb") != 0)
    return self->fail(TEXT`changePrimaryKey is CockroachDB's, and this is ${
        self->driver->name}`);

  if (strcmp(columns.kind(), "array") != 0 || columns.count() == 0)
    return self->fail(
        TEXT`changePrimaryKey takes the new key's columns as an array`);

  sql.put("ALTER TABLE ");
  self->driver->quoteName(self->driver, &sql, table);
  sql.put(" ALTER PRIMARY KEY USING COLUMNS (");

  for (int i = 0; i < columns.count(); ++i) {

    if (i > 0)
      sql.put(", ");

    self->driver->quoteName(self->driver, &sql, columns[i].text());
  }

  sql.put(")");

  if (dbmSend(self->driver, &sql) == 0)
    return 0;

  return self->fail(TEXT`${self->driver->error}`);
}

/**
 * `db->setTableOptions("sessions", {expireAfter: "30 days"})` - node's, on a
 * table that is there; null resets an option. Refused anywhere else by the
 * driver, which has no table options.
 */
int migrator_t__setTableOptions(migrator_t *self, const char *table,
                                json_t options) {

  if (self->failed)
    return -1;

  if (self->driver->setTableOptions(self->driver, table, options) == 0)
    return 0;

  return self->fail(TEXT`${self->driver->error}`);
}

static driver_t *crdbOpen(json_t config, char *why, size_t room) {

  driver_t *self =
      dbmPgConnect(config, why, room, "cockroachdb", sizeof(dbm_pg_t));

  if (self == NULL)
    return NULL;

  self->mapDataType = crdbMapDataType;
  self->columnDef = crdbColumnDef;
  self->columnConstraint = crdbColumnConstraint;
  self->removeIndex = crdbRemoveIndex;
  self->changeColumn = crdbChangeColumn;
  self->tableOptions = crdbTableOptions;
  self->setTableOptions = crdbSetTableOptions;

  /* a covering index stores its columns, and an index may be INVERTED */
  self->indexStoring = "STORING";
  self->invertedIndexes = true;

  return self;
}

__attribute__((constructor)) static void registerCockroach(void) {
  dbmRegisterDriver("cockroachdb", crdbOpen);
}
