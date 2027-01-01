#include "blue-bird/utils/json.h"
#include "blue-bird/utils/platform.h"
#include "blue-bird/error/assert.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <float.h>
#include <math.h>
#include <errno.h>

#define BB_JSON_INITIAL_BUCKET_COUNT 8
#define BB_JSON_MAX_LOAD_NUM 3
#define BB_JSON_MAX_LOAD_DEN 4

typedef struct BBHashTableNode {
    char *key;
    struct BBJsonNode *value;
    struct BBHashTableNode *next;
    struct BBHashTableNode *order_prev, *order_next;
} _bb_hash_table_node_t;

struct BBJsonNode {
    bb_json_type_t type;
    size_t size;               // For text, array, and object types
    union {
        bool bool_val;
        int int_val;
        float real_val;
        char *text_val;
        struct {
            size_t alloc_size; // allocated size for dynamic array
            struct BBJsonNode **array;
        } dynamic_array;
        struct {
            size_t bucket_count;
            size_t item_count;
            _bb_hash_table_node_t **buckets;
            _bb_hash_table_node_t *order_head;
            _bb_hash_table_node_t *order_tail;
        } object;
    };
};

bb_json_t *bb_json_create(bb_json_type_t type)
{
    bb_json_t *json = malloc(sizeof(bb_json_t));
    if (!json)
    {
        return NULL;
    }
    json->type = type;
    json->size = 0;
    switch (type)
    {
        case BB_JSON_OBJECT:
        {
            json->object.bucket_count = BB_JSON_INITIAL_BUCKET_COUNT;
            json->object.item_count = 0;
            json->object.buckets = calloc(json->object.bucket_count, sizeof(*json->object.buckets));
            if (!json->object.buckets)
            {
                free(json);
                return NULL;
            }
            json->object.order_head = NULL;
            json->object.order_tail = NULL;
            break;
        }
        case BB_JSON_ARRAY:
        {
            json->dynamic_array.alloc_size = 0;
            json->dynamic_array.array = NULL;
            break;
        }
        case BB_JSON_TEXT:
        {
            json->text_val = NULL;
            break;
        }
        default:
            break;
    }
    return json;
}

void bb_json_destroy(bb_json_t *json)
{
    if (!json)
    {
        return;
    }
    switch (json->type)
    {
        case BB_JSON_TEXT:
        {
            if (json->text_val)
            {
                free(json->text_val);
                json->text_val = NULL;
            }
            break;
        }
        case BB_JSON_ARRAY:
        {
            for (size_t i = 0; i < json->size; i++)
            {
                if (json->dynamic_array.array[i])
                {
                    bb_json_destroy(json->dynamic_array.array[i]);
                }
            }
            if (json->dynamic_array.array)
                free(json->dynamic_array.array);
            json->dynamic_array.array = NULL;
            break;
        }
        case BB_JSON_OBJECT:
        {
            _bb_hash_table_node_t *node = json->object.order_head;
            while (node)
            {
                _bb_hash_table_node_t *next = node->order_next;
                free(node->key);
                bb_json_destroy(node->value);
                free(node);
                node = next;
            }
            free(json->object.buckets);
            json->object.buckets = NULL;
            json->object.bucket_count = 0;
            json->object.item_count = 0;
            json->object.order_head = NULL;
            json->object.order_tail = NULL;
            break;
        }
        default:
            break;
    }
    free(json);
}

size_t bb_json_get_size(bb_json_t *json)
{
    if (!json)
    {
        return 0;
    }
    return json->size;
}

bb_json_type_t bb_json_get_type(bb_json_t *json)
{
    if (!json)
    {
        return BB_JSON_NOT_INITIALIZED;
    }
    return json->type;
}

bb_error_t bb_json_set_value_bool(bb_json_t *json, bool value)
{
    if (!json)
    {
        return BB_ERROR(BB_ERR_NULL, "NULL JSON object");
    }
    if (json->type != BB_JSON_BOOL)
    {
        return BB_ERROR(BB_ERR_JSON_TYPE_MISMATCH, "Invalid JSON type");
    }
    json->bool_val = value;
    return BB_SUCCESS();
}

bb_error_t bb_json_set_value_integer(bb_json_t *json, int value)
{
    if (!json)
    {
        return BB_ERROR(BB_ERR_NULL, "NULL JSON object");
    }
    if (json->type != BB_JSON_INT)
    {
        return BB_ERROR(BB_ERR_JSON_TYPE_MISMATCH, "Invalid JSON type");
    }
    json->int_val = value;
    return BB_SUCCESS();
}

bb_error_t bb_json_set_value_real(bb_json_t *json, float value)
{
    if (!json)
    {
        return BB_ERROR(BB_ERR_NULL, "NULL JSON object");
    }
    if (json->type != BB_JSON_REAL)
    {
        return BB_ERROR(BB_ERR_JSON_TYPE_MISMATCH, "Invalid JSON type");
    }
    json->real_val = value;
    return BB_SUCCESS();
}

bb_error_t bb_json_set_value_text(bb_json_t *json, const char *value)
{
    if (!json)
    {
        return BB_ERROR(BB_ERR_NULL, "NULL JSON object");
    }
    if (json->type != BB_JSON_TEXT)
    {
        return BB_ERROR(BB_ERR_JSON_TYPE_MISMATCH, "Invalid JSON type");
    }
    if (!value)
    {
        free(json->text_val);
        json->text_val = NULL;
        json->size = 0;
        return BB_ERROR(BB_ERR_NULL, "NULL string");
    }
    // Copy before releasing the old text: value may point into it.
    size_t len = strlen(value);
    char *copy = (char *)malloc(len + 1);
    if (!copy)
    {
        return BB_ERROR(BB_ERR_ALLOC, "Allocation failed");
    }
    memcpy(copy, value, len);
    copy[len] = '\0';
    free(json->text_val);
    json->text_val = copy;
    json->size = len;
    return BB_SUCCESS();
}

bool bb_json_get_value_bool(bb_json_t *json)
{
    if (!json)
    {
        return false;
    }
    if (json->type != BB_JSON_BOOL)
    {
        return false;
    }
    return json->bool_val;
}

int bb_json_get_value_integer(bb_json_t *json)
{
    if (!json)
    {
        return 0;
    }
    if (json->type != BB_JSON_INT)
    {
        return 0;
    }
    return json->int_val;
}

float bb_json_get_value_real(bb_json_t *json)
{
    if (!json)
    {
        return 0.0;
    }
    if (json->type != BB_JSON_REAL)
    {
        return 0.0;
    }
    return json->real_val;
}

char *bb_json_get_value_text(bb_json_t *json)
{
    if (!json)
    {
        return NULL;
    }
    if (json->type != BB_JSON_TEXT)
    {
        return NULL;
    }
    return json->text_val;
}

bb_error_t bb_json_array_push(bb_json_t *json_array, bb_json_t *element)
{
    if (!json_array || !element)
    {
        return BB_ERROR(BB_ERR_NULL, "NULL JSON object");
    }
    if (json_array->type != BB_JSON_ARRAY)
    {
        return BB_ERROR(BB_ERR_JSON_TYPE_MISMATCH, "Invalid JSON type");
    }
    if (json_array->dynamic_array.alloc_size == 0)
    {
        // Only record the capacity once the allocation has succeeded, otherwise a
        // failure would leave alloc_size > 0 with no storage behind it.
        bb_json_t **new_arr = (bb_json_t **)malloc(sizeof(*json_array->dynamic_array.array));
        if (!new_arr)
        {
            return BB_ERROR(BB_ERR_ALLOC, "Allocation failed");
        }
        json_array->dynamic_array.array = new_arr;
        json_array->dynamic_array.alloc_size = 1;
    }
    else if (json_array->dynamic_array.alloc_size == json_array->size)
    {
        bb_json_t **new_arr = realloc(json_array->dynamic_array.array, json_array->dynamic_array.alloc_size * 2 * sizeof(*json_array->dynamic_array.array));
        if (!new_arr)
        {
            return BB_ERROR(BB_ERR_ALLOC, "Allocation failed");
        }
        json_array->dynamic_array.alloc_size *= 2;
        json_array->dynamic_array.array = new_arr;
    }
    json_array->dynamic_array.array[json_array->size] = element;
    json_array->size++;
    return BB_SUCCESS();
}

bb_json_t *bb_json_array_get_index(bb_json_t *json_array, unsigned int index)
{
    if (!json_array || json_array->type != BB_JSON_ARRAY || json_array->size <= index)
    {
        return NULL;
    }
    return json_array->dynamic_array.array[index];
}

bb_error_t bb_json_array_remove_at_index(bb_json_t *json_array, unsigned int index)
{
    if (!json_array)
    {
        return BB_ERROR(BB_ERR_NULL, "NULL JSON object");
    }
    if (json_array->type != BB_JSON_ARRAY)
    {
        return BB_ERROR(BB_ERR_JSON_TYPE_MISMATCH, "Invalid JSON type");
    }
    if (json_array->size <= index)
    {
        return BB_ERROR(BB_ERR_JSON_OVERFLOW, "Index larger than array size");
    }
    bb_json_destroy(json_array->dynamic_array.array[index]);
    for (unsigned int i = index; i < json_array->size; i++)
    {
        json_array->dynamic_array.array[i] = (i + 1 < json_array->dynamic_array.alloc_size ? json_array->dynamic_array.array[i + 1] : NULL);
    }
    json_array->size--;
    return BB_SUCCESS();
}

// JSON Object: Implemented as hash table

static size_t hash_function(const char *str, size_t bucket_count)
{
    // djb2 hash
    size_t hash = 5381;
    while (*str)
    {
        hash = ((hash << 5) + hash) + (unsigned char)(*str);
        str++;
    }
    return hash & (bucket_count - 1);
}

static int _json_object_resize(bb_json_t *json_object, size_t new_bucket_count)
{
    _bb_hash_table_node_t **new_buckets = calloc(new_bucket_count, sizeof(*new_buckets));
    if (!new_buckets)
    {
        return -1;
    }
    for (size_t i = 0; i < json_object->object.bucket_count; i++)
    {
        _bb_hash_table_node_t *node = json_object->object.buckets[i];
        while (node)
        {
            _bb_hash_table_node_t *next = node->next;
            size_t index = hash_function(node->key, new_bucket_count);
            node->next = new_buckets[index];
            new_buckets[index] = node;
            node = next;
        }
    }
    free(json_object->object.buckets);
    json_object->object.buckets = new_buckets;
    json_object->object.bucket_count = new_bucket_count;
    return 0;
}

bb_error_t bb_json_object_set_value(bb_json_t *json_object, const char *key, bb_json_t *value)
{
    if (!json_object || !value)
    {
        return BB_ERROR(BB_ERR_NULL, "NULL JSON");
    }
    if (!key)
    {
        return BB_ERROR(BB_ERR_NULL, "NULL key");
    }
    if (json_object->type != BB_JSON_OBJECT)
    {
        return BB_ERROR(BB_ERR_JSON_TYPE_MISMATCH, "Invalid JSON type");
    }

    // Resize if load factor > 0.75
    if (json_object->object.item_count * BB_JSON_MAX_LOAD_DEN >= json_object->object.bucket_count * BB_JSON_MAX_LOAD_NUM)
    {
        if (_json_object_resize(json_object, json_object->object.bucket_count * 2) != 0)
            return BB_ERROR(BB_ERR_ALLOC, "Failed to resize hash table.");
    }
    size_t index = hash_function(key, json_object->object.bucket_count);
    _bb_hash_table_node_t *node = json_object->object.buckets[index];

    while (node && strcmp(node->key, key) != 0)
    {
        node = node->next;
    }

    // Replace existing value
    if (node)
    {
        bb_json_destroy(node->value);
        node->value = value;
        return BB_SUCCESS();
    }
    // Create new node
    node = malloc(sizeof(*node));
    if (!node)
    {
        return BB_ERROR(BB_ERR_ALLOC, "Allocation failed");
    }

    node->key = bb_strdup(key);
    if (!node->key)
    {
        free(node);
        return BB_ERROR(BB_ERR_ALLOC, "Allocation failed");
    }
    node->value = value;

    // Insert into bucket chain
    node->next = json_object->object.buckets[index];
    json_object->object.buckets[index] = node;

    // Insert into ordered list
    node->order_prev = json_object->object.order_tail;
    node->order_next = NULL;
    if (json_object->object.order_tail)
    {
        json_object->object.order_tail->order_next = node;
    }
    else
    {
        json_object->object.order_head = node;
    }
    json_object->object.order_tail = node;
    json_object->object.item_count++;
    json_object->size++;
    return BB_SUCCESS();
}

bb_json_t *bb_json_object_get_value(bb_json_t *json_object, const char *key)
{
    if (!json_object || !key || json_object->type != BB_JSON_OBJECT)
    {
        return NULL;
    }
    size_t index = hash_function(key, json_object->object.bucket_count);
    _bb_hash_table_node_t *node = json_object->object.buckets[index];
    while (node && strcmp(node->key, key) != 0)
    {
        node = node->next;
    }
    return node ? node->value : NULL;
}

bb_error_t bb_json_object_remove_key(bb_json_t *obj, const char *key_to_remove)
{
    if (!obj)
    {
        return BB_ERROR(BB_ERR_NULL, "NULL JSON");
    }
    if (!key_to_remove)
    {
        return BB_ERROR(BB_ERR_NULL, "NULL key");
    }
    if (obj->type != BB_JSON_OBJECT)
    {
        return BB_ERROR(BB_ERR_JSON_TYPE_MISMATCH, "Invalid JSON type");
    }
    size_t index = hash_function(key_to_remove, obj->object.bucket_count);
    _bb_hash_table_node_t *node = obj->object.buckets[index];

    _bb_hash_table_node_t *prev = NULL;
    while (node && strcmp(node->key, key_to_remove) != 0)
    {
        prev = node;
        node = node->next;
    }
    if (!node)
    {
        return BB_ERROR(BB_ERR_NOT_FOUND, "Key not found");
    }

    // Remove from bucket chain
    if (prev)
    {
        prev->next = node->next;
    }
    else
    {
        obj->object.buckets[index] = node->next;
    }

    // Remove from ordered list
    if (node->order_prev)
    {
        node->order_prev->order_next = node->order_next;
    }
    else
    {
        obj->object.order_head = node->order_next;
    }

    if (node->order_next)
    {
        node->order_next->order_prev = node->order_prev;
    }
    else
    {
        obj->object.order_tail = node->order_prev;
    }

    free(node->key);
    bb_json_destroy(node->value);
    free(node);
    obj->object.item_count--;
    obj->size--;
    return BB_SUCCESS();
}

bb_error_t bb_json_object_merge(bb_json_t *dst, bb_json_t *src)
{
    if (!dst || !src)
    {
        return BB_ERROR(BB_ERR_NULL, "NULL JSON.");
    }

    if (dst->type != BB_JSON_OBJECT || src->type != BB_JSON_OBJECT)
    {
        return BB_ERROR(BB_ERR_JSON_TYPE_MISMATCH, "JSON object expected.");
    }

    for (_bb_hash_table_node_t *node = src->object.order_head; node; node = node->order_next)
    {
        bb_json_t *copy = bb_json_clone(node->value);

        if (!copy)
        {
            return BB_ERROR(BB_ERR_ALLOC, "Allocation failed.");
        }

        bb_error_t err = bb_json_object_set_value(dst, node->key, copy);

        if (BB_FAILED(err))
        {
            bb_json_destroy(copy);
            return err;
        }
    }

    return BB_SUCCESS();
}

// Serializer
static int serialize_json_to_allocated_buffer(bb_json_t *json, char *buffer, size_t buffer_size);

static int serialize_null_json(bb_json_t *json, char *buffer)
{
    BB_ASSERT_MSG(json->type == BB_JSON_NULL, "Invalid JSON type.");
    if (buffer)
        memcpy(buffer, "null\0", 5 * sizeof(char));
    return 4;
}

static int serialize_bool_json(bb_json_t *json, char *buffer)
{
    BB_ASSERT_MSG(json->type == BB_JSON_BOOL, "Invalid JSON type.");
    int size = json->bool_val ? 4 : 5;
    if (buffer)
        memcpy(buffer, json->bool_val ? "true\0" : "false\0", (size + 1) * sizeof(char));
    return size;
}

// Writes `n` bytes of `s` as the body of a JSON string (no surrounding quotes).
// When `out` is NULL nothing is written; the required length is returned either way.
static size_t json_escape_string(const char *s, size_t n, char *out)
{
    static const char hex[] = "0123456789abcdef";
    size_t len = 0;
    for (size_t i = 0; i < n; i++)
    {
        unsigned char c = (unsigned char)s[i];
        char short_esc = 0;
        switch (c)
        {
            case '\\': short_esc = '\\'; break;
            case '\"': short_esc = '\"'; break;
            case '\n': short_esc = 'n'; break;
            case '\t': short_esc = 't'; break;
            case '\r': short_esc = 'r'; break;
            case '\b': short_esc = 'b'; break;
            case '\f': short_esc = 'f'; break;
            default: break;
        }
        if (short_esc)
        {
            if (out)
            {
                out[len] = '\\';
                out[len + 1] = short_esc;
            }
            len += 2;
        }
        else if (c < 0x20)
        {
            // other control characters -> \u00XX
            if (out)
            {
                memcpy(out + len, "\\u00", 4);
                out[len + 4] = hex[c >> 4];
                out[len + 5] = hex[c & 0x0f];
            }
            len += 6;
        }
        else
        {
            // Everything else (including UTF-8 multi-byte sequences) is copied verbatim.
            if (out)
                out[len] = (char)c;
            len++;
        }
    }
    return len;
}

static int serialize_int_json(bb_json_t *json, char *buffer, size_t buffer_size)
{
    BB_ASSERT_MSG(json->type == BB_JSON_INT, "Invalid JSON type.");
    if (buffer)
        return snprintf(buffer, buffer_size, "%d", json->int_val);
    return snprintf(NULL, 0, "%d", json->int_val);
}

// Formats a float as the shortest valid JSON number that parses back to the same
// float and still reads as a real (always contains '.' or an exponent).
// NaN and infinities have no JSON representation and are written as null.
static int format_real(float v, char *out, size_t out_size)
{
    if (v != v || v > FLT_MAX || v < -FLT_MAX)
        return snprintf(out, out_size, "null");
    if (v == 0.0f)
        return snprintf(out, out_size, signbit(v) ? "-0.0" : "0.0");

    char tmp[48];
    int digits;
    for (digits = 1; digits < 9; digits++)
    {
        snprintf(tmp, sizeof(tmp), "%.*e", digits - 1, (double)v);
        if (strtof(tmp, NULL) == v)
            break;
    }
    snprintf(tmp, sizeof(tmp), "%.*e", digits - 1, (double)v);

    int exponent = atoi(strchr(tmp, 'e') + 1);
    if (exponent >= -5 && exponent < 9)
    {
        int decimals = digits - 1 - exponent;
        if (decimals < 0)
            decimals = 0;
        int n = snprintf(out, out_size, "%.*f", decimals, (double)v);
        if (decimals == 0 && n >= 0 && (size_t)n + 2 < out_size)
            n += snprintf(out + n, out_size - (size_t)n, ".0");
        return n;
    }
    return snprintf(out, out_size, "%s", tmp);
}

static int serialize_real_json(bb_json_t *json, char *buffer, size_t buffer_size)
{
    BB_ASSERT_MSG(json->type == BB_JSON_REAL, "Invalid JSON type.");
    char s[64];
    int n = format_real(json->real_val, s, sizeof(s));
    if (buffer && buffer_size > (size_t)n)
        memcpy(buffer, s, (size_t)n + 1);
    else if (buffer && buffer_size > 0)
        buffer[0] = '\0';
    return n;
}

static int serialize_text_json(bb_json_t *json, char *buffer, size_t buffer_size)
{
    BB_ASSERT_MSG(json->type == BB_JSON_TEXT, "Invalid JSON type.");
    const char *text = json->text_val ? json->text_val : "";
    size_t escaped_len = json_escape_string(text, json->size, NULL);
    size_t total = escaped_len + 2;
    if (buffer && buffer_size > total)
    {
        buffer[0] = '\"';
        json_escape_string(text, json->size, buffer + 1);
        buffer[total - 1] = '\"';
        buffer[total] = '\0';
    }
    else if (buffer && buffer_size > 0)
    {
        buffer[0] = '\0';
    }
    return (int)total;
}

static int serialize_json_with_indent(bb_json_t *json, char *buffer, int indent, size_t buffer_size);

static int serialize_array_json(bb_json_t *json, char *buffer, int indent, bool has_indent, size_t buffer_size)
{
    BB_ASSERT_MSG(json->type == BB_JSON_ARRAY, "Invalid JSON type.");
    int len = 0;
    len += buffer ? snprintf(buffer, buffer_size, "[") : 1;
    if (has_indent)
        len += buffer ? snprintf(buffer + len, buffer_size > (size_t)len ? buffer_size - (size_t)len : 0, "\n") : 1;
    for (unsigned int i = 0; i < json->size; i++)
    {
        for (int j = 0; has_indent && j < indent + 1; j++)
            len += buffer ? snprintf(buffer + len, buffer_size > (size_t)len ? buffer_size - (size_t)len : 0, "\t") : 1;
        char *child_buffer = buffer ? buffer + len : NULL;
        size_t child_buffer_size = buffer_size > (size_t)len ? buffer_size - (size_t)len : 0;
        int serialize_child = has_indent ? serialize_json_with_indent(json->dynamic_array.array[i], child_buffer, indent + 1, child_buffer_size) : serialize_json_to_allocated_buffer(json->dynamic_array.array[i], child_buffer, child_buffer_size);
        if (serialize_child < 0) return -1;
        len += serialize_child;
        len += buffer ? snprintf(buffer + len, buffer_size > (size_t)len ? buffer_size - (size_t)len : 0, (i + 1) < json->size ? ", " : "") : ((i + 1) < json->size ? 2 : 0);
        if (has_indent)
            len += buffer ? snprintf(buffer + len, buffer_size > (size_t)len ? buffer_size - (size_t)len : 0, "\n") : 1;
    }
    for (int j = 0; has_indent && j < indent; j++)
        len += buffer ? snprintf(buffer + len, buffer_size > (size_t)len ? buffer_size - (size_t)len : 0, "\t") : 1;
    len += buffer ? snprintf(buffer + len, buffer_size > (size_t)len ? buffer_size - (size_t)len : 0, "]") : 1;
    return len;
}

static int serialize_object_json(bb_json_t *json, char *buffer, int indent, bool has_indent, size_t buffer_size)
{
    BB_ASSERT_MSG(json->type == BB_JSON_OBJECT, "Invalid JSON type.");
    size_t len = 0;
    len += buffer ? (size_t)snprintf(buffer, buffer_size, "{") : 1;
    bool first = true;
    _bb_hash_table_node_t *node = json->object.order_head;
    while (node != NULL)
    {
        if (!first)
        {
            len += buffer ? (size_t)snprintf(buffer + len, buffer_size > len ? buffer_size - len : 0, ", ") : 2;
        }
        if (has_indent) len += buffer ? (size_t)snprintf(buffer + len, buffer_size > len ? buffer_size - len : 0, "\n") : 1;
        first = false;
        for (int j = 0; has_indent && j < indent + 1; j++)
            len += buffer ? (size_t)snprintf(buffer + len, buffer_size > len ? buffer_size - len : 0, "\t") : 1;
        size_t key_len = strlen(node->key);
        size_t escaped_key_len = json_escape_string(node->key, key_len, NULL);
        if (buffer && buffer_size > len + escaped_key_len + 4)
        {
            char *p = buffer + len;
            *p++ = '\"';
            json_escape_string(node->key, key_len, p);
            p += escaped_key_len;
            memcpy(p, "\": ", 4); // '"', ':', ' ' and the terminating NUL
        }
        len += escaped_key_len + 4;
        char *child_buffer = buffer ? buffer + len : NULL;
        size_t child_buffer_size = buffer_size > len ? buffer_size - len : 0;
        int serialize_child = has_indent ? serialize_json_with_indent(node->value, child_buffer, indent + 1, child_buffer_size) : serialize_json_to_allocated_buffer(node->value, child_buffer, child_buffer_size);
        if (serialize_child < 0) return -1;
        len += serialize_child;
        node = node->order_next;
    }
    if (has_indent) len += buffer ? (size_t)snprintf(buffer + len, buffer_size > len ? buffer_size - len : 0, "\n") : 1;
    for (int j = 0; has_indent && j < indent; j++)
        len += buffer ? (size_t)snprintf(buffer + len, buffer_size > len ? buffer_size - len : 0, "\t") : 1;
    len += buffer ? (size_t)snprintf(buffer + len, buffer_size > len ? buffer_size - len : 0, "}") : 1;
    return (int)len;
}

static int serialize_json_to_allocated_buffer(bb_json_t *json, char *buffer, size_t buffer_size)
{
    if (!json) return -1;
    switch (json->type)
    {
        case BB_JSON_NULL:
            return serialize_null_json(json, buffer);
        case BB_JSON_BOOL:
            return serialize_bool_json(json, buffer);
        case BB_JSON_INT:
            return serialize_int_json(json, buffer, buffer_size);
        case BB_JSON_REAL:
            return serialize_real_json(json, buffer, buffer_size);
        case BB_JSON_TEXT:
            return serialize_text_json(json, buffer, buffer_size);
        case BB_JSON_ARRAY:
            return serialize_array_json(json, buffer, 0, false, buffer_size);
        case BB_JSON_OBJECT:
            return serialize_object_json(json, buffer, 0, false, buffer_size);
        default:
            return -1;
    }
}

static int serialize_json_with_indent(bb_json_t *json, char *buffer, int indent, size_t buffer_size)
{
    if (!json) return -1;
    if (json->type == BB_JSON_OBJECT)
    {
        return serialize_object_json(json, buffer, indent, true, buffer_size);
    }
    if (json->type == BB_JSON_ARRAY)
    {
        bool indented = false;
        for (unsigned int i = 0; i < json->size; i++)
        {
            bb_json_t* child = bb_json_array_get_index(json, i);
            indented = indented || (child->type == BB_JSON_ARRAY || child->type == BB_JSON_OBJECT);
        }
        if (indented)
            return serialize_array_json(json, buffer, indent, true, buffer_size);
    }
    return serialize_json_to_allocated_buffer(json, buffer, buffer_size);
}

bb_error_t bb_json_serialize(bb_json_t *json, char **buffer, int *size)
{
    if (!size)
    {
        return BB_ERROR(BB_ERR_NULL, "Null size reference.");
    }
    *size = serialize_json_to_allocated_buffer(json, NULL, 0);
    if (!buffer)
    {
        return BB_ERROR(BB_ERR_NULL, "Null buffer reference.");
    }
    if (*size < 0)
    {
        *buffer = NULL;
        return BB_ERROR(BB_ERR_NULL, "Nothing to serialize.");
    }
    *buffer = (char*)malloc((*size + 1) * sizeof(char));
    if (!*buffer)
    {
        return BB_ERROR(BB_ERR_ALLOC, "Buffer allocation failed.");
    }
    serialize_json_to_allocated_buffer(json, *buffer, (size_t)(*size + 1));
    return BB_SUCCESS();
}

bb_error_t bb_json_serialize_indented(bb_json_t *json, char **buffer, int *size)
{
    if (!size)
    {
        return BB_ERROR(BB_ERR_NULL, "Null size reference.");
    }
    *size = serialize_json_with_indent(json, NULL, 0, 0);
    if (!buffer)
    {
        return BB_ERROR(BB_ERR_NULL, "Null buffer reference.");
    }
    if (*size < 0)
    {
        return BB_ERROR(BB_ERR_NULL, "Nothing to serialize.");
    }
    char *new_buf = (char*)malloc((*size + 1) * sizeof(char));
    if (!new_buf)
    {
        return BB_ERROR(BB_ERR_ALLOC, "Buffer allocation failed.");
    }
    if (*buffer)
    {
        free(*buffer);
    }
    *buffer = new_buf;
    serialize_json_with_indent(json, *buffer, 0, (size_t)(*size + 1));
    return BB_SUCCESS();
}

// Maximum container nesting accepted by the parser (guards against stack exhaustion).
#define BB_JSON_MAX_DEPTH 512

static bool is_digit(char c)
{
    return c >= '0' && c <= '9';
}

static int parse_json_str_null(bb_json_t **json, char *buffer)
{
    if (strncmp(buffer, "null", 4) != 0)
    {
        return -1;
    }
    *json = bb_json_create(BB_JSON_NULL);
    if (!(*json))
    {
        return -1;
    }
    return 4;
}

static int parse_json_str_true(bb_json_t **json, char *buffer)
{
    if (strncmp(buffer, "true", 4) != 0)
    {
        return -1;
    }
    *json = bb_json_create(BB_JSON_BOOL);
    if (!(*json))
    {
        return -1;
    }
    (*json)->bool_val = true;
    return 4;
}

static int parse_json_str_false(bb_json_t **json, char *buffer)
{
    if (strncmp(buffer, "false", 5) != 0)
    {
        return -1;
    }
    *json = bb_json_create(BB_JSON_BOOL);
    if (!(*json))
    {
        return -1;
    }
    (*json)->bool_val = false;
    return 5;
}

// number = [ "-" ] int [ frac ] [ exp ]
static int parse_json_str_number(bb_json_t **json, char *buffer)
{
    *json = NULL;
    int index = 0;

    if (buffer[index] == '-')
        index++;

    if (buffer[index] == '0')
    {
        index++;
        if (is_digit(buffer[index]))
            return -1;
    }
    else if (buffer[index] >= '1' && buffer[index] <= '9')
    {
        while (is_digit(buffer[index]))
            index++;
    }
    else
        return -1;

    bool is_real = false;

    if (buffer[index] == '.')
    {
        is_real = true;
        index++;

        if (!is_digit(buffer[index]))
            return -1;

        while (is_digit(buffer[index]))
            index++;
    }

    if (buffer[index] == 'e' || buffer[index] == 'E')
    {
        is_real = true;
        index++;

        if (buffer[index] == '+' || buffer[index] == '-')
            index++;

        if (!is_digit(buffer[index]))
            return -1;

        while (is_digit(buffer[index]))
            index++;
    }

    // Copy the token so strtol/strtof can never read past it (e.g. hex floats, "inf").
    char stack_buff[128];
    char *num_buff = stack_buff;
    if (index >= (int)sizeof(stack_buff))
    {
        num_buff = malloc((size_t)index + 1);
        if (!num_buff)
            return -1;
    }
    memcpy(num_buff, buffer, (size_t)index);
    num_buff[index] = '\0';

    int ret = -1;
    bb_json_t *result = bb_json_create(is_real ? BB_JSON_REAL : BB_JSON_INT);
    if (!result)
        goto done;

    errno = 0;
    char *end;

    if (is_real)
    {
        float value = strtof(num_buff, &end);
        // Overflow (+-inf) is not representable; underflow to 0/denormal is fine.
        if (*end != '\0' || value > FLT_MAX || value < -FLT_MAX)
        {
            bb_json_destroy(result);
            goto done;
        }
        result->real_val = value;
    }
    else
    {
        long value = strtol(num_buff, &end, 10);
        if (errno == ERANGE || *end != '\0' ||
            value < INT_MIN || value > INT_MAX)
        {
            bb_json_destroy(result);
            goto done;
        }
        result->int_val = (int)value;
    }

    *json = result;
    ret = index;
done:
    if (num_buff != stack_buff)
        free(num_buff);
    return ret;
}

static int hex_char_to_int(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

// Reads exactly four hex digits (stops at the first non-hex char, including '\0').
static bool parse_hex4(const char *p, unsigned int *out)
{
    unsigned int value = 0;
    for (int k = 0; k < 4; k++)
    {
        int digit = hex_char_to_int(p[k]);
        if (digit < 0)
            return false;
        value = (value << 4) | (unsigned int)digit;
    }
    *out = value;
    return true;
}

static int utf8_encode(unsigned int cp, char *out)
{
    if (cp < 0x80)
    {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800)
    {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000)
    {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

// Parses a JSON string literal starting at buffer[0] == '"'. On success *out holds a
// malloc'd NUL-terminated UTF-8 string, *out_len its length, and the number of input
// characters consumed (including both quotes) is returned. Returns -1 on any error.
static int parse_json_string_raw(const char *buffer, char **out, size_t *out_len)
{
    // Pass 1: find the closing quote (an escaped char never terminates the string).
    size_t i = 1;
    while (buffer[i] != '\0' && buffer[i] != '\"')
    {
        if (buffer[i] == '\\')
        {
            i++;
            if (buffer[i] == '\0')
                return -1;
        }
        i++;
    }
    if (buffer[i] != '\"')
        return -1;

    // Decoded output is never longer than the raw text (\uXXXX -> <= 3 bytes,
    // surrogate pair -> 4 bytes).
    char *dst = malloc(i);
    if (!dst)
        return -1;

    size_t j = 0;
    size_t k = 1;
    while (k < i)
    {
        unsigned char c = (unsigned char)buffer[k];
        if (c < 0x20)
            goto failure; // raw control characters must be escaped
        if (c != '\\')
        {
            dst[j++] = (char)c;
            k++;
            continue;
        }

        k++; // skip backslash
        switch (buffer[k])
        {
            case '\"': dst[j++] = '\"'; k++; break;
            case '\\': dst[j++] = '\\'; k++; break;
            case '/':  dst[j++] = '/';  k++; break;
            case 'b':  dst[j++] = '\b'; k++; break;
            case 'f':  dst[j++] = '\f'; k++; break;
            case 'n':  dst[j++] = '\n'; k++; break;
            case 'r':  dst[j++] = '\r'; k++; break;
            case 't':  dst[j++] = '\t'; k++; break;
            case 'u':
            {
                unsigned int cp;
                if (!parse_hex4(buffer + k + 1, &cp))
                    goto failure;
                k += 5;
                if (cp >= 0xD800 && cp <= 0xDBFF)
                {
                    // High surrogate: must be followed by \uDC00..\uDFFF.
                    unsigned int low;
                    if (buffer[k] != '\\' || buffer[k + 1] != 'u' ||
                        !parse_hex4(buffer + k + 2, &low) ||
                        low < 0xDC00 || low > 0xDFFF)
                        goto failure;
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                    k += 6;
                }
                else if (cp >= 0xDC00 && cp <= 0xDFFF)
                {
                    goto failure; // lone low surrogate
                }
                if (cp == 0)
                    goto failure; // strings are NUL-terminated; U+0000 is unrepresentable
                j += (size_t)utf8_encode(cp, dst + j);
                break;
            }
            default:
                goto failure; // invalid escape
        }
    }

    dst[j] = '\0';
    *out = dst;
    *out_len = j;
    return (int)(i + 1);
failure:
    free(dst);
    return -1;
}

static int parse_json_str_text(bb_json_t **json, char *buffer)
{
    BB_ASSERT_MSG(buffer[0] == '\"', "Invalid str quotation.");
    char *text = NULL;
    size_t text_len = 0;
    int consumed = parse_json_string_raw(buffer, &text, &text_len);
    if (consumed < 0)
    {
        return -1;
    }
    (*json) = bb_json_create(BB_JSON_TEXT);
    if (!(*json))
    {
        free(text);
        return -1;
    }
    (*json)->text_val = text;
    (*json)->size = text_len;
    return consumed;
}

static bool white_space(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

static int parse_json_str_partial(bb_json_t **json, char *buffer, int depth, bool unique_keys);

static int parse_json_str_array(bb_json_t **json, char *buffer, int depth, bool unique_keys)
{
    BB_ASSERT_MSG(buffer[0] == '[', "Invalid array start.");
    if (depth >= BB_JSON_MAX_DEPTH)
        return -1;
    (*json) = bb_json_create(BB_JSON_ARRAY);
    if (!(*json))
    {
        return -1;
    }
    int index = 1;
    while (white_space(buffer[index])) index++;

    // Empty array
    if (buffer[index] == ']')
        return index + 1;

    while (buffer[index] != '\0')
    {
        bb_json_t *child = NULL;
        int res = parse_json_str_partial(&child, buffer + index, depth + 1, unique_keys);
        if (res < 0)
        {
            goto failure;
        }
        if (BB_FAILED(bb_json_array_push(*json, child)))
        {
            bb_json_destroy(child);
            goto failure;
        }
        index += res;
        while (white_space(buffer[index])) index++;

        if (buffer[index] == ']')
            return index + 1;
        if (buffer[index] != ',')
            goto failure;

        // Consume ','. A value MUST follow, so "[1,]" fails: ']' is not a valid value.
        index++;
        while (white_space(buffer[index])) index++;
    }
failure:
    bb_json_destroy(*json);
    *json = NULL;
    return -1;
}

static int parse_and_add_json_object_pair(bb_json_t *object, char *buffer, int depth, bool unique_keys)
{
    BB_ASSERT_MSG(object->type == BB_JSON_OBJECT, "Invalid JSON type.");
    if (buffer[0] != '\"')
    {
        return -1;
    }
    char *key = NULL;
    size_t key_len = 0;
    int index = parse_json_string_raw(buffer, &key, &key_len);
    if (index < 0)
        return -1;
    while (white_space(buffer[index])) index++;
    if (buffer[index] != ':')
    {
        free(key);
        return -1;
    }
    index++;
    while (white_space(buffer[index])) index++;
    bb_json_t *value = NULL;
    int res = parse_json_str_partial(&value, buffer + index, depth + 1, unique_keys);
    if (res < 0)
    {
        free(key);
        return -1;
    }

    if (unique_keys && bb_json_object_get_value(object, key))
    {
        free(key);
        bb_json_destroy(value);
        return -1;
    }

    bb_error_t err = bb_json_object_set_value(object, key, value);
    free(key);
    if (BB_FAILED(err))
    {
        bb_json_destroy(value);
        return -1;
    }
    return res + index;
}

static int parse_json_str_object(bb_json_t **json, char *buffer, int depth, bool unique_keys)
{
    BB_ASSERT_MSG(buffer[0] == '{', "Invalid object start.");
    if (depth >= BB_JSON_MAX_DEPTH)
        return -1;
    (*json) = bb_json_create(BB_JSON_OBJECT);
    if (!(*json))
    {
        return -1;
    }
    int index = 1;
    while (white_space(buffer[index])) index++;

    // Empty object
    if (buffer[index] == '}')
        return index + 1;

    while (buffer[index] != '\0')
    {
        // A key/value pair is required here, so "{"a":1,}" fails: '}' is not a valid key.
        int res = parse_and_add_json_object_pair(*json, buffer + index, depth, unique_keys);
        if (res < 0) goto failure;
        index += res;
        while (white_space(buffer[index])) index++;

        if (buffer[index] == '}')
            return index + 1;
        if (buffer[index] != ',')
            goto failure;

        index++; // consume ','; another pair MUST follow
        while (white_space(buffer[index])) index++;
    }
failure:
    bb_json_destroy(*json);
    *json = NULL;
    return -1;
}

static int parse_json_str_partial(bb_json_t **json, char *buffer, int depth, bool unique_keys)
{
    int index = 0;
    while (white_space(buffer[index])) index++;
    int res;
    switch (buffer[index])
    {
        case '{':
            res = parse_json_str_object(json, buffer + index, depth, unique_keys);
            break;
        case '[':
            res = parse_json_str_array(json, buffer + index, depth, unique_keys);
            break;
        case 'n':
            res = parse_json_str_null(json, buffer + index);
            break;
        case 't':
            res = parse_json_str_true(json, buffer + index);
            break;
        case 'f':
            res = parse_json_str_false(json, buffer + index);
            break;
        case '\"':
            res = parse_json_str_text(json, buffer + index);
            break;
        default:
            if (is_digit(buffer[index]) || (buffer[index] == '-' && is_digit(buffer[index + 1])))
            {
                res = parse_json_str_number(json, buffer + index);
                break;
            }
            return -1;
    }
    return res < 0 ? -1 : res + index;
}

static bb_json_t *parse_document(char *buffer, bool unique_keys)
{
    if (!buffer)
    {
        return NULL;
    }
    bb_json_t *json = NULL;
    int res = parse_json_str_partial(&json, buffer, 0, unique_keys);
    if (res < 1)
    {
        return NULL;
    }
    while (white_space(buffer[res]))
    {
        res++;
    }
    if (buffer[res] != '\0')
    {
        bb_json_destroy(json);
        json = NULL;
    }
    return json;
}

bb_json_t *bb_json_parse(char *buffer)
{
    return parse_document(buffer, false);
}

bool bb_json_equal(bb_json_t *json_a, bb_json_t *json_b)
{
    if (!json_a || !json_b)
    {
        return false;
    }
    if (json_a->type != json_b->type)
    {
        return false;
    }
    switch (json_a->type)
    {
        case BB_JSON_NULL:
            return true;
        case BB_JSON_BOOL:
            return json_a->bool_val == json_b->bool_val;
        case BB_JSON_INT:
            return json_a->int_val == json_b->int_val;
        case BB_JSON_REAL:
            return json_a->real_val == json_b->real_val;
        case BB_JSON_TEXT:
            return strcmp(json_a->text_val, json_b->text_val) == 0;
        case BB_JSON_ARRAY:
            if (json_a->size != json_b->size)
            {
                return false;
            }
            for (unsigned int i = 0; i < json_a->size; i++)
            {
                if (!bb_json_equal(json_a->dynamic_array.array[i], json_b->dynamic_array.array[i]))
                {
                    return false;
                }
            }
            return true;
        case BB_JSON_OBJECT:
            if (json_a->size != json_b->size)
            {
                return false;
            }
            for (_bb_hash_table_node_t *node = json_a->object.order_head; node != NULL; node = node->order_next)
            {
                bb_json_t *value_in_b = bb_json_object_get_value(json_b, node->key);
                if (!bb_json_equal(node->value, value_in_b))
                {
                    return false;
                }
            }
            return true;
        default:
            return false;
    }
}

bb_json_t *bb_json_clone(bb_json_t *json)
{
    if (!json)
    {
        return NULL;
    }

    bb_json_t *copy = bb_json_create(json->type);
    if (!copy)
    {
        return NULL;
    }

    switch (json->type)
    {
        case BB_JSON_NULL:
            break;

        case BB_JSON_BOOL:
            copy->bool_val = json->bool_val;
            break;

        case BB_JSON_INT:
            copy->int_val = json->int_val;
            break;

        case BB_JSON_REAL:
            copy->real_val = json->real_val;
            break;

        case BB_JSON_TEXT:
        {
            if (BB_FAILED(bb_json_set_value_text(copy, json->text_val)))
            {
                bb_json_destroy(copy);
                return NULL;
            }
            break;
        }

        case BB_JSON_ARRAY:
        {
            for (size_t i = 0; i < json->size; i++)
            {
                bb_json_t *child = bb_json_clone(json->dynamic_array.array[i]);
                if (!child)
                {
                    bb_json_destroy(copy);
                    return NULL;
                }

                if (BB_FAILED(bb_json_array_push(copy, child)))
                {
                    bb_json_destroy(child);
                    bb_json_destroy(copy);
                    return NULL;
                }
            }
            break;
        }

        case BB_JSON_OBJECT:
        {
            for (_bb_hash_table_node_t *node = json->object.order_head; node; node = node->order_next)
            {
                bb_json_t *child = bb_json_clone(node->value);
                if (!child)
                {
                    bb_json_destroy(copy);
                    return NULL;
                }

                if (BB_FAILED(bb_json_object_set_value(copy, node->key, child)))
                {
                    bb_json_destroy(child);
                    bb_json_destroy(copy);
                    return NULL;
                }
            }
            break;
        }

        default:
            bb_json_destroy(copy);
            return NULL;
    }

    return copy;
}

static bb_json_t *load_document(const char *path, bool unique_keys)
{
    if (!path) return NULL;

    FILE *f = fopen(path, "rb");

    if (!f) return NULL;

    if (fseek(f, 0, SEEK_END) != 0)
    {
        fclose(f);
        return NULL;
    }
    long size = ftell(f);
    // A directory or other non-regular file can report an absurd size; documents are
    // limited to INT_MAX bytes anyway (sizes are ints elsewhere in this API).
    if (size < 0 || size > INT_MAX || fseek(f, 0, SEEK_SET) != 0)
    {
        fclose(f);
        return NULL;
    }

    char *buffer = (char*)malloc((size_t)size + 1);
    if (!buffer)
    {
        fclose(f);
        return NULL;
    }

    size_t read = fread(buffer, 1, (size_t)size, f);
    fclose(f);
    buffer[read] = '\0';

    // A short read or an embedded NUL would silently truncate the document.
    if (read != (size_t)size || memchr(buffer, '\0', read) != NULL ||
        strlen(buffer) != read)
    {
        free(buffer);
        return NULL;
    }

    // Tolerate a UTF-8 byte order mark (RFC 8259 allows parsers to skip it).
    char *start = buffer;
    if (read >= 3 && memcmp(buffer, "\xEF\xBB\xBF", 3) == 0)
        start += 3;

    bb_json_t *json = parse_document(start, unique_keys);
    free(buffer);
    return json;
}

bb_json_t *bb_json_load(const char *path)
{
    return load_document(path, false);
}

bb_json_t *bb_json_load_unique(const char *path)
{
    return load_document(path, true);
}

bb_error_t bb_json_dump(bb_json_t *json, const char *path)
{
    if (!path)
    {
        return BB_ERROR(BB_ERR_NULL, "NULL path");
    }

    // Serialize before touching the file, so a document that can't be serialized
    // never truncates or replaces what is already on disk.
    int size = 0;
    char *buffer = NULL;
    if (BB_FAILED(bb_json_serialize_indented(json, &buffer, &size)))
    {
        free(buffer);
        return BB_ERROR(BB_ERR_INTERNAL, "Failed to serialize.");
    }

    FILE *f = fopen(path, "wb");
    if (!f)
    {
        free(buffer);
        return BB_ERROR(BB_ERR_IO, "File can't be opened.");
    }

    bool ok = size <= 0 || fwrite(buffer, 1, (size_t)size, f) == (size_t)size;
    free(buffer);
    if (fclose(f) != 0)
        ok = false;
    if (!ok)
    {
        return BB_ERROR(BB_ERR_IO, "File can't be written.");
    }
    return BB_SUCCESS();
}
