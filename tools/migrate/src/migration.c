#include "migration.h"

#include <blue-bird/utils/dir.h>
#include <blue-bird/utils/hash.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------
 * Filename parsing
 * --------------------------- */

static const char *basename_of(const char *path)
{
    const char *base = path;

    for (const char *p = path; *p; p++)
    {
        if (*p == '/' || *p == '\\')
            base = p + 1;
    }

    return base;
}

static int is_name_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '-';
}

int bb_migrate_parse_filename(const char *path, int64_t *version,
                              char *name, size_t name_cap,
                              bb_migrate_err_t *err)
{
    if (!path || !version || !name || name_cap == 0)
    {
        bb_migrate_err_set(err, "invalid arguments");
        return -1;
    }

    static const char ext[] = ".sql";
    const size_t ext_len = sizeof ext - 1;

    const char *base = basename_of(path);
    size_t len = strlen(base);

    if (len <= ext_len || strcmp(base + len - ext_len, ext) != 0)
    {
        bb_migrate_err_set(err,
            "'%s': migration files must be named <version>_<name>.sql", base);
        return -1;
    }

    size_t stem_len = len - ext_len;
    size_t i = 0;
    int64_t v = 0;

    while (i < stem_len && base[i] >= '0' && base[i] <= '9')
    {
        int digit = base[i] - '0';

        if (v > (INT64_MAX - digit) / 10)
        {
            bb_migrate_err_set(err, "'%s': version number is too large", base);
            return -1;
        }

        v = v * 10 + digit;
        i++;
    }

    if (i == 0 || i >= stem_len || base[i] != '_' || i + 1 >= stem_len)
    {
        bb_migrate_err_set(err,
            "'%s': migration files must be named <version>_<name>.sql", base);
        return -1;
    }

    i++; /* skip '_' */
    size_t name_len = stem_len - i;

    if (name_len >= name_cap)
    {
        bb_migrate_err_set(err, "'%s': migration name is too long (max %zu)",
                           base, name_cap - 1);
        return -1;
    }

    for (size_t k = 0; k < name_len; k++)
    {
        if (!is_name_char(base[i + k]))
        {
            bb_migrate_err_set(err,
                "'%s': migration name may only contain letters, digits, '_' and '-'",
                base);
            return -1;
        }
    }

    memcpy(name, base + i, name_len);
    name[name_len] = '\0';
    *version = v;
    return 0;
}

/* ---------------------------
 * Checksum
 * --------------------------- */

void bb_migrate_checksum(const char *data, size_t len,
                         char out[BB_MIGRATE_CHECKSUM_LEN + 1])
{
    static const char hex[] = "0123456789abcdef";

    bb_sha256_ctx ctx;
    bb_sha256_init(&ctx);

    /* Feed everything except the '\r' of each "\r\n" pair. */
    size_t start = 0;

    for (size_t i = 0; i + 1 < len; i++)
    {
        if (data[i] == '\r' && data[i + 1] == '\n')
        {
            if (i > start)
                bb_sha256_update(&ctx, data + start, i - start);

            start = i + 1;
        }
    }

    if (len > start)
        bb_sha256_update(&ctx, data + start, len - start);

    unsigned char digest[BB_SHA256_DIGEST_LENGTH];
    bb_sha256_final(&ctx, digest);

    for (size_t i = 0; i < BB_SHA256_DIGEST_LENGTH; i++)
    {
        out[i * 2]     = hex[digest[i] >> 4];
        out[i * 2 + 1] = hex[digest[i] & 0x0f];
    }

    out[BB_MIGRATE_CHECKSUM_LEN] = '\0';
}

/* ---------------------------
 * Collecting paths (--dir)
 * --------------------------- */

static char *dup_string(const char *s, size_t extra)
{
    size_t len = strlen(s);
    char *copy = malloc(len + extra + 1);

    if (copy)
        memcpy(copy, s, len + 1);

    return copy;
}

static int has_sql_suffix(const char *name)
{
    size_t len = strlen(name);

    return len > 4 && strcmp(name + len - 4, ".sql") == 0;
}

void bb_migrate_paths_free(char **paths, size_t count)
{
    if (!paths)
        return;

    for (size_t i = 0; i < count; i++)
        free(paths[i]);

    free(paths);
}

int bb_migrate_collect_paths(const char *dir,
                             const char *const *files, size_t file_count,
                             int allow_empty,
                             char ***out_paths, size_t *out_count,
                             bb_migrate_err_t *err)
{
    if (!out_paths || !out_count || (file_count > 0 && !files))
    {
        bb_migrate_err_set(err, "invalid arguments");
        return -1;
    }

    *out_paths = NULL;
    *out_count = 0;

    char **names = NULL;
    size_t name_count = 0;

    if (dir && bb_dir_list(dir, &names, &name_count) != 0)
    {
        bb_migrate_err_set(err, "cannot read directory '%s'", dir);
        return -1;
    }

    char **paths = calloc(name_count + file_count + 1, sizeof *paths);
    size_t count = 0;

    if (!paths)
    {
        bb_dir_list_free(names, name_count);
        bb_migrate_err_set(err, "out of memory");
        return -1;
    }

    if (dir)
    {
        size_t dir_len = strlen(dir);
        int has_sep = dir_len > 0 && (dir[dir_len - 1] == '/' || dir[dir_len - 1] == '\\');

        for (size_t i = 0; i < name_count; i++)
        {
            const char *name = names[i];

            if (!has_sql_suffix(name))
            {
                if (name[0] >= '0' && name[0] <= '9')
                {
                    bb_migrate_err_set(err,
                        "'%s' in '%s' looks like a migration but does not end in .sql",
                        name, dir);
                    goto fail;
                }

                continue;
            }

            size_t name_len = strlen(name);
            char *path = malloc(dir_len + 1 + name_len + 1);

            if (!path)
            {
                bb_migrate_err_set(err, "out of memory");
                goto fail;
            }

            memcpy(path, dir, dir_len);
            path[dir_len] = '\0';

            if (!has_sep)
                strcat(path, "/");

            strcat(path, name);
            paths[count++] = path;
        }

        if (count == 0 && file_count == 0 && !allow_empty)
        {
            bb_migrate_err_set(err, "no .sql migration files found in '%s'", dir);
            goto fail;
        }
    }

    for (size_t i = 0; i < file_count; i++)
    {
        paths[count] = dup_string(files[i], 0);

        if (!paths[count])
        {
            bb_migrate_err_set(err, "out of memory");
            goto fail;
        }

        count++;
    }

    bb_dir_list_free(names, name_count);
    *out_paths = paths;
    *out_count = count;
    return 0;

fail:
    bb_migrate_paths_free(paths, count);
    bb_dir_list_free(names, name_count);
    return -1;
}

/* ---------------------------
 * Loading
 * --------------------------- */

static int read_file(const char *path, char **out, size_t *out_len,
                     bb_migrate_err_t *err)
{
    FILE *f = fopen(path, "rb");

    if (!f)
    {
        bb_migrate_err_set(err, "cannot open '%s'", path);
        return -1;
    }

    size_t cap = 4096;
    size_t len = 0;
    char *buf = malloc(cap);

    if (!buf)
    {
        fclose(f);
        bb_migrate_err_set(err, "out of memory reading '%s'", path);
        return -1;
    }

    for (;;)
    {
        if (len + 1 >= cap)
        {
            char *grown = realloc(buf, cap * 2);

            if (!grown)
            {
                free(buf);
                fclose(f);
                bb_migrate_err_set(err, "out of memory reading '%s'", path);
                return -1;
            }

            buf = grown;
            cap *= 2;
        }

        size_t n = fread(buf + len, 1, cap - len - 1, f);

        if (n == 0)
            break;

        len += n;
    }

    int failed = ferror(f);
    fclose(f);

    if (failed)
    {
        free(buf);
        bb_migrate_err_set(err, "error reading '%s'", path);
        return -1;
    }

    buf[len] = '\0';
    *out = buf;
    *out_len = len;
    return 0;
}

static int compare_by_version(const void *a, const void *b)
{
    int64_t va = ((const bb_migration_t *)a)->version;
    int64_t vb = ((const bb_migration_t *)b)->version;

    return (va > vb) - (va < vb);
}

int bb_migrate_load_files(const char *const *paths, size_t count,
                          bb_migration_set_t *out, bb_migrate_err_t *err)
{
    if (!out)
    {
        bb_migrate_err_set(err, "invalid arguments");
        return -1;
    }

    out->items = NULL;
    out->count = 0;

    if (count == 0)
        return 0;

    if (!paths)
    {
        bb_migrate_err_set(err, "invalid arguments");
        return -1;
    }

    bb_migration_t *items = calloc(count, sizeof *items);

    if (!items)
    {
        bb_migrate_err_set(err, "out of memory");
        return -1;
    }

    for (size_t i = 0; i < count; i++)
    {
        bb_migration_t *m = &items[i];
        char *data = NULL;
        size_t len = 0;

        if (bb_migrate_parse_filename(paths[i], &m->version, m->name,
                                      sizeof m->name, err) != 0)
            goto fail;

        if (read_file(paths[i], &data, &len, err) != 0)
            goto fail;

        /* A NUL would silently truncate the SQL handed to the database. */
        if (memchr(data, '\0', len) != NULL)
        {
            free(data);
            bb_migrate_err_set(err, "'%s' contains a NUL byte", paths[i]);
            goto fail;
        }

        bb_migrate_checksum(data, len, m->checksum);
        m->sql = data;
    }

    qsort(items, count, sizeof *items, compare_by_version);

    for (size_t i = 1; i < count; i++)
    {
        if (items[i].version == items[i - 1].version)
        {
            bb_migrate_err_set(err, "duplicate migration version %lld ('%s' and '%s')",
                               (long long)items[i].version,
                               items[i - 1].name, items[i].name);
            goto fail;
        }
    }

    out->items = items;
    out->count = count;
    return 0;

fail:
    for (size_t i = 0; i < count; i++)
        free(items[i].sql);

    free(items);
    return -1;
}

void bb_migration_set_free(bb_migration_set_t *set)
{
    if (!set)
        return;

    for (size_t i = 0; i < set->count; i++)
        free(set->items[i].sql);

    free(set->items);
    set->items = NULL;
    set->count = 0;
}

/* ---------------------------
 * Naming new migrations
 * --------------------------- */

int64_t bb_migrate_next_version(const bb_migration_set_t *set)
{
    if (!set || set->count == 0)
        return 1;

    int64_t highest = set->items[set->count - 1].version;
    return highest == INT64_MAX ? -1 : highest + 1;
}

static int digit_count(int64_t v)
{
    int n = 1;

    while (v >= 10)
    {
        v /= 10;
        n++;
    }

    return n;
}

int bb_migrate_format_filename(const bb_migration_set_t *set, int64_t version,
                               const char *name, char *out, size_t cap,
                               bb_migrate_err_t *err)
{
    if (!name || !out || cap == 0 || version < 0)
    {
        bb_migrate_err_set(err, "invalid arguments");
        return -1;
    }

    /* Check the name's characters directly. Round-tripping through the
     * filename parser below is not enough on its own: that parser only
     * looks at the final path component, so "x/0005_y" would pass it. */
    if (name[0] == '\0')
    {
        bb_migrate_err_set(err, "migration name must not be empty");
        return -1;
    }

    for (const char *p = name; *p; p++)
    {
        if (!is_name_char(*p))
        {
            bb_migrate_err_set(err,
                "migration name '%s' may only contain letters, digits, '_' and '-'", name);
            return -1;
        }
    }

    int width = 4;

    if (set && set->count > 0)
    {
        int existing = digit_count(set->items[set->count - 1].version);

        if (existing > width)
            width = existing;
    }

    char file[BB_MIGRATE_NAME_MAX + 64];
    int n = snprintf(file, sizeof file, "%0*lld_%s.sql", width, (long long)version, name);

    if (n < 0 || (size_t)n >= sizeof file || (size_t)n >= cap)
    {
        bb_migrate_err_set(err, "migration name '%s' is too long", name);
        return -1;
    }

    /* Belt and braces: also run the result through the loader's own parser,
     * which additionally enforces the length limit. */
    int64_t parsed_version;
    char parsed_name[BB_MIGRATE_NAME_MAX];

    if (bb_migrate_parse_filename(file, &parsed_version, parsed_name, sizeof parsed_name, err) != 0)
        return -1;

    memcpy(out, file, (size_t)n + 1);
    return 0;
}
