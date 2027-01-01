# Web resource code generation

`bb-codegen` supports `web.resource` manifests alongside `persist.schema` manifests. A resource connects an existing persistence schema to an HTTP route contract, generates handler-hook declarations and route-registration code, and emits an OpenAPI 3.0.3 document.

## Manifest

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

`name` and `schema` must be C identifiers. `schema` must identify a `persist.schema` manifest included in the same generation/check invocation. `path` must be an absolute route path without a trailing slash or unsafe characters. `operations` is optional; when omitted, all five operations are generated. When present, it must be a non-empty array containing unique values from `list`, `create`, `get`, `update`, and `delete`.

## Generated files

For `TaskResource`, the generator writes:

- `TaskResource_resource.generated.h` — declarations for application-owned handler hooks and a route registration function.
- `TaskResource_resource.generated.c` — calls to `bb_server_add_route` using those hooks.
- `TaskResource.openapi.generated.json` — an OpenAPI 3.0.3 path document.

The handler hooks are intentionally not implemented by the generator. Implement them in application code, where request parsing, authorization, and response serialization can be tailored to the application.

The generated header also includes the referenced `<Schema>_schema.generated.h` and exposes typed repository adapters for the selected operations:

- `TaskResource_repo_list()` delegates to the schema repository's `find_all` wrapper.
- `TaskResource_repo_create()` delegates to its validated insert wrapper.
- `TaskResource_repo_get()` delegates to its primary-key lookup wrapper.
- `TaskResource_repo_update()` delegates to its validated update wrapper.
- `TaskResource_repo_delete()` delegates to its primary-key remove wrapper.

These adapters keep persistence operations reusable without coupling HTTP handlers to a global repository or hidden application state. Pass the repository explicitly from your application-owned handler context. The `list` adapter returns a backend-allocated contiguous array of schema structs through `void **items`; the caller owns that allocation and must release it with `free()`.

For a legacy resource without `security_policy`, registration binds the application handlers directly. With a `security_policy` reference, it instead binds generated guarded handlers that authorize the operation before invoking the application handler. Policy-managed operations without a resolved allow rule deny access. See [security policy codegen](security-policy-codegen.md) for the binding, rule syntax, and required application hooks. Request parsing, serialization, pagination, business rules, and object-level authorization remain application responsibilities.

The runtime router uses `/:id` for item operations; the generated OpenAPI document uses `/{id}`. Rebuild generated resource registrations from their manifests to obtain the corrected runtime syntax.

## Generate and check

Pass the resource and its referenced schema together:

```sh
bb-codegen generate --out generated schemas/task.schema.json schemas/task.resource.json
bb-codegen check --out generated schemas/task.schema.json schemas/task.resource.json
```

The resource generator uses the current `bb_server_add_route` and `bb_http_handler_cb` API. Generated files are deterministic and should be committed with their manifests.
