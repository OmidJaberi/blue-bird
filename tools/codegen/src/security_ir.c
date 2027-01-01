#include "security_ir.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *const bb_codegen_web_operation_names[BB_WEB_OPERATION_COUNT] = {
    "list", "create", "get", "update", "delete"
};

static const char *string_value(bb_json_t *v)
{
    return v && bb_json_get_type(v) == BB_JSON_TEXT ? bb_json_get_value_text(v) : NULL;
}

static const char *text(bb_json_t *obj, const char *key)
{
    return string_value(bb_json_object_get_value(obj, key));
}

/* The JSON API exposes object size and named lookups; count every recognized
 * key to reject unknown properties without relying on object iteration. */
static int only_keys(bb_json_t *obj, const char *const *keys, size_t count)
{
    if (!obj || bb_json_get_type(obj) != BB_JSON_OBJECT) return 0;
    size_t present = 0;
    for (size_t i = 0; i < count; ++i)
        if (bb_json_object_get_value(obj, keys[i])) ++present;
    return present == bb_json_get_size(obj);
}

#define ONLY(obj, keys) only_keys(obj, keys, sizeof(keys) / sizeof((keys)[0]))

int bb_codegen_web_properties_valid(bb_json_t *manifest)
{
    static const char *const keys[] = {
        "version", "kind", "name", "schema", "path", "operations", "security_policy"
    };
    return ONLY(manifest, keys);
}

static int operation_index(const char *name)
{
    if (name)
        for (int i = 0; i < BB_WEB_OPERATION_COUNT; ++i)
            if (strcmp(name, bb_codegen_web_operation_names[i]) == 0) return i;
    return -1;
}

unsigned int bb_codegen_web_operations(bb_json_t *manifest)
{
    bb_json_t *ops = bb_json_object_get_value(manifest, "operations");
    if (!ops) return (1u << BB_WEB_OPERATION_COUNT) - 1u;
    if (bb_json_get_type(ops) != BB_JSON_ARRAY) return 0;
    unsigned int mask = 0;
    for (size_t i = 0; i < bb_json_get_size(ops); ++i) {
        int op = operation_index(string_value(bb_json_array_get_index(ops, (unsigned int)i)));
        if (op < 0 || (mask & (1u << op))) return 0;
        mask |= 1u << op;
    }
    return mask;
}

static int ascii_letter(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static int identifier(const char *s)
{
    if (!s || (!ascii_letter(*s) && *s != '_') || strlen(s) > 96) return 0;
    for (++s; *s; ++s)
        if (!ascii_letter(*s) && *s != '_' && !(*s >= '0' && *s <= '9')) return 0;
    return 1;
}

/* Output filenames must not alias on case-insensitive filesystems. */
static int names_equal_folded(const char *a, const char *b)
{
    while (*a && *b) {
        char ac = *a++, bc = *b++;
        if (ac >= 'A' && ac <= 'Z') ac = (char)(ac + ('a' - 'A'));
        if (bc >= 'A' && bc <= 'Z') bc = (char)(bc + ('a' - 'A'));
        if (ac != bc) return 0;
    }
    return *a == *b;
}

static size_t find_manifest(const bb_codegen_project_t *p, const char *kind, const char *name)
{
    if (name)
        for (size_t i = 0; i < p->count; ++i)
            if (!strcmp(p->manifests[i].kind, kind) && !strcmp(p->manifests[i].name, name))
                return i;
    return p->count;
}

static size_t find_permission(const bb_codegen_ir_policy_t *p, const char *name)
{
    if (name)
        for (size_t i = 0; i < p->permission_count; ++i)
            if (!strcmp(p->permissions[i], name)) return i;
    return p->permission_count;
}

static size_t find_role(const bb_codegen_ir_policy_t *p, const char *name)
{
    if (name)
        for (size_t i = 0; i < p->role_count; ++i)
            if (!strcmp(p->roles[i].name, name)) return i;
    return p->role_count;
}

void bb_codegen_security_destroy(bb_codegen_ir_policy_t *p)
{
    if (!p) return;
    if (p->roles)
        for (size_t i = 0; i < p->role_count; ++i) free(p->roles[i].permissions);
    free(p->roles);
    free(p->permissions);
    free(p);
}

static int parse_declarations(bb_codegen_ir_manifest_t *m)
{
    static const char *const keys[] = {"version", "kind", "name", "roles", "permissions", "rules"};
    static const char *const role_keys[] = {"name", "permissions"};
    bb_json_t *roles = bb_json_object_get_value(m->manifest, "roles");
    bb_json_t *permissions = bb_json_object_get_value(m->manifest, "permissions");
    bb_json_t *rules = bb_json_object_get_value(m->manifest, "rules");
    if (m->version != 1 || !identifier(m->name) || !ONLY(m->manifest, keys) ||
        !roles || bb_json_get_type(roles) != BB_JSON_ARRAY ||
        !permissions || bb_json_get_type(permissions) != BB_JSON_ARRAY ||
        !rules || bb_json_get_type(rules) != BB_JSON_ARRAY) {
        fprintf(stderr, "bb-codegen: %s: security.policy requires version 1, identifier name, roles/permissions/rules arrays and no unsupported properties\n", m->path);
        return -1;
    }
    bb_codegen_ir_policy_t *p = calloc(1, sizeof(*p));
    if (!p) return -1;
    m->policy = p;
    p->name = m->name;
    size_t np = bb_json_get_size(permissions), nr = bb_json_get_size(roles);
    /* Keep generated enum values representable, and bound quadratic lookups. */
    if (np > 1024 || nr > 1024) {
        fprintf(stderr, "bb-codegen: %s: at most 1024 roles and permissions per policy\n", m->path);
        return -1;
    }
    if (np && !(p->permissions = calloc(np, sizeof(*p->permissions)))) return -1;
    if (nr && !(p->roles = calloc(nr, sizeof(*p->roles)))) return -1;
    for (size_t i = 0; i < np; ++i) {
        const char *name = string_value(bb_json_array_get_index(permissions, (unsigned int)i));
        if (!identifier(name) || find_permission(p, name) != p->permission_count ||
            (!strcmp(name, "invalid") || !strcmp(name, "t"))) {
            fprintf(stderr, "bb-codegen: %s: permissions[%zu]: invalid, reserved or duplicate permission name '%s'\n",
                    m->path, i, name ? name : "(not a string)");
            return -1;
        }
        p->permissions[p->permission_count++] = name;
    }
    for (size_t i = 0; i < nr; ++i) {
        bb_json_t *role = bb_json_array_get_index(roles, (unsigned int)i);
        const char *name = text(role, "name");
        bb_json_t *grants = bb_json_object_get_value(role, "permissions");
        if (!ONLY(role, role_keys) || !identifier(name) || (!strcmp(name, "invalid") || !strcmp(name, "t")) ||
            find_role(p, name) != p->role_count || !grants || bb_json_get_type(grants) != BB_JSON_ARRAY) {
            fprintf(stderr, "bb-codegen: %s: roles[%zu]: invalid, reserved or duplicate role '%s' (requires permissions array, no unsupported properties)\n",
                    m->path, i, name ? name : "(not a string)");
            return -1;
        }
        bb_codegen_ir_role_t *r = &p->roles[p->role_count++];
        r->name = name;
        size_t n = bb_json_get_size(grants);
        if (n > np) {
            fprintf(stderr, "bb-codegen: %s: role '%s': too many permission assignments\n", m->path, name);
            return -1;
        }
        if (n && !(r->permissions = calloc(n, sizeof(*r->permissions)))) return -1;
        for (size_t j = 0; j < n; ++j) {
            const char *grant = string_value(bb_json_array_get_index(grants, (unsigned int)j));
            size_t target = find_permission(p, grant);
            if (target == np) {
                fprintf(stderr, "bb-codegen: %s: role '%s': unknown permission '%s'\n", m->path, name, grant ? grant : "(not a string)");
                return -1;
            }
            for (size_t k = 0; k < r->permission_count; ++k)
                if (r->permissions[k] == target) {
                    fprintf(stderr, "bb-codegen: %s: role '%s': duplicate assignment '%s'\n", m->path, name, grant);
                    return -1;
                }
            r->permissions[r->permission_count++] = target;
        }
    }
    return 0;
}

static int parse_access(const bb_codegen_ir_manifest_t *m, bb_json_t *rule, bb_codegen_access_t *out)
{
    const char *access = text(rule, "access");
    bb_json_t *permission = bb_json_object_get_value(rule, "permission");
    bb_json_t *role = bb_json_object_get_value(rule, "role");
    if (!access) return -1;
    if (!strcmp(access, "permission")) {
        out->mode = BB_ACCESS_PERMISSION;
        out->target = find_permission(m->policy, string_value(permission));
        return !role && out->target < m->policy->permission_count ? 0 : -1;
    }
    if (!strcmp(access, "role")) {
        out->mode = BB_ACCESS_ROLE;
        out->target = find_role(m->policy, string_value(role));
        return !permission && out->target < m->policy->role_count ? 0 : -1;
    }
    if (permission || role) return -1;
    if (!strcmp(access, "public")) out->mode = BB_ACCESS_PUBLIC;
    else if (!strcmp(access, "authenticated")) out->mode = BB_ACCESS_AUTHENTICATED;
    else if (!strcmp(access, "deny")) out->mode = BB_ACCESS_DENY;
    else return -1; /* including owner: no trusted object context in the web API */
    return 0;
}

static int resolve_rules(bb_codegen_project_t *p, bb_codegen_ir_manifest_t *m,
                         bb_codegen_access_t *defaults)
{
    static const char *const keys[] = {"resource", "operation", "access", "permission", "role"};
    bb_json_t *rules = bb_json_object_get_value(m->manifest, "rules");
    for (size_t i = 0; i < bb_json_get_size(rules); ++i) {
        bb_json_t *rule = bb_json_array_get_index(rules, (unsigned int)i);
        const char *resource = text(rule, "resource");
        const char *operation = text(rule, "operation");
        size_t index = find_manifest(p, "web.resource", resource);
        if (!ONLY(rule, keys)) {
            fprintf(stderr, "bb-codegen: %s: rules[%zu]: malformed or unsupported property (ownership is not supported)\n", m->path, i);
            return -1;
        }
        if (index == p->count || p->manifests[index].resource_policy != m->policy) {
            fprintf(stderr, "bb-codegen: %s: rules[%zu]: resource '%s' missing or not bound to this security_policy\n",
                    m->path, i, resource ? resource : "(not a string)");
            return -1;
        }
        bb_codegen_ir_manifest_t *r = &p->manifests[index];
        bb_codegen_access_t *slot = &defaults[index];
        if (bb_json_object_get_value(rule, "operation")) {
            int op = operation_index(operation);
            if (op < 0 || !(r->web_operations & (1u << op))) {
                fprintf(stderr, "bb-codegen: %s: rules[%zu]: unknown or disabled operation '%s' on '%s'\n",
                        m->path, i, operation ? operation : "(not a string)", resource);
                return -1;
            }
            slot = &r->access[op];
        }
        if (slot->mode != BB_ACCESS_UNSPECIFIED) {
            fprintf(stderr, "bb-codegen: %s: rules[%zu]: duplicate/conflicting rule for %s/%s\n",
                    m->path, i, resource, operation ? operation : "(resource default)");
            return -1;
        }
        if (parse_access(m, rule, slot)) {
            const char *access = text(rule, "access");
            const char *role = text(rule, "role");
            const char *permission = text(rule, "permission");
            fprintf(stderr, "bb-codegen: %s: rules[%zu] (%s/%s): invalid access, undefined role/permission, or unsupported feature (ownership is not supported): access='%s', role='%s', permission='%s'\n",
                    m->path, i, resource, operation ? operation : "(resource default)",
                    access ? access : "(absent/invalid)", role ? role : "(absent/invalid)",
                    permission ? permission : "(absent/invalid)");
            return -1;
        }
    }
    return 0;
}

/* Generated bases are literal, with one :id segment appended for item
 * routes. Reject collisions involving a policy-bound resource because the
 * existing router dispatches the first matching method/path. */
static int protected_path_valid(const bb_codegen_ir_manifest_t *r)
{
    const char *path = text(r->manifest, "path");
    if (!path || *path != '/' || !path[1] || strlen(path) > 400 ||
        path[strlen(path) - 1] == '/') return 0;
    size_t segments = 0, length = 0;
    for (const char *c = path + 1; ; ++c) {
        if (*c == '/' || !*c) {
            if (!length || length >= 256) return 0;
            ++segments;
            length = 0;
            if (!*c) break;
        } else {
            if (!ascii_letter(*c) && !(*c >= '0' && *c <= '9') && *c != '-' && *c != '_')
                return 0;
            ++length;
        }
    }
    unsigned int item_mask = (1u << BB_WEB_GET) | (1u << BB_WEB_UPDATE) | (1u << BB_WEB_DELETE);
    return segments + ((r->web_operations & item_mask) != 0) <= 20;
}

static int one_segment_below(const char *base, const char *other)
{
    size_t n = strlen(base);
    return !strncmp(base, other, n) && other[n] == '/' &&
        other[n + 1] && !strchr(other + n + 1, '/');
}

static int overlapping_routes(const bb_codegen_ir_manifest_t *a, const bb_codegen_ir_manifest_t *b)
{
    const char *ap = text(a->manifest, "path"), *bp = text(b->manifest, "path");
    if (!ap || !bp) return 0; /* malformed resource is rejected by generator */
    if (!strcmp(ap, bp) && (a->web_operations & b->web_operations)) return 1;
    return ((a->web_operations & (1u << BB_WEB_GET)) && (b->web_operations & (1u << BB_WEB_LIST)) &&
            one_segment_below(ap, bp)) ||
           ((b->web_operations & (1u << BB_WEB_GET)) && (a->web_operations & (1u << BB_WEB_LIST)) &&
            one_segment_below(bp, ap));
}

int bb_codegen_security_resolve(bb_codegen_project_t *p)
{
    for (size_t i = 0; i < p->count; ++i) {
        bb_codegen_ir_manifest_t *m = &p->manifests[i];
        if (strcmp(m->kind, "security.policy")) continue;
        for (size_t j = 0; j < i; ++j) {
            const bb_codegen_ir_manifest_t *other = &p->manifests[j];
            if (!strcmp(other->kind, "security.policy") && names_equal_folded(m->name, other->name)) {
                fprintf(stderr, "bb-codegen: %s: policy output filename aliases %s on case-insensitive filesystems\n", m->path, other->path);
                return -1;
            }
        }
        if (parse_declarations(m)) return -1;
    }
    for (size_t i = 0; i < p->count; ++i) {
        bb_codegen_ir_manifest_t *r = &p->manifests[i];
        if (strcmp(r->kind, "web.resource") || !bb_json_object_get_value(r->manifest, "security_policy"))
            continue;
        const char *name = text(r->manifest, "security_policy");
        size_t index = find_manifest(p, "security.policy", name);
        if (index == p->count || r->version != 1) {
            fprintf(stderr, "bb-codegen: %s: invalid version or unknown security_policy '%s' (include it in the project)\n",
                    r->path, name ? name : "(not a string)");
            return -1;
        }
        r->resource_policy = p->manifests[index].policy;
        if (!identifier(r->name) || !identifier(text(r->manifest, "schema")) || !protected_path_valid(r)) {
            fprintf(stderr, "bb-codegen: %s: security-managed resource requires identifier name/schema and a literal route base within router segment limits\n", r->path);
            return -1;
        }
        size_t *deps = realloc(r->dependencies, (r->dependency_count + 1) * sizeof(*deps));
        if (!deps) return -1;
        r->dependencies = deps;
        r->dependencies[r->dependency_count++] = index;
    }
    for (size_t i = 0; i < p->count; ++i) {
        bb_codegen_ir_manifest_t *a = &p->manifests[i];
        if (strcmp(a->kind, "web.resource")) continue;
        for (size_t j = i + 1; j < p->count; ++j) {
            bb_codegen_ir_manifest_t *b = &p->manifests[j];
            if (strcmp(b->kind, "web.resource") || (!a->resource_policy && !b->resource_policy)) continue;
            if (names_equal_folded(a->name, b->name)) {
                fprintf(stderr, "bb-codegen: %s: resource output filename aliases %s on case-insensitive filesystems\n", a->path, b->path);
                return -1;
            }
            if (overlapping_routes(a, b)) {
                fprintf(stderr, "bb-codegen: %s: route overlaps security-managed resource in %s\n", a->path, b->path);
                return -1;
            }
        }
    }
    bb_codegen_access_t *defaults = calloc(p->count, sizeof(*defaults));
    if (!defaults) return -1;
    int rc = -1;
    for (size_t i = 0; i < p->count; ++i)
        if (p->manifests[i].policy && resolve_rules(p, &p->manifests[i], defaults))
            goto done;
    for (size_t i = 0; i < p->count; ++i) {
        bb_codegen_ir_manifest_t *r = &p->manifests[i];
        if (!r->resource_policy) continue;
        for (int op = 0; op < BB_WEB_OPERATION_COUNT; ++op) {
            if (!(r->web_operations & (1u << op))) continue;
            bb_codegen_access_t *a = &r->access[op];
            if (defaults[i].mode == BB_ACCESS_DENY &&
                a->mode != BB_ACCESS_UNSPECIFIED && a->mode != BB_ACCESS_DENY) {
                fprintf(stderr, "bb-codegen: %s: policy '%s': %s cannot override an explicit resource denial\n",
                        r->path, r->resource_policy->name, bb_codegen_web_operation_names[op]);
                goto done;
            }
            if (a->mode == BB_ACCESS_UNSPECIFIED) *a = defaults[i];
            if (a->mode == BB_ACCESS_UNSPECIFIED) a->mode = BB_ACCESS_DENY;
        }
    }
    rc = 0;
done:
    free(defaults);
    return rc;
}
