#ifndef BB_JSON_H
#define BB_JSON_H

#ifdef __cplusplus
extern "C" {
#endif


#include <blue-bird/error/error.h>

#include <stdarg.h>
#include <stdbool.h>
#include <stdlib.h>

typedef enum {
    BB_JSON_NULL,
    BB_JSON_BOOL,
    BB_JSON_INT,
    BB_JSON_REAL,
    BB_JSON_TEXT,
    BB_JSON_ARRAY,
    BB_JSON_OBJECT,
    BB_JSON_NOT_INITIALIZED
} bb_json_type_t;

// Error Codes:
enum {
    BB_ERR_JSON_TYPE_MISMATCH = BB_ERR_UTILS + 100,
    BB_ERR_JSON_OVERFLOW,
};

typedef struct BBJsonNode bb_json_t;

bb_json_t *bb_json_create(bb_json_type_t type);
void bb_json_destroy(bb_json_t *json);
size_t bb_json_get_size(bb_json_t *json);
bb_json_type_t bb_json_get_type(bb_json_t *json);

// JSON Primitives
bb_error_t bb_json_set_value_bool(bb_json_t *json, bool value);
bb_error_t bb_json_set_value_integer(bb_json_t *json, int value);
bb_error_t bb_json_set_value_real(bb_json_t *json, float value);
bb_error_t bb_json_set_value_text(bb_json_t *json, const char *value);

bool bb_json_get_value_bool(bb_json_t *json);
int bb_json_get_value_integer(bb_json_t *json);
float bb_json_get_value_real(bb_json_t *json);
char *bb_json_get_value_text(bb_json_t *json);

// JSON Array
bb_error_t bb_json_array_push(bb_json_t *json_array, bb_json_t *element);
bb_json_t *bb_json_array_get_index(bb_json_t *json_array, unsigned int index);
bb_error_t bb_json_array_remove_at_index(bb_json_t *json_array, unsigned int index);

// JSON Object
bb_error_t bb_json_object_set_value(bb_json_t *json_object, const char *key, bb_json_t *value);
bb_json_t *bb_json_object_get_value(bb_json_t *json_object, const char *key);
bb_error_t bb_json_object_remove_key(bb_json_t *obj, const char *key);
bb_error_t bb_json_object_merge(bb_json_t *dst, bb_json_t *src);

// Serializer
bb_error_t bb_json_serialize(bb_json_t *json, char **buffer, int *size);
bb_error_t bb_json_serialize_indented(bb_json_t *json, char **buffer, int *size);

// Parser
bb_json_t *bb_json_parse(char *buffer);

// Compare
bool bb_json_equal(bb_json_t *json_a, bb_json_t *json_b);
bb_json_t *bb_json_clone(bb_json_t *json);

// File
bb_json_t *bb_json_load(const char *path);
/* Like bb_json_load, but rejects duplicate object keys at any depth.
 * Use for manifests/configuration where replacement can hide conflicts. */
bb_json_t *bb_json_load_unique(const char *path);
bb_error_t bb_json_dump(bb_json_t *json, const char *path);

static inline bb_json_t *bb_json_new_null(void)
{
    return bb_json_create(BB_JSON_NULL);
}

static inline bb_json_t *bb_json_new_bool(bool v)
{
    bb_json_t *n = bb_json_create(BB_JSON_BOOL);
    bb_json_set_value_bool(n, v);
    return n;
}

static inline bb_json_t *bb_json_new_int(int v)
{
    bb_json_t *n = bb_json_create(BB_JSON_INT);
    bb_json_set_value_integer(n, v);
    return n;
}

static inline bb_json_t *bb_json_new_real(float v)
{
    bb_json_t *n = bb_json_create(BB_JSON_REAL);
    bb_json_set_value_real(n, v);
    return n;
}

static inline bb_json_t *bb_json_new_text(const char *v)
{
    bb_json_t *n = bb_json_create(BB_JSON_TEXT);
    bb_json_set_value_text(n, v);
    return n;
}

static inline bb_json_t *bb_json_new_array(void)
{
    bb_json_t *n = bb_json_create(BB_JSON_ARRAY);
    return n;
}

static inline bb_json_t *bb_json_new_object(void)
{
    bb_json_t *n = bb_json_create(BB_JSON_OBJECT);
    return n;
}

// DSL
#define BB_JSON(v) (v)

#define NULLV()   bb_json_new_null()
#define BOOLV(v)   bb_json_new_bool(v)
#define INTV(v)    bb_json_new_int(v)
#define REALV(v)   bb_json_new_real(v)
#define TEXTV(v)   bb_json_new_text(v)


static inline bb_json_t *bb_json_varr(bb_json_t *first, ...)
{
    bb_json_t *arr = bb_json_create(BB_JSON_ARRAY);
    bb_json_t *item = first;
    va_list args;

    va_start(args, first);
    while (item != NULL)
    {
        bb_json_array_push(arr, item);
        item = va_arg(args, bb_json_t *);
    }
    va_end(args);

    return arr;
}

#define ARR(...) bb_json_varr(__VA_ARGS__, (bb_json_t *)NULL)


typedef struct {
    const char *key;
    bb_json_t *value;
} json_kv_t;

#define KEY(k, v) ((json_kv_t){ (k), (v) })

static inline bb_json_t *bb_json_vobj(json_kv_t first, ...)
{
    bb_json_t *obj = bb_json_create(BB_JSON_OBJECT);
    json_kv_t kv = first;
    va_list args;

    va_start(args, first);
    while (kv.key != NULL)
    {
        bb_json_object_set_value(obj, kv.key, kv.value);
        kv = va_arg(args, json_kv_t);
    }
    va_end(args);

    return obj;
}

#define OBJ(...) bb_json_vobj(__VA_ARGS__, KEY(NULL, NULL))


#ifdef __cplusplus
}
#endif

#endif //BB_JSON_H
