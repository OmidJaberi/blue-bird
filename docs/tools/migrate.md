# bb-migrate

`bb-migrate` upgrades a database's schema from one application version to the
next by applying versioned SQL files in order, and remembering what it has
already applied.

Persist creates a table the first time it's used (`CREATE TABLE IF NOT EXISTS`)
but never alters one. That's fine for version 1 of an app and not enough for
version 2. `bb-migrate` covers that gap: it owns **schema evolution**, while
Persist owns **runtime data access**. They only meet at the database file.

> **Status:** forward-only `status`, `up`, `verify` and `generate` against SQLite
> and, in a build with `-DBB_WITH_POSTGRES=ON`, PostgreSQL (see
> [PostgreSQL](#postgresql)). A build with `-DBB_WITH_SQLITE=OFF` has no SQLite
> driver. See [Not Yet](#not-yet) for what's deliberately left out.

---

# Writing Migrations

One SQL file per change, named `<version>_<name>.sql`:

```txt
migrations/
├── 0001_create_tasks.sql
├── 0002_add_task_status.sql
└── 0003_index_task_status.sql
```

```sql
-- 0002_add_task_status.sql
ALTER TABLE tasks ADD COLUMN status TEXT NOT NULL DEFAULT 'open';
```

- `<version>` is a non-negative integer and defines apply order. It is compared
  numerically, so `0002` comes before `10`. Zero-padded counters and
  timestamps (`20261009120000_...`) both work.
- `<name>` may contain letters, digits, `_` and `-`.
- A file may hold several statements.
- Don't put `BEGIN`/`COMMIT` in a migration — the tool wraps each one in its own
  transaction.

---

# Using It

```bash
bb-migrate status --db app.db --dir migrations
bb-migrate up     --db app.db --dir migrations
```

`--dir` uses every `*.sql` file in the directory. You can instead list files
(or let the shell expand a glob, as with `bb-codegen`), or combine both: explicit
files are added to the directory's. Options can come in any order. Always
provide the **complete** set of migrations.

Files in the directory that aren't `.sql` (a `README.md`, a `.gitkeep`) are
ignored, with one exception: a name that starts with a digit but doesn't end in
`.sql` (say `0003_add_index.SQL`) is an error. It is almost certainly a
migration, and silently skipping it is the worst outcome. A directory with no
`.sql` files at all is also an error, so a mistyped path can't look like
"nothing to do".

`status` and `up` also accept `--allow-out-of-order` (see
[Safety Rules](#safety-rules)).

`status` is read-only and works on any database, including a brand-new one:

```txt
VERSION    STATE         NAME
1          applied       create_tasks
2          pending       add_task_status

1 pending, 0 problem(s)
```

`up` applies pending migrations in version order and prints each as it commits.
Run it again and it reports `up to date`.

Exit codes: `0` success, `1` failure or a problem found, `2` bad usage.
`status` exits `1` when it finds a problem, so it works as a CI check.

---

# PostgreSQL

`--db` decides which database `bb-migrate` talks to: a `postgresql://` (or
`postgres://`) URL means PostgreSQL, anything else is a SQLite file.

```bash
bb-migrate status --db postgresql://app:secret@localhost/appdb --dir migrations
bb-migrate up     --db postgresql://app:secret@localhost/appdb --dir migrations
```

PostgreSQL support is an optional build, with the same option as Persist's
PostgreSQL backend: configure with `-DBB_WITH_POSTGRES=ON` (needs libpq, see
[the PostgreSQL backend docs](../persist/postgres.md#installing-libpq)). A
build without it rejects a PostgreSQL URL with an error. The password never
appears in an error message.

**Migrations are plain SQL for the database they run on.** A directory of
migrations belongs to one database engine; it is not translated. For tables
Persist creates, match what its PostgreSQL backend emits: every identifier
double-quoted (which makes it case-sensitive), `int` → `INTEGER`,
`string` → `TEXT`, `uuid` → `UUID`, `blob` → `BYTEA`:

```sql
-- 0001_create_tasks.sql (PostgreSQL)
CREATE TABLE IF NOT EXISTS "tasks" (
    "id" UUID PRIMARY KEY,
    "name" TEXT,
    "status" TEXT
);
```

**Where things go.** The ledger and the migrations' tables live in the first
schema of the connection's `search_path` (normally `public`), the same place
Persist's backend puts its tables. To use another schema, set it in the URL:
`postgresql://app@localhost/appdb?options=-csearch_path%3Dmyschema`.

**Transactions.** PostgreSQL rolls DDL back, so a failed migration leaves
nothing behind, exactly as on SQLite. As on SQLite, don't put `BEGIN`/`COMMIT`
in a migration. Statements PostgreSQL refuses inside a transaction, such as
`CREATE INDEX CONCURRENTLY`, can't be used in a migration.

**`verify` and `generate` need a scratch database.** They apply your migrations
somewhere disposable to see what they produce. For SQLite that is an in-memory
database. For PostgreSQL migrations, point `--scratch-db` at a database you may
create schemas in:

```bash
bb-migrate verify   --schema schemas/task.schema.json --scratch-db postgresql://app@localhost/appdb --dir migrations
bb-migrate generate --schema schemas/task.schema.json --scratch-db postgresql://app@localhost/appdb --dir migrations --name add_due
```

`bb-migrate` creates a uniquely named schema there (`bb_migrate_scratch_...`),
runs everything inside it, and drops it afterwards, even when a migration
fails. Nothing else in the database is read or changed, so a development
database is fine; don't aim it at one you can't afford to create a schema in.
If the process is killed before it can clean up, the leftover schema can simply
be dropped. `--scratch-db` is also how `verify` knows to check PostgreSQL
migrations rather than SQLite ones: the manifests are read for that dialect.

**Concurrency.** Two `up` runs at once never apply the same version twice. The
ledger row is inserted before a migration's SQL runs, so the second runner waits
for the first one's transaction and then fails with a clear duplicate-key error,
as with SQLite. Creating the ledger itself is serialised with an advisory lock,
because `CREATE TABLE IF NOT EXISTS` is not safe against two sessions doing it
at the same time.

---

# Keeping Schemas and Migrations in Sync

Persist builds a table from a `persist.schema` manifest; migrations evolve it.
Nothing ties the two together except discipline, so `verify` does:

```bash
bb-migrate verify --schema schemas/task.schema.json --dir migrations
```

It applies every migration to a scratch database (in-memory SQLite, or with
`--scratch-db` a throwaway PostgreSQL schema, see [PostgreSQL](#postgresql)),
then compares each manifest's table against the result and prints every
difference:

```txt
schemas/task.schema.json (table 'tasks'):
  - column 'due' (INTEGER) is in the schema but no migration creates it

1 difference(s) between schemas and migrations
```

It touches no real data, exits `1` on any difference, and also fails if the
migrations don't apply cleanly from an empty database, so it belongs in CI
(the todo example has a ctest for it). `--schema` can be repeated.

What is compared mirrors what Persist's backend for that database actually
creates: column names, types and the primary key.

| Manifest type | SQLite    | PostgreSQL |
|---------------|-----------|------------|
| `int`         | `INTEGER` | `INTEGER`  |
| `string`      | `TEXT`    | `TEXT`     |
| `uuid`        | `TEXT`    | `UUID`     |
| `blob`        | `BLOB`    | `BYTEA`    |

Column **order** is ignored, because `ALTER TABLE ADD COLUMN`
always appends. `size`, `required` and `unique` are ignored too, since Persist
emits no constraints for them. If Persist starts emitting constraints, this
check needs to learn them.

---

# Generating Migrations

When you change a `persist.schema` manifest, `generate` writes the migration
for you:

```bash
bb-migrate generate --schema schemas/task.schema.json --dir migrations --name add_due
```

```txt
wrote migrations/0003_add_due.sql

-- Generated by bb-migrate from: task.schema.json
-- Review before committing, then run `bb-migrate verify` to confirm.

-- table 'tasks'
ALTER TABLE tasks ADD COLUMN due INTEGER;
```

There is no snapshot of the previous manifest to keep in sync. The migrations
*are* the history: `generate` replays them into a scratch database (exactly what
`verify` does), diffs the result against the manifest, and turns the difference
into SQL. A brand-new project can start from an empty `--dir`; the first
migration is a `CREATE TABLE` that matches what Persist would create.

The new file is `<next version>_<name>.sql`. The next version is one more than
the highest existing one, zero-padded to at least four digits (a timestamp-style
set keeps its width). `--dry-run` prints the SQL and writes nothing. `--schema`
can be repeated; all tables go into one migration. Review the file and commit
it like any other.

**What it will and won't write.** Only changes that cannot lose data, plus a
rename when you say it is one:

| Change in the manifest         | Result                                              |
|--------------------------------|-----------------------------------------------------|
| table doesn't exist yet        | `CREATE TABLE IF NOT EXISTS ...`                    |
| new column                     | `ALTER TABLE ... ADD COLUMN ...`                    |
| column renamed                 | `ALTER TABLE ... RENAME COLUMN ...` **with `--rename`**, otherwise refused |
| column removed                 | **refused**                                         |
| column type changed            | **refused** (needs a table rebuild)                 |
| primary key changed or added   | **refused** (SQLite can't ALTER one; on PostgreSQL it needs the rows backfilled first) |

A refusal explains why, writes nothing at all (never half a migration), and
leaves you to write that migration by hand, after which `verify` confirms it.

For PostgreSQL (`--scratch-db`), the generated SQL is PostgreSQL's: identifiers
double-quoted as Persist's backend writes them, and `UUID`/`BYTEA` column types:

```sql
ALTER TABLE "tasks" ADD COLUMN "priority" INTEGER;
ALTER TABLE "tasks" ADD COLUMN "payload" BYTEA;
```

**Renames.** A renamed column looks identical to "one column dropped, another
added", and guessing wrong destroys data. So the tool never guesses; you tell it:

```bash
bb-migrate generate --schema schemas/task.schema.json --dir migrations \
    --name rename_status --rename tasks.status=state
```

```sql
ALTER TABLE tasks RENAME COLUMN status TO state;
```

The column's data is kept (needs SQLite 3.25 or newer, and if yours is older the
self-check below fails and nothing is written). When a column disappears and
exactly one new column of the same type appeared, the refusal suggests the
precise flag to use. The hint is `<table>.<old>=<new>`, may be repeated, and is
checked against the real difference. It is an error, never silently ignored, if:

- the database has no column `<old>`, or the schema has no column `<new>`
- the schema still has `<old>`, or the database already has `<new>`
- the type or primary key also changes (a rename plus a change isn't generated;
  split it into two migrations or write it by hand)
- two hints claim the same column
- no `--schema` defines `<table>`

Before writing anything, `generate` applies its SQL to the scratch database and
re-checks every manifest. A migration that wouldn't actually reconcile the
schema is never written. Table and column names must be plain identifiers
(letters, digits, underscore), because Persist writes them into SQL unquoted and
the generated SQL mirrors it.

---

# How a Database Knows Its Version

`up` maintains a ledger table, `bb_schema_migrations`, with one row per applied
migration: `version`, `name`, `checksum` (SHA-256 of the file, with CRLF and LF
treated the same) and `applied_at`. The database's schema version is simply
"which rows are in this table". Nothing is stored in the application.

Each migration runs in **one transaction together with its ledger row**, so
"recorded" always means "fully applied". If a migration fails, its changes are
rolled back, the run stops, and earlier migrations stay applied. Fix the file
and run `up` again.

---

# Safety Rules

History is append-only. `status` classifies every version, and `up` refuses to
run while any of these exist:

| State          | Meaning                                                          |
|----------------|------------------------------------------------------------------|
| `applied`      | In the ledger and the file is unchanged.                         |
| `pending`      | New file, newer than anything applied. `up` will apply it.       |
| `MODIFIED`     | File was edited after it was applied (checksum differs).        |
| `MISSING`      | Applied, but its file wasn't passed in.                          |
| `OUT-OF-ORDER` | New file *older* than the latest applied one (e.g. a late merge). |

The fix for `MODIFIED` is to leave the old file alone and add a new migration.
The tool never guesses.

**Late merges.** Two branches each add a migration; one ships and is applied,
then the other is merged with an *older* version number. By default that is
`OUT-OF-ORDER` and blocks `up`. If you know it is safe, opt in per run:

```bash
bb-migrate status --db app.db --dir migrations --allow-out-of-order
bb-migrate up     --db app.db --dir migrations --allow-out-of-order
```

The late migration is then treated as pending (`status` still marks it
`(out of order)`) and runs after the newer ones. It executes against a schema
that already contains them, so its author has to make sure it still works
there. The option does not relax `MODIFIED` or `MISSING`, and once the late
migration is applied you don't need the flag again.

---

# Architecture

```txt
CLI (main.c)
   │
   ▼
Runner      orchestrates: ledger → plan → apply each pending migration
   │   │
   │   └──▶ Planner      pure: (files) × (ledger) → state per version
   │
   ├──▶ Source loader     pure: file paths → sorted, checksummed migrations
   │
   ▼
Driver      function table; the only layer that knows a database
   │
   ▼
SQLite driver        PostgreSQL driver (optional)
```

| Layer   | Knows about                | Doesn't know about |
|---------|----------------------------|--------------------|
| Source  | file names, contents, hash | databases, ledger  |
| Planner | versions and checksums     | files, databases   |
| Table spec | manifest columns, diffing | databases, migrations |
| Generator | diffs in, SQL out        | files, databases      |
| Runner  | the order of operations    | SQL, any database  |
| Driver  | one database engine        | what a plan is     |

Because the planner and source loader are pure, every safety rule above is
covered by fast unit tests with no database. Only the driver and the runner's
integration tests touch a database.

The driver is a function table (`bb_migrate_driver_api_t`), the same pattern as
Persist's `bb_model_api_t`. Supporting another database means writing one
driver; nothing above it changes.

**Why not use Persist's backends?** They are connection pools built for
concurrent CRUD and expose no transactions. A migration run needs a single
connection and explicit `BEGIN`/`COMMIT` per step. `bb_migrate_core` therefore
links SQLite (and, in a PostgreSQL build, libpq) directly and has no dependency
on `bluebird_persist`.

Each driver also reports its **dialect**, which decides how a manifest's field
types map to column types and how generated SQL quotes identifiers; everything
above the driver stays the same.

**Concurrency.** Each migration starts with `BEGIN IMMEDIATE`, so two runners
queue up on SQLite's write lock (5s busy timeout) instead of interleaving. The
ledger row is inserted *before* the migration's SQL runs, so if another process
already applied that version, the primary key rejects it before any DDL
executes. The PostgreSQL driver relies on the same ledger rule (see
[PostgreSQL](#postgresql)).

---

# Not Yet

Left out on purpose so step 1 stays small. The seams for each already exist:

- **Rollback / `down`.** Forward-only is the safer default; the ledger already
  has what a `down` would need.
- **Other databases** (beyond SQLite and PostgreSQL). Add a driver. Note that
  databases without transactional DDL (e.g. MySQL) can't give the same
  per-migration atomicity — the driver should document what it can guarantee.
- **Generating the remaining unsafe changes** (drops, type changes, primary key
  changes). Like renames, they would need the developer to say what they mean,
  for example an explicit `--drop tasks.legacy` hint, or a table-rebuild
  template for type changes. Until then they are refused and written by hand.
- **Library API / run on app startup.** The core is already a library
  (`bb_migrate_core`); it just isn't a public module yet.

## Schema-driven generated history

For manifest-to-manifest migrations, including SQLite rebuilds, constraints,
indexes, and generated rollback scripts, use
[bb-codegen --migrations](codegen.md#stage-6-database-migrations-sqlite).
Its up files use this tool's existing version, checksum, and ledger
conventions. `bb-migrate up` remains the only automatic application step;
the generator never connects to an application database. The older
`bb-migrate generate/verify` workflow for hand-written history is unchanged.
