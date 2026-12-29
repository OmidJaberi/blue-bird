# bb-codegen

`bb-codegen` turns small JSON manifests into generated C code. It generates
Persist schemas (a struct + `bb_field_t[]` + `bb_schema_t`) and web resource
scaffolding (HTTP route registration, handler hooks, and schema-aware OpenAPI output).

It's built to be a **universal manifest tool**, not a persist-only script:
every manifest carries a `"kind"` field, and each kind is handled by an
independent generator registered with the tool's core. `persist.schema` and `web.resource` are currently supported; the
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
contiguous array that the caller must free. HTTP request parsing, authorization,
serialization, pagination, and response policy remain application-owned; this
keeps route wiring aligned with the current `bb_http_handler_cb` API.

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
remain responsible for enforcing authorization and validating/serializing
incoming HTTP payloads.
