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

The handler hooks are intentionally not implemented by the generator. Implement them in application code, where request parsing, schema validation, persistence, authorization, and response serialization can be tailored to the application. The generated registration function only binds the selected HTTP methods and paths; it does not create a router abstraction or imply that CRUD behavior is implemented.

## Generate and check

Pass the resource and its referenced schema together:

```sh
bb-codegen generate --out generated schemas/task.schema.json schemas/task.resource.json
bb-codegen check --out generated schemas/task.schema.json schemas/task.resource.json
```

The resource generator uses the current `bb_server_add_route` and `bb_http_handler_cb` API. Generated files are deterministic and should be committed with their manifests.
