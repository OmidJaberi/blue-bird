# bb-codegen

`bb-codegen` turns small JSON manifests into generated C code. It generates
Persist schemas (a struct + `bb_field_t[]` + `bb_schema_t`) and web resource
scaffolding (HTTP route registration, handler hooks, and schema-aware OpenAPI output),
plus declarative security policies integrated with generated resource guards.

It's built to be a **universal manifest tool**, not a persist-only script:
every manifest carries a `"kind"` field, and each kind is handled by an
independent generator registered with the tool's core. `persist.schema`, `web.resource`, and `security.policy` are currently supported; the
loader/dispatcher remains kind-agnostic, and new manifest kinds plug in through
the generator registry.

---

# Writing a Manifest

Manifests live next to the code that uses them (e.g.
`examples/todo/schemas/task.schema.json`), not in a central location — the
same way a `.proto` file sits next to the service that uses it.

```json
{
    "version": 1,
    "kind": "persist.schema",
    "name": "Task",
    "table": "tasks",
    "fields": [
        { "name": "id", "type": "uuid", "primary_key": true },
        { "name": "name", "type": "string", "size": 64 },
        { "name": "status", "type": "string", "size": 64 },
        { "name": "org_id", "type": "int", "references": { "schema": "Organization", "field": "id" } }
    ]
}
```

Field options: `type` (`int`, `string`, `uuid`, `blob`), `size` (required
for `string`/`blob`), `primary_key`, `required`, `unique`,
`auto_generate` (only on a `uuid` field: repository inserts fill it when
empty), `references` (`{ "schema": ..., "field": ... }`), and generated-code
constraints/defaults:

| Option | Supported types | Behavior |
|---|---|---|
| `default` | `int`, `string` | Applied by `<Name>_init()` after zero-initialization |
| `min`, `max` | `int` | Checked by `<Name>_validate()` |
| `min_length`, `max_length` | `string` | Checked by `<Name>_validate()` |

String constraints are checked against the bounded field buffer. `max_length`
must be smaller than `size` so the terminating NUL always fits. A `required`
string must be non-empty. The generated validator also rejects a string field
whose buffer has no NUL terminator. The generic runtime schema metadata remains
unchanged; these application-level constraints are enforced by generated
helpers and the generated repository's insert/update wrappers. Direct calls to
the generic `bb_repo_*` API do not invoke them.

Generated headers additionally provide `<Name>_repo_t`, initialization,
insert/update/remove/find helpers, and typed `<Name>_query_where_<field>()` helpers
for `int`, `string`, and `uuid` fields. They are thin wrappers over the
existing persistence API, not a second repository implementation.

The storage runtime currently supports only `int`, `string`, `uuid`, and
`blob`. Wider integer types, booleans, floating-point values, nullable storage,
and enum metadata are intentionally not accepted as aliases yet: adding them
requires matching serialization and backend semantics, not merely new C
member declarations. A reference is resolved project-wide: the referenced
schema manifest and field must be part of the same `bb-codegen generate`/`check`
invocation. See [Field Flags](../persist/schemas.md#field-flags) for what each
flag does today.

---

# Generating

```bash
bb-codegen generate --out <dir> path/to/manifest.schema.json
```

Writes `<Name>_schema.generated.h` (the struct + `extern` declarations) and
`<Name>_schema.generated.c` (the `bb_field_t[]` + `bb_schema_t`
definitions) into `<dir>`. Multiple manifests can be passed at once — the
shell expands the glob, the tool does not do its own directory scanning. The
complete input set is loaded and validated before any generator writes files.

```c
#include "Task_schema.generated.h"

bb_repo_init(&repo, api, handle, &Task_schema);
```

---

# Checking for Drift

```bash
bb-codegen check --out <dir> path/to/manifest.schema.json
```

Regenerates in memory and diffs against what's on disk. Exits non-zero and
names the stale files if a manifest was edited without regenerating —
intended as a CI step, not something you run by hand day-to-day.

---

# Project Model and Validation

Before dispatching to generators, `bb-codegen` builds a shared project
intermediate representation (IR). It retains each parsed manifest together
with normalized `kind`, `name`, `version`, source path, and resolved dependency
indices. The JSON remains available to generators, so the IR does not discard
kind-specific metadata.

The project preflight currently checks:

- Every input is a valid manifest with a positive integer version and
  non-empty string `kind` and `name`.
- A `(kind, name)` pair is unique within the input set.
- Every `persist.schema` field reference names a schema in the input set.
- Every `web.resource.schema` reference names a `persist.schema` in the input set.
- The referenced schema contains the requested field.
- Security policies, role/permission assignments, resource bindings, and operation
  access are validated and resolved once in the IR. Duplicate JSON object keys
  and unknown resource/policy properties are rejected.

Preflight happens before generation/check dispatch, avoiding partially updated
output when a cross-manifest reference is unresolved. Dependency edges are
available to future generators through `ir.h`; reference cycles are not
rejected because schema references do not necessarily imply generation order.

Example:

```bash
bb-codegen generate --out generated schemas/*.schema.json
```

If `Task` references `Organization.id`, both schema manifests must be included
in that command.

---

# Generated Code Is Committed

Generated `.h`/`.c` files are committed to the repository, not produced as
part of the normal build. This was a deliberate trade-off:

- **Committed** means a fresh clone builds with nothing extra — no
  bootstrapping the codegen tool before the rest of the tree can compile,
  no editor/LSP red squiggles for headers that don't exist yet.
- The risk (a manifest edited without regenerating) is caught by
  `bb-codegen check` running as a normal test (see
  `examples/todo/CMakeLists.txt` for the `regenerate_todo_schemas` /
  `examples.todo_schema_check` pattern), the same way a linter would catch
  a formatting drift.

When you edit a manifest, regenerate manually and commit both together:

```bash
bb-codegen generate --out schemas/generated schemas/*.schema.json
git add schemas/
```

---

# Known Bootstrapping Edge Case

If the generated files for an example/app are deleted (or missing on a
fresh clone before the first `bb-codegen generate` run), CMake's configure
step fails for that target — and because it's one CMake project, that
failure currently blocks configuring the whole tree, including building
`bb-codegen` itself. Work around it by disabling examples for the
bootstrap step:

```bash
cmake -DBUILD_EXAMPLES=OFF ..
make bb-codegen
./bb-codegen generate --out path/to/schemas/generated path/to/manifest.schema.json
cmake -DBUILD_EXAMPLES=ON ..
make
```

Not yet fixed at the CMake level — tracked as a follow-up (splitting
`bb-codegen`'s own build out from the rest of the tree's configure).

---

# Web Resources and OpenAPI

`web.resource` manifests describe a route collection backed by a named
`persist.schema` manifest. For example:

```json
{
  "version": 1,
  "kind": "web.resource",
  "name": "TaskResource",
  "schema": "Task",
  "path": "/api/tasks",
  "operations": ["list", "create", "get", "update", "delete"]
}
```

`name` and `schema` must be C identifiers. `schema` must resolve to a
`persist.schema` included in the same generation/check invocation. `path`
must be a safe absolute path without a trailing slash. `operations` is
optional (all five operations by default); when present it must be a non-empty
array of unique values from `list`, `create`, `get`, `update`, and `delete`.

The generator writes:

- `<Name>_resource.generated.h` — handler-hook declarations and a route
  registration function.
- `<Name>_resource.generated.c` — `bb_server_add_route()` registrations.
- `<Name>.openapi.generated.json` — an OpenAPI 3.0.3 document with schema-derived
  component models, request bodies, response models, and typed `{id}` parameters.

The handler hooks are application-owned. The generated resource header
includes the referenced schema header and supplies typed repository adapters
for the selected CRUD operations. The adapters accept an explicit
`<Schema>_repo_t *`, delegate to the schema's validated repository wrappers,
and avoid hidden global state. The list adapter returns a backend-allocated
contiguous array that the caller must free. HTTP request parsing, serialization, pagination, and business logic remain
application-owned. Authorization is application-owned for legacy resources;
resources with `security_policy` receive generated, fail-closed route guards
using the current `bb_http_handler_cb` and session APIs.

Generate/check the resource and its model together:

```bash
bb-codegen generate --out generated schemas/task.schema.json schemas/task.resource.json
bb-codegen check --out generated schemas/task.schema.json schemas/task.resource.json
```

Project preflight also resolves each `web.resource.schema` reference to a
`persist.schema` manifest before dispatching generators. The OpenAPI document
contains a response model named after the schema plus `<Schema>Create` and
`<Schema>Update` request models. It maps `int` to `integer/int32`, `uuid` to
`string/uuid`, `blob` to `string/byte`, and `string` to `string`; supported
`min`, `max`, `min_length`, and `max_length` constraints become OpenAPI schema
constraints and supported field defaults. Create requests omit auto-generated fields and mark required fields without
defaults as required. Non-generated primary keys remain part of the create
request model. Update request properties
are optional. Item operations use the primary-key field type for their `id`
path parameter. The generated OpenAPI is a contract description only: handlers
remain responsible for validating/serializing incoming HTTP payloads and
object-specific access checks. Item registrations use the router's `/:id`
syntax; OpenAPI uses `/{id}`. See [security policy codegen](security-policy-codegen.md)
for generated access control and application-owned identity integration.

---

# Database Migrations (SQLite)

Use the existing `generate` and `check` commands with `--migrations` to
generate versioned SQL changes from the **complete set** of version 1
`persist.schema` manifests. This mode consumes the project IR and the same
schema validator as C generation; it does not generate C files. Run ordinary
codegen separately when updating model code.

```bash
bb-codegen generate --out migrations --migrations schemas/*.schema.json
bb-codegen check    --out migrations --migrations schemas/*.schema.json
```

Use a dedicated, initially empty migration directory for this mode. The last
generated migration contains the previous schema definition; no second set of
manifests or production database is needed. Always include every managed table,
even those that did not change. An omitted table is a proposed removal, not
an instruction to skip it. For an intentionally empty complete project, use
`--migrations --empty` instead of manifest paths.

## Migration schema requirements

The same field types and validation rules as the C generator apply,
including exactly one primary key per schema. SQL names must be plain ASCII
identifiers, unique case-insensitively within their namespace. SQLite reserves
`sqlite_*`, and this mode reserves `bb_schema_migrations` and
`__bb_codegen_*`. Up to 64 fields per table are supported (the existing
migration table-spec limit). SQL identifiers are quoted by the migration
generator, but avoid SQL keywords for use with Persist's current unquoted
SQLite runtime queries. Unknown options are rejected rather than
interpreted as SQL. There is no nullable storage type or rename metadata.

An optional `indexes` property is now accepted on `persist.schema`:

```json
"indexes": [
    { "name": "tasks_status_idx", "fields": ["status"] },
    { "name": "tasks_name_status_idx", "fields": ["name", "status"], "unique": true }
]
```

Index names must be unique across all tables and indexes in the project.
Each index has one or more distinct existing field names in key order.
`unique` is optional, false by default. These are ordinary column indexes,
not expression, partial, or descending indexes. They do not change generated
C layouts.

The following **SQL migration semantics** are applied; ordinary Persist
table creation and the generic C API remain unchanged:

| Manifest | SQLite migration |
|---|---|
| `int`, `string`, `uuid`, `blob` | `INTEGER`, `TEXT`, `TEXT`, `BLOB` (shared bb-migrate type mapping) |
| `primary_key` | `PRIMARY KEY NOT NULL` (one field) |
| `required` | `NOT NULL`; required strings also reject empty values |
| `unique` | `UNIQUE` (redundant for the primary key) |
| `default` | Literal integer/string SQL default, in addition to the existing C initializer |
| `min`, `max`, `min_length`, `max_length` | SQL `CHECK` constraints; string lengths count bytes, like C |
| `size`, `auto_generate` | C metadata only; changes are tracked but do not change SQL storage |
| `references` | Existing project metadata, not a SQL foreign key; automatic migrations containing it are refused |

An absent `required` permits SQL NULL, but the C storage layer still has
no independent nullable representation. SQL defaults apply only when a
column is omitted by SQL; Persist usually inserts all fields, so keep using
generated C initialization/validation. String capacities and application
semantics are not automatically enforced by SQLite. Shrinking a C buffer
requires explicit destructive-change approval and application-level data
review. For FK enforcement and unsupported custom SQL operations, maintain
hand-written migrations using [bb-migrate](migrate.md).

## Versioning, history, and checking

The migration directory contains contiguous `0001_schema.sql`,
`0002_schema.sql`, etc., all loadable by the existing migration tool.
Versions use the existing numeric next-version/filename helpers, not
timestamps or manifest format versions. The up file contains a canonical
project schema snapshot and the previous file's SHA-256 checksum as SQL
comments. Tables, fields, and indexes are ordered by name; index column order
is significant. C-only/reordering changes that do not affect the normalized
schema need no migration; other metadata changes can produce comment-only
migrations.

Every invocation verifies the whole chain, including regenerated SQL and
any matching rollback scripts, with the existing CRLF-normalized checksum
function. A missing intermediate version, edited SQL, missing/edited down
script, or an unmanaged migration is an error. Commit generated migrations
with the manifests and do not hand-edit historical files. Re-running
`generate` without changes writes nothing; `check` writes nothing even when
the directory does not exist. A nonzero check means drift or invalid history/
schema; it prints the structured differences and unsupported changes.

The generated SQL is replayed in an **in-memory SQLite database only** when
the tool is built with `BB_WITH_SQLITE=ON`. Generation never opens an
application database. Use the existing tool separately on a reviewed database:

```bash
bb-migrate status --db app.db --dir migrations
bb-migrate up     --db app.db --dir migrations
```

Existing hand-written migration histories continue to use `bb-migrate
generate/verify/up`. Code-Gen does not automatically adopt unmanaged histories
or existing tables: the first migration uses strict `CREATE TABLE`, not
`IF NOT EXISTS`, to avoid silently accepting a different table shape.
Do not mix generated and hand-written up histories in one managed directory.
For a custom transition, switch that directory to manual management rather
than changing the generated history. Generate from one working copy at a time;
new files use exclusive creation and are never overwritten.

## Destructive changes and rollback

Ordinary additions use `ALTER TABLE ... ADD COLUMN` when possible. Removing
fields, changing types, primary keys, unique/default/required/check constraints,
and adding unique fields may require a transactional table rebuild. Existing
columns are copied explicitly by name; new columns receive their defaults.
The SQL never guesses renames or silently invents data backfills.

Drops, type conversions and buffer shrinkage require
`--allow-destructive` on `generate`. A rename appears as a remove and add;
approve only deliberate drop/add changes. Case-only table/field renames,
adding a primary key column to an existing table, adding a required column
without a default, and unsupported type conversions require a manual
migration. Automatic conversions are limited to int/string, guarded for
canonical, in-range values and destination capacity. Other conversions
(even string/UUID, which share SQLite TEXT affinity) are refused.

Rebuild and drop SQL guards check for unexpected column names/types/key/null
flags, external indexes, triggers, views, and foreign keys. A failed guard,
constraint, conversion or index creation aborts the transaction under
`bb-migrate`; no partial replacement or ledger row is committed. For
conservatism, any view in the database blocks a rebuild/drop. The guards do
not identify every possible out-of-band constraint, custom table option or
index modification. Use only with exclusively managed tables and review/
back up the database before applying migrations. Data-dependent checks may
fail even though the empty scratch replay succeeded.

A down file is created under `migrations/down/` using the same version
and filename only for changes with a data-preserving inverse (e.g. index
changes or reversible constraint changes). A down migration can still fail
if newer rows violate previous constraints. Add/drop tables, add/drop columns,
type conversions and C buffer shrinkage are explicitly marked
`IRREVERSIBLE` in the up file; no pretend rollback is generated.
`bb-migrate` remains forward-only and does not scan `down/` recursively.
Down files are for reviewed, transactional manual recovery; do not feed
them into `bb-migrate up` or manually execute them on a ledger-tracked
database without a coordinated ledger/version recovery plan.

Only SQLite (3.37 or later, for table introspection and ADD COLUMN constraint
checking) is supported by this mode; `--dialect sqlite` is the default.
PostgreSQL is deliberately refused by codegen, although the existing
`bb-migrate` PostgreSQL functionality remains available. With SQLite
disabled, SQL is still generated/checked offline but no scratch execution
is performed.

## Practical example

See [the Todo migration tutorial](../../examples/todo/migration_codegen/README.md).
Starting with the existing task schema, add a field:

```json
{ "name": "priority", "type": "int", "default": 0 }
```

Regenerate to produce the next version, containing:

```sql
ALTER TABLE "tasks" ADD COLUMN "priority" INTEGER DEFAULT 0;
```

Then add an index on `status`; the following version contains
`CREATE INDEX "tasks_status_idx" ON "tasks" ("status");` and its
separate down file contains `DROP INDEX "tasks_status_idx";`.
The column addition is irreversible by policy because dropping it later
could discard new priority values.
