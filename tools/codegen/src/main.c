#include "manifest.h"
#include "ir.h"
#include "schema_migration.h"
#include "generators/persist_schema.h"
#include "generators/web_resource.h"

#include <stdio.h>
#include <string.h>

static void print_usage(const char *argv0)
{
    fprintf(stderr,
        "usage:\n"
        "  %s generate --out <dir> <manifest.json> [manifest2.json ...]\n"
        "  %s check    --out <dir> <manifest.json> [manifest2.json ...]\n"
        "  %s generate --out <migration-dir> --migrations [--dialect sqlite] [--allow-destructive] <schema.json> [...]\n"
        "  %s check    --out <migration-dir> --migrations [--dialect sqlite] <schema.json> [...]\n"
        "\n"
        "  generate   writes generated files into <dir>.\n"
        "  --empty    with --migrations, explicitly declares an empty schema set.\n"
        "  check      fails (nonzero exit) if generated files in <dir> are\n"
        "             missing or don't match what the manifest(s) would\n"
        "             produce right now -- use this in CI.\n"
        "\n"
        "To (re)generate every schema in a directory, expand the glob\n"
        "yourself, e.g.:\n"
        "  %s generate --out schemas/generated schemas/*.schema.json\n",
        argv0, argv0, argv0, argv0, argv0);
}

static void register_generators(void)
{
    bb_codegen_register_generator("persist.schema", &bb_codegen_persist_schema_generator);
    bb_codegen_register_generator("web.resource", &bb_codegen_web_resource_generator);
}

int main(int argc, char **argv)
{
    if (argc < 4)
    {
        print_usage(argv[0]);
        return 2;
    }

    const char *command = argv[1];
    int check_only;

    if (strcmp(command, "generate") == 0)
        check_only = 0;
    else if (strcmp(command, "check") == 0)
        check_only = 1;
    else
    {
        fprintf(stderr, "bb-codegen: unknown command '%s'\n\n", command);
        print_usage(argv[0]);
        return 2;
    }

    if (strcmp(argv[2], "--out") != 0)
    {
        fprintf(stderr, "bb-codegen: expected --out <dir>\n\n");
        print_usage(argv[0]);
        return 2;
    }

    const char *out_dir = argv[3];

    if (argc < 5)
    {
        fprintf(stderr, "bb-codegen: no manifest files given\n\n");
        print_usage(argv[0]);
        return 2;
    }

    register_generators();

    int first = 4, migrations = 0, destructive = 0, empty = 0;
    if (first < argc && strcmp(argv[first], "--migrations") == 0) {
        migrations = 1; ++first;
        while (first < argc && strncmp(argv[first], "--", 2) == 0) {
            if (strcmp(argv[first], "--allow-destructive") == 0) destructive = 1;
            else if (strcmp(argv[first], "--empty") == 0) empty = 1;
            else if (strcmp(argv[first], "--dialect") == 0 && first + 1 < argc) {
                if (strcmp(argv[++first], "sqlite") != 0) {
                    fprintf(stderr, "bb-codegen: migration dialect '%s' is unsupported; use sqlite or bb-migrate for manual migrations\n", argv[first]);
                    return 2;
                }
            } else {
                fprintf(stderr, "bb-codegen: unknown migration option '%s'\n", argv[first]);
                return 2;
            }
            ++first;
        }
    }
    if ((!empty && first == argc) || (empty && first != argc) || (check_only && destructive)) {
        print_usage(argv[0]); return 2;
    }
    if (empty) {
        const bb_codegen_project_t empty_project = {0};
        return bb_codegen_migrations_run(&empty_project, out_dir, check_only, destructive) != 0;
    }
    const char **manifest_paths = (const char **)&argv[first];
    bb_codegen_project_t *project = NULL;
    if (bb_codegen_project_load(manifest_paths, (size_t)(argc - first), &project) != 0)
        return 1;

    if (migrations) {
        int rc = bb_codegen_migrations_run(project, out_dir, check_only, destructive);
        bb_codegen_project_destroy(project);
        return rc != 0;
    }

    int failures = 0;

    for (size_t i = 0; i < project->count; ++i)
    {
        bb_codegen_ir_manifest_t *entry = &project->manifests[i];
        int rc;
        if (strcmp(entry->kind, "web.resource") == 0)
        {
            if (entry->dependency_count == 0 || entry->dependencies[0] >= project->count)
            {
                fprintf(stderr, "bb-codegen: %s: unresolved schema dependency\n", entry->path);
                failures++;
                continue;
            }
            bb_json_t *schema = project->manifests[entry->dependencies[0]].manifest;
            rc = check_only
                ? bb_codegen_web_resource_check_project(entry->manifest, schema, entry->path, out_dir)
                : bb_codegen_web_resource_generate_project(entry->manifest, schema, entry->path, out_dir);
        }
        else
        {
            rc = bb_codegen_run(entry->path, out_dir, check_only);
        }
        if (rc != 0) failures++;
    }

    bb_codegen_project_destroy(project);
    return failures > 0 ? 1 : 0;
}
