# Security policy code generation

A `security.policy` manifest declares role membership requirements and
permissions for generated HTTP resource operations. It does not implement user
accounts, login, role storage, or a new authentication scheme. Authorization
uses the existing [security sessions](../security/sessions.md) API and the
existing [web router](../web/routing.md).

## Manifest and project binding

Include the policy, each resource that uses it, and their persistence schemas
in **the same** `bb-codegen generate` or `check` invocation.

```json
{
    "version": 1,
    "kind": "security.policy",
    "name": "TaskAccess",
    "permissions": ["edit_tasks"],
    "roles": [
        { "name": "editor", "permissions": ["edit_tasks"] },
        { "name": "admin", "permissions": ["edit_tasks"] }
    ],
    "rules": [
        { "resource": "SecuredTaskResource", "access": "authenticated" },
        { "resource": "SecuredTaskResource", "operation": "list", "access": "public" },
        { "resource": "SecuredTaskResource", "operation": "update", "access": "permission", "permission": "edit_tasks" },
        { "resource": "SecuredTaskResource", "operation": "delete", "access": "role", "role": "admin" }
    ]
}
```

The resource explicitly references its policy:

```json
{
    "version": 1,
    "kind": "web.resource",
    "name": "SecuredTaskResource",
    "schema": "Task",
    "path": "/api/tasks",
    "security_policy": "TaskAccess",
    "operations": ["list", "create", "get", "update", "delete"]
}
```

Policy manifests require version 1 and the three arrays shown above (empty
arrays are allowed). Policy, role and permission names are case-sensitive
ASCII C identifiers of at most 96 characters. The role and permission names
`invalid` and `t` are reserved by the generated C declarations. There may
be up to 1024 roles and 1024 permissions per policy. Role/permission names are
scoped to that policy. Generated policy filenames and resource filenames where
a policy is bound must not alias on case-insensitive filesystems. A role grants zero or more declared permissions; the
application decides which roles a particular authenticated user belongs to.

A resource can bind exactly one policy. All rule targets must be included
`web.resource` manifests explicitly bound to that same policy. An operation
must be present in the resource's operation list (or one of the five default
operations). A rule with no `operation` key is the resource-level default;
a rule with an `operation` key applies only to that operation.

### Access modes

| `access` | Additional rule property | Effective requirement |
|---|---|---|
| `public` | None | No session or role lookup |
| `authenticated` | None | A current session from `bb_session_get` |
| `permission` | `permission`: declared permission name | Current session and membership in at least one granting role |
| `role` | `role`: declared role name | Current session and membership in the named role |
| `deny` | None | Always forbidden, including administrators |

A permission with no granting role denies all requests. A user can have
multiple roles. For a permission check all relevant roles are queried;
any lookup error denies the request, even if another role grants access.

An operation rule overrides the resource-level default, except that an
explicit resource-level `deny` is absolute: an allowing operation override
is rejected as a conflict. An explicit operation-level denial overrides any
allowing default. If there is neither an operation rule nor a resource default,
a policy-bound operation is denied. The order of rules does not affect
resolution. Duplicate rules at either scope are invalid, even if identical.

Example of a disabled operation independent of other rules:

```json
{ "resource": "SecuredTaskResource", "operation": "delete", "access": "deny" }
```

Do not add this to the example unchanged; replace its existing delete rule.

The project IR rejects unknown references, duplicate declarations or
assignments, duplicate JSON object keys, invalid value types, unsupported
properties and access modes, competing rules, and invalid policy bindings.
A policy-bound route base must be literal (ASCII letters, digits, underscores,
hyphens and slash separators within the router's segment limits). Overlapping
generated method/path registrations involving a policy-bound resource are
rejected, including overlap between a list route and a parameterized get route.
These checks run before dispatching to any generator. Unknown web-resource
properties are rejected instead of silently ignoring misspelled policy bindings.

## Generated C and HTTP behavior

For `TaskAccess`, codegen writes `TaskAccess_policy.generated.h` and
`TaskAccess_policy.generated.c` containing the role/permission declarations,
role-to-permission evaluation and `TaskAccess_authorize()`. Include the
generated policy and resource sources in your build and link
`bluebird_security`, `bluebird_web` and `bluebird_persist` (or the umbrella
framework target). There is no separate policy initialization, global role
database, middleware installation, or router to configure.

Define these application-owned hooks (declared in the generated header):

```c
const char *TaskAccess_session_id(bb_request_t *req);
int TaskAccess_user_has_role(const char *user_id, const char *role);
```

The first extracts the complete NUL-terminated credential using the
application's established session transport, returning NULL if absent,
malformed or ambiguous. The returned string is borrowed and must remain valid
until the generated authorization call finishes. Do not truncate a credential
or return a pointer to a local array. The generator validates the returned
ID via `bb_session_get` before using its stored user ID. Session creation,
login, logout and expiration remain the responsibility of the real security
module and application.

The second hook uses **trusted server-side membership data** for the
authenticated session's `user_id`. Return exactly 1 for a member, 0 for a
nonmember, and any other value for failure. Do not trust a role, permission or
user-ID claim in a request header, query parameter, body or cookie. Missing
required hooks produce link errors; there is no permissive stub. The policy
source references the session extractor even when all bound routes are
public/denied, but those routes never call it; the role hook is referenced
when there are declared roles.

Register routes exactly as before:

```c
SecuredTaskResource_register_routes(server);
```

The generated registration function binds private guarded wrappers using
`bb_server_add_route`. Each wrapper checks the operation's resolved policy
*before* invoking its application handler:

- Public proceeds without authentication.
- Missing, invalid, expired or revoked session on a protected operation
  returns HTTP 401.
- Missing role/permission, failed membership lookup, or explicit/default denial
  returns HTTP 403.
- Denials return a failure to the existing HTTP pipeline, set `Cache-Control:
  no-store`, and never invoke the application handler. Always-denied wrappers
  do not even reference their declared application handler at link time.

The resource still exposes the same handler signatures and typed repository
helpers. Item routes are registered with Blue-Bird's actual `/:id` syntax;
OpenAPI keeps its standard `/{id}` syntax. Application handlers may retrieve
the route parameter with `bb_request_get_param(req, "id")`.

OpenAPI adds the `x-blue-bird-access` vendor extension to each managed
operation (policy, access, and role/permission when applicable), relevant
401/403 responses, and `"security": []` for explicitly public operations.
It deliberately does not invent an OpenAPI security scheme: the application
must document its own credential transport and any authentication challenge.

### Legacy resources

A resource without `security_policy` still registers its application handlers
directly, with no generated authorization. Like the previous stage, it must
be protected by the application when appropriate. Binding a policy is explicit
opt-in; forgetting to bind a resource is not equivalent to declaring it public.
If a policy rule references an unbound resource, or a bound policy is missing
from the invocation, generation fails rather than reverting to legacy behavior.
The single-manifest generation API cannot emit a policy-managed resource:
use the validated project-aware path.

Regenerate and review all artifacts together. `check` detects stale or missing
policy/source/OpenAPI files without writing them. Generated output is
deterministic for the same manifest content regardless of CLI input order.
Declaration order determines generated enum values; do not persist those
numbers or expose them as application protocol values. Generation is not an
atomic multi-file transaction; never compile or deploy after a failed command.

## Application responsibilities and limitations

- Use the existing authentication API, secure credential extraction and
  transport (including TLS, cookie settings, CSRF protection for cookie-based
  changes, and scheme-specific 401 challenges as appropriate). Codegen chooses
  no token, cookie or header convention.
- Maintain current role membership, account disabling/revocation, application
  authorization for non-generated routes, and any needed synchronization of
  session-store access. Generated policy functions have no new mutable state.
- Request decoding, validation, serialization, business rules, and actual
  repository operations remain application-owned. The typed persistence
  helpers and application hook symbols are **not** automatically authorized
  if called outside the generated guarded routes. Pre-middleware runs before
  the generated route guard; it must not perform protected business operations.
- The web router uses first-match registration. Codegen checks overlaps among
  included resources only; do not shadow or bypass guarded routes with
  manually registered handlers or resources absent from the generation set.
  Existing middleware may independently restrict public routes.
- Ownership, tenant/row-level authorization, attribute-based conditions,
  role inheritance, per-role negative grants, Boolean combinations of multiple
  requirements, automatic role assignment, external token/JWT/OAuth validation,
  and authorization of WebSocket/non-HTTP handlers are unsupported. In
  particular the guard only has request/response and session identity, not a
  trusted loaded entity or transaction; an ID in a URL/body is not ownership
  evidence. Ownership declarations (including any owner field) are rejected,
  not translated into permissive checks. Implement object-level checks in
  application logic before touching data, with appropriate transactional
  guarantees.

See the [Todo security codegen example](../../examples/todo/security_codegen/README.md).
