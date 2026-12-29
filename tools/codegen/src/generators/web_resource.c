#include "generators/web_resource.h"
#include <blue-bird/utils/platform.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BB_WEB_OP_LIST   1u
#define BB_WEB_OP_CREATE 2u
#define BB_WEB_OP_GET    4u
#define BB_WEB_OP_UPDATE 8u
#define BB_WEB_OP_DELETE 16u

typedef struct { char *data; size_t len, cap; } text_buf_t;
static int append(text_buf_t *b, const char *s)
{
    size_t n = strlen(s);
    if (b->len + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 512;
        while (cap < b->len + n + 1) cap *= 2;
        char *p = (char *)realloc(b->data, cap); if (!p) return -1;
        b->data = p; b->cap = cap;
    }
    memcpy(b->data + b->len, s, n + 1); b->len += n; return 0;
}
static int valid_ident(const char *s)
{
    if (!s || !*s || strlen(s) > 96 || !(isalpha((unsigned char)*s) || *s == '_')) return 0;
    for (const char *p=s+1; *p; ++p) if (!(isalnum((unsigned char)*p) || *p=='_')) return 0;
    return 1;
}
static int valid_path(const char *s)
{
    if (!s || strlen(s) > 400 || s[0] != '/' || !s[1] || s[strlen(s)-1] == '/') return 0;
    for (const char *p=s; *p; ++p)
        if (!(isalnum((unsigned char)*p) || *p=='/' || *p=='-' || *p=='_' || *p=='{' || *p=='}')) return 0;
    return strstr(s, "//") == NULL;
}
static int read_file(const char *path, char **out)
{
    FILE *f=fopen(path,"rb"); if(!f) return -1;
    if(fseek(f,0,SEEK_END)!=0){fclose(f);return -1;} long z=ftell(f);
    if(z<0 || fseek(f,0,SEEK_SET)!=0){fclose(f);return -1;}
    char *p=(char*)malloc((size_t)z+1); if(!p){fclose(f);return -1;}
    size_t n=fread(p,1,(size_t)z,f); fclose(f); if(n!=(size_t)z){free(p);return -1;} p[n]=0; *out=p; return 0;
}
static int write_file(const char *path,const char *data)
{
    FILE *f=fopen(path,"wb"); if(!f){fprintf(stderr,"bb-codegen: cannot write '%s'\n",path);return -1;}
    size_t n=strlen(data),w=fwrite(data,1,n,f); int close_error=fclose(f)!=0;
    return (w!=n || close_error)?-1:0;
}
static int text_equal(const char *a,const char *b)
{
    while (*a && *b) {
        if (*a=='\r' && a[1]=='\n') ++a;
        if (*b=='\r' && b[1]=='\n') ++b;
        if (*a!=*b) return 0;
        ++a; ++b;
    }
    return *a=='\0' && *b=='\0';
}
static unsigned int operations(bb_json_t *m, int *valid)
{
    bb_json_t *a=bb_json_object_get_value(m,"operations");
    unsigned int mask=0; *valid=1;
    if(!a) return BB_WEB_OP_LIST|BB_WEB_OP_CREATE|BB_WEB_OP_GET|BB_WEB_OP_UPDATE|BB_WEB_OP_DELETE;
    if(bb_json_get_type(a)!=BB_JSON_ARRAY || bb_json_get_size(a)==0){*valid=0;return 0;}
    for(size_t i=0;i<bb_json_get_size(a);++i){bb_json_t *v=bb_json_array_get_index(a,(unsigned int)i);
        if(!v || bb_json_get_type(v)!=BB_JSON_TEXT){*valid=0;return 0;} const char *s=bb_json_get_value_text(v); unsigned int bit=0;
        if(!strcmp(s,"list"))bit=BB_WEB_OP_LIST; else if(!strcmp(s,"create"))bit=BB_WEB_OP_CREATE;
        else if(!strcmp(s,"get"))bit=BB_WEB_OP_GET; else if(!strcmp(s,"update"))bit=BB_WEB_OP_UPDATE;
        else if(!strcmp(s,"delete"))bit=BB_WEB_OP_DELETE; else {*valid=0;return 0;}
        if(mask&bit){*valid=0;return 0;} mask|=bit;
    } return mask;
}
static int append_json_string(text_buf_t *b, const char *s)
{
    if (append(b, "\"")) return -1;
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
        char tmp[16];
        switch (*p) {
            case '"': if (append(b, "\\\"")) return -1; break;
            case '\\': if (append(b, "\\\\")) return -1; break;
            case '\b': if (append(b, "\\b")) return -1; break;
            case '\f': if (append(b, "\\f")) return -1; break;
            case '\n': if (append(b, "\\n")) return -1; break;
            case '\r': if (append(b, "\\r")) return -1; break;
            case '\t': if (append(b, "\\t")) return -1; break;
            default:
                if (*p < 0x20) { snprintf(tmp, sizeof(tmp), "\\u%04x", (unsigned int)*p); if (append(b, tmp)) return -1; }
                else { tmp[0] = (char)*p; tmp[1] = '\0'; if (append(b, tmp)) return -1; }
        }
    }
    return append(b, "\"");
}

static int append_openapi_schema(text_buf_t *o, bb_json_t *schema, int request_mode)
{
    bb_json_t *fields = bb_json_object_get_value(schema, "fields");
    if (!fields || bb_json_get_type(fields) != BB_JSON_ARRAY) return -1;
    if (append(o, "{\n        \"type\": \"object\",\n        \"properties\": {")) return -1;
    int first = 1;
    for (size_t i = 0; i < bb_json_get_size(fields); ++i) {
        bb_json_t *f = bb_json_array_get_index(fields, (unsigned int)i);
        bb_json_t *name_j = f ? bb_json_object_get_value(f, "name") : NULL;
        bb_json_t *type_j = f ? bb_json_object_get_value(f, "type") : NULL;
        if (!name_j || !type_j || bb_json_get_type(name_j) != BB_JSON_TEXT || bb_json_get_type(type_j) != BB_JSON_TEXT) return -1;
        const char *field_name = bb_json_get_value_text(name_j);
        const char *type = bb_json_get_value_text(type_j);
        bb_json_t *ag = bb_json_object_get_value(f, "auto_generate");
        int is_auto = ag && bb_json_get_type(ag) == BB_JSON_BOOL && bb_json_get_value_bool(ag);
        if (request_mode && is_auto) continue;
        if (!first && append(o, ",")) return -1;
        first = 0;
        if (append(o, "\n          ") || append_json_string(o, field_name) || append(o, ": {\"type\": ")) return -1;
        if (strcmp(type, "int") == 0) {
            if (append(o, "\"integer\", \"format\": \"int32\"")) return -1;
        } else if (strcmp(type, "uuid") == 0) {
            if (append(o, "\"string\", \"format\": \"uuid\"")) return -1;
        } else if (strcmp(type, "blob") == 0) {
            if (append(o, "\"string\", \"format\": \"byte\"")) return -1;
        } else if (strcmp(type, "string") == 0) {
            if (append(o, "\"string\"")) return -1;
        } else return -1;
        bb_json_t *v = bb_json_object_get_value(f, "min_length");
        if (strcmp(type, "string") == 0 && v && bb_json_get_type(v) == BB_JSON_INT) {
            char n[64]; snprintf(n, sizeof(n), ", \"minLength\": %lld", (long long)bb_json_get_value_integer(v));
            if (append(o, n)) return -1;
        }
        v = bb_json_object_get_value(f, "max_length");
        if (strcmp(type, "string") == 0 && v && bb_json_get_type(v) == BB_JSON_INT) {
            char n[64]; snprintf(n, sizeof(n), ", \"maxLength\": %lld", (long long)bb_json_get_value_integer(v));
            if (append(o, n)) return -1;
        }
        v = bb_json_object_get_value(f, "min");
        if (strcmp(type, "int") == 0 && v && bb_json_get_type(v) == BB_JSON_INT) {
            char n[64]; snprintf(n, sizeof(n), ", \"minimum\": %lld", (long long)bb_json_get_value_integer(v));
            if (append(o, n)) return -1;
        }
        v = bb_json_object_get_value(f, "max");
        if (strcmp(type, "int") == 0 && v && bb_json_get_type(v) == BB_JSON_INT) {
            char n[64]; snprintf(n, sizeof(n), ", \"maximum\": %lld", (long long)bb_json_get_value_integer(v));
            if (append(o, n)) return -1;
        }
        bb_json_t *default_value = bb_json_object_get_value(f, "default");
        if (default_value) {
            if (append(o, ", \"default\": ")) return -1;
            if (bb_json_get_type(default_value) == BB_JSON_TEXT) {
                if (append_json_string(o, bb_json_get_value_text(default_value))) return -1;
            } else if (bb_json_get_type(default_value) == BB_JSON_INT) {
                char number[64]; snprintf(number, sizeof(number), "%lld", (long long)bb_json_get_value_integer(default_value));
                if (append(o, number)) return -1;
            } else return -1;
        }
        if (append(o, "}")) return -1;
    }
    if (append(o, "\n        }")) return -1;
    int first_required = 1;
    for (size_t i = 0; i < bb_json_get_size(fields); ++i) {
        bb_json_t *f = bb_json_array_get_index(fields, (unsigned int)i);
        bb_json_t *name_j = f ? bb_json_object_get_value(f, "name") : NULL;
        bb_json_t *req = f ? bb_json_object_get_value(f, "required") : NULL;
        bb_json_t *def = f ? bb_json_object_get_value(f, "default") : NULL;
        bb_json_t *ag = f ? bb_json_object_get_value(f, "auto_generate") : NULL;
        if (!name_j || bb_json_get_type(name_j) != BB_JSON_TEXT) continue;
        int required = req && bb_json_get_type(req) == BB_JSON_BOOL && bb_json_get_value_bool(req);
        int is_auto = ag && bb_json_get_type(ag) == BB_JSON_BOOL && bb_json_get_value_bool(ag);
        if (request_mode != 0 && (def || is_auto)) required = 0;
        if (request_mode == 2) required = 0;
        if (!required) continue;
        if (first_required) { if (append(o, ",\n        \"required\": [")) return -1; }
        else if (append(o, ", ")) return -1;
        if (append_json_string(o, bb_json_get_value_text(name_j))) return -1;
        first_required = 0;
    }
    if (!first_required && append(o, "]")) return -1;
    return append(o, "\n      }");
}

static int append_id_parameter(text_buf_t *o, bb_json_t *schema)
{
    bb_json_t *fields = bb_json_object_get_value(schema, "fields");
    const char *type = "string";
    const char *format = NULL;
    if (fields && bb_json_get_type(fields) == BB_JSON_ARRAY) {
        for (size_t i = 0; i < bb_json_get_size(fields); ++i) {
            bb_json_t *f = bb_json_array_get_index(fields, (unsigned int)i);
            bb_json_t *pk = f ? bb_json_object_get_value(f, "primary_key") : NULL;
            bb_json_t *tj = f ? bb_json_object_get_value(f, "type") : NULL;
            if (pk && bb_json_get_type(pk) == BB_JSON_BOOL && bb_json_get_value_bool(pk) && tj && bb_json_get_type(tj) == BB_JSON_TEXT) {
                const char *t = bb_json_get_value_text(tj);
                if (strcmp(t, "int") == 0) { type = "integer"; format = "int32"; }
                else if (strcmp(t, "uuid") == 0) { type = "string"; format = "uuid"; }
                break;
            }
        }
    }
    if (append(o, ", \"parameters\": [{\"name\": \"id\", \"in\": \"path\", \"required\": true, \"schema\": {\"type\": ")) return -1;
    if (append_json_string(o, type)) return -1;
    if (format && (append(o, ", \"format\": ") || append_json_string(o, format))) return -1;
    return append(o, "}}]");
}

static int append_operation(text_buf_t *o, const char *name, const char *operation,
                            const char *method, bb_json_t *schema,
                            int request_body, int response_array, int response_object,
                            int has_id_parameter)
{
    const char *schema_name = bb_json_get_value_text(bb_json_object_get_value(schema, "name"));
    char line[512];
    if (!schema_name) return -1;
    snprintf(line, sizeof(line), "\n      \"%s\": {\"operationId\": \"%s_%s\"", method, name, operation);
    if (append(o, line)) return -1;
    if (has_id_parameter && append_id_parameter(o, schema)) return -1;
    if (request_body) {
        const char *suffix = strcmp(operation, "create") == 0 ? "Create" : "Update";
        char ref[256]; snprintf(ref, sizeof(ref), "#/components/schemas/%s%s", schema_name, suffix);
        if (append(o, ", \"requestBody\": {\"required\": true, \"content\": {\"application/json\": {\"schema\": {\"$ref\": ") || append_json_string(o, ref) || append(o, "}}}}")) return -1;
    }
    if (append(o, ", \"responses\": {")) return -1;
    if (response_array || response_object) {
        char ref[256]; snprintf(ref, sizeof(ref), "#/components/schemas/%s", schema_name);
        const char *success_code = strcmp(operation, "create") == 0 ? "201" : "200";
        if (append(o, "\"") || append(o, success_code) || append(o, "\": {\"description\": \"Successful response\", \"content\": {\"application/json\": {\"schema\": {")) return -1;
        if (response_array && append(o, "\"type\": \"array\", \"items\": {")) return -1;
        if (append(o, "\"$ref\": ") || append_json_string(o, ref)) return -1;
        if (response_array && append(o, "}")) return -1;
        if (append(o, "}}}}")) return -1;
    } else {
        const char *code = strcmp(operation, "delete") == 0 ? "204" : "200";
        if (append(o, "\"") || append(o, code) || append(o, "\": {\"description\": \"Success\"}")) return -1;
    }
    if (append(o, ", \"400\": {\"description\": \"Invalid request\"}, \"404\": {\"description\": \"Not found\"}, \"500\": {\"description\": \"Internal server error\"}}}")) return -1;
    return 0;
}

static int render_openapi(text_buf_t *o, const char *name, const char *route,
                          unsigned int ops, bb_json_t *schema)
{
    const char *schema_name = bb_json_get_value_text(bb_json_object_get_value(schema, "name"));
    char endpoint[512], create_name[128], update_name[128];
    if (!schema_name) return -1;
    snprintf(create_name, sizeof(create_name), "%sCreate", schema_name);
    snprintf(update_name, sizeof(update_name), "%sUpdate", schema_name);
    char title[256];
    snprintf(title, sizeof(title), "%s API", name);
    if (append(o, "{\n  \"openapi\": \"3.0.3\",\n  \"info\": {\"title\": ") || append_json_string(o, title) || append(o, ", \"version\": \"1.0.0\"},\n  \"paths\": {")) return -1;
    int first_path = 1;
    for (int group = 0; group < 2; ++group) {
        unsigned int mask = group == 0 ? (BB_WEB_OP_LIST | BB_WEB_OP_CREATE) : (BB_WEB_OP_GET | BB_WEB_OP_UPDATE | BB_WEB_OP_DELETE);
        if (!(ops & mask)) continue;
        snprintf(endpoint, sizeof(endpoint), group == 0 ? "%s" : "%s/{id}", route);
        if (!first_path && append(o, ",")) return -1;
        first_path = 0;
        if (append(o, "\n    ") || append_json_string(o, endpoint) || append(o, ": {")) return -1;
        int first_method = 1;
        if (group == 0 && (ops & BB_WEB_OP_LIST)) { if (append_operation(o,name,"list","get",schema,0,1,0,0)) return -1; first_method = 0; }
        if (group == 0 && (ops & BB_WEB_OP_CREATE)) { if (!first_method && append(o, ",")) return -1; if (append_operation(o,name,"create","post",schema,1,0,1,0)) return -1; }
        if (group == 1 && (ops & BB_WEB_OP_GET)) { if (append_operation(o,name,"get","get",schema,0,0,1,1)) return -1; first_method = 0; }
        if (group == 1 && (ops & BB_WEB_OP_UPDATE)) { if (!first_method && append(o, ",")) return -1; if (append_operation(o,name,"update","put",schema,1,0,1,1)) return -1; first_method = 0; }
        if (group == 1 && (ops & BB_WEB_OP_DELETE)) { if (!first_method && append(o, ",")) return -1; if (append_operation(o,name,"delete","delete",schema,0,0,0,1)) return -1; }
        if (append(o, "\n    }")) return -1;
    }
    if (append(o, "\n  },\n  \"components\": {\n    \"schemas\": {\n      ") || append_json_string(o, schema_name) || append(o, ": ") || append_openapi_schema(o, schema, 0) || append(o, ",\n      ")) return -1;
    if (append_json_string(o, create_name) || append(o, ": ") || append_openapi_schema(o, schema, 1) || append(o, ",\n      ")) return -1;
    if (append_json_string(o, update_name) || append(o, ": ") || append_openapi_schema(o, schema, 2)) return -1;
    return append(o, "\n    }\n  }\n}\n");
}

static int render(bb_json_t *m,bb_json_t *schema_manifest,const char *path,text_buf_t *h,text_buf_t *c,text_buf_t *o)
{
    (void)path;
    bb_json_t *nj=bb_json_object_get_value(m,"name"), *pj=bb_json_object_get_value(m,"path"), *sj=bb_json_object_get_value(m,"schema");
    const char *name=nj?bb_json_get_value_text(nj):NULL, *route=pj?bb_json_get_value_text(pj):NULL, *schema=sj?bb_json_get_value_text(sj):NULL;
    int ok=0; unsigned int ops=operations(m,&ok);
    if(!valid_ident(name)||!valid_ident(schema)||!valid_path(route)||!ok){
        fprintf(stderr,"bb-codegen: web.resource '%s' requires a C identifier name/schema, a safe absolute path, and unique operations from list/create/get/update/delete\n",name?name:"(unnamed)"); return -1;
    }
    char line[2048];
    snprintf(line,sizeof(line),"/* Generated by bb-codegen. Do not edit. */\n#ifndef %s_RESOURCE_GENERATED_H\n#define %s_RESOURCE_GENERATED_H\n#include <stddef.h>\n#include <blue-bird/web/server.h>\n#include \"%s_schema.generated.h\"\n#ifdef __cplusplus\nextern \"C\" {\n#endif\n",name,name,schema); if(append(h,line))return -1;
    static const struct {unsigned int bit;const char *op;} defs[]={{BB_WEB_OP_LIST,"list"},{BB_WEB_OP_CREATE,"create"},{BB_WEB_OP_GET,"get"},{BB_WEB_OP_UPDATE,"update"},{BB_WEB_OP_DELETE,"delete"}};
    for(size_t i=0;i<5;i++) if(ops&defs[i].bit){snprintf(line,sizeof(line),"bb_error_t %s_%s_handler(bb_request_t *req, bb_response_t *res);\n",name,defs[i].op);if(append(h,line))return -1;}
    snprintf(line,sizeof(line),"void %s_register_routes(bb_server_t *server);\n",name);if(append(h,line))return -1;
    /* Typed persistence adapters keep HTTP parsing/serialization application-owned
     * while making the schema's validated repository operations reusable. */
    if (ops & BB_WEB_OP_LIST) {
        snprintf(line,sizeof(line),"static inline int %s_repo_list(%s_repo_t *repo, void **items, size_t *count)\n{ return %s_repo_find_all(repo, items, count); }\n",name,schema,schema);
        if (append(h,line)) return -1;
    }
    if (ops & BB_WEB_OP_CREATE) {
        snprintf(line,sizeof(line),"static inline int %s_repo_create(%s_repo_t *repo, %s *entity)\n{ return %s_repo_insert(repo, entity); }\n",name,schema,schema,schema);
        if (append(h,line)) return -1;
    }
    if (ops & BB_WEB_OP_GET) {
        snprintf(line,sizeof(line),"static inline int %s_repo_get(%s_repo_t *repo, %s *out, const void *key)\n{ return (!key) ? -1 : %s_repo_find_by_pk(repo, out, key); }\n",name,schema,schema,schema);
        if (append(h,line)) return -1;
    }
    if (ops & BB_WEB_OP_UPDATE) {
        snprintf(line,sizeof(line),"static inline int %s_repo_update(%s_repo_t *repo, %s *entity)\n{ return %s_repo_update(repo, entity); }\n",name,schema,schema,schema);
        if (append(h,line)) return -1;
    }
    if (ops & BB_WEB_OP_DELETE) {
        snprintf(line,sizeof(line),"static inline int %s_repo_delete(%s_repo_t *repo, const void *key)\n{ return %s_repo_remove(repo, key); }\n",name,schema,schema);
        if (append(h,line)) return -1;
    }
    if (append(h,"#ifdef __cplusplus\n}\n#endif\n#endif\n")) return -1;
    snprintf(line,sizeof(line),"/* Generated by bb-codegen. Implement the declared handler hooks in your application. */\n#include \"%s_resource.generated.h\"\nvoid %s_register_routes(bb_server_t *server)\n{\n    if (!server) return;\n",name,name);if(append(c,line))return -1;
    for(size_t i=0;i<5;i++) if(ops&defs[i].bit){
        const char *method=i==0?"GET":i==1?"POST":i==2?"GET":i==3?"PUT":"DELETE";
        char endpoint[512]; if(i<2)snprintf(endpoint,sizeof(endpoint),"%s",route);else snprintf(endpoint,sizeof(endpoint),"%s/{id}",route);
        snprintf(line,sizeof(line),"    bb_server_add_route(server, \"%s\", \"%s\", %s_%s_handler);\n",method,endpoint,name,defs[i].op);if(append(c,line))return -1;
    }
    if(append(c,"}\n"))return -1;
    if (schema_manifest)
        return render_openapi(o, name, route, ops, schema_manifest);
    char title[256];
    snprintf(title, sizeof(title), "%s API", name);
    if (append(o, "{\n  \"openapi\": \"3.0.3\",\n  \"info\": {\"title\": ") || append_json_string(o, title) || append(o, ", \"version\": \"1.0.0\"},\n  \"paths\": {")) return -1;
    int first_path = 1;
    for (int group = 0; group < 2; ++group) {
        unsigned int mask = group == 0 ? (BB_WEB_OP_LIST|BB_WEB_OP_CREATE) : (BB_WEB_OP_GET|BB_WEB_OP_UPDATE|BB_WEB_OP_DELETE);
        if (!(ops & mask)) continue;
        char endpoint[512]; snprintf(endpoint, sizeof(endpoint), group == 0 ? "%s" : "%s/{id}", route);
        if (!first_path && append(o, ",")) return -1;
        first_path = 0;
        if (append(o, "\n    ") || append_json_string(o, endpoint) || append(o, ": {")) return -1;
        int first = 1;
        for (size_t i = 0; i < 5; ++i) {
            if (!(ops & defs[i].bit) || (group == 0 && i >= 2) || (group == 1 && i < 2)) continue;
            if (!first && append(o, ",")) return -1;
            first = 0;
            const char *method = i == 0 || i == 2 ? "get" : i == 1 ? "post" : i == 3 ? "put" : "delete";
            snprintf(line, sizeof(line), "\n      \"%s\": {\"operationId\": \"%s_%s\", \"responses\": {\"200\": {\"description\": \"Success\"}}}", method, name, defs[i].op);
            if (append(o, line)) return -1;
        }
        if (append(o, "\n    }")) return -1;
    }
    return append(o, "\n  }\n}\n");
}
static int paths(const char *out,const char *name,char *h,char *c,char *o)
{
    int a=snprintf(h,1024,"%s/%s_resource.generated.h",out,name), b=snprintf(c,1024,"%s/%s_resource.generated.c",out,name), d=snprintf(o,1024,"%s/%s.openapi.generated.json",out,name);
    return a<0||a>=1024||b<0||b>=1024||d<0||d>=1024?-1:0;
}
static int generate_with_schema(bb_json_t *m,bb_json_t *schema,const char *mp,const char *out)
{
    text_buf_t h={0},c={0},o={0}; bb_json_t *n=bb_json_object_get_value(m,"name"); const char *name=n?bb_json_get_value_text(n):"resource";
    if(render(m,schema,mp,&h,&c,&o))goto fail;
    char hp[1024],cp[1024],op[1024]; if(paths(out,name,hp,cp,op))goto fail; bb_mkdir(out);
    if(write_file(hp,h.data)||write_file(cp,c.data)||write_file(op,o.data))goto fail;
    printf("bb-codegen: wrote %s, %s, %s\n",hp,cp,op); free(h.data);free(c.data);free(o.data);return 0;
fail: free(h.data);free(c.data);free(o.data);return 1;
}
static int check_with_schema(bb_json_t *m,bb_json_t *schema,const char *mp,const char *out)
{
    text_buf_t h={0},c={0},o={0}; bb_json_t *n=bb_json_object_get_value(m,"name"); const char *name=n?bb_json_get_value_text(n):"resource";
    if(render(m,schema,mp,&h,&c,&o))goto fail;
    char hp[1024],cp[1024],op[1024]; if(paths(out,name,hp,cp,op))goto fail;
    const char *expected[]={h.data,c.data,o.data}; const char *files[]={hp,cp,op}; int stale=0;
    for(int i=0;i<3;i++){char *actual=NULL;if(read_file(files[i],&actual)||!text_equal(expected[i],actual)){fprintf(stderr,"bb-codegen: STALE (or missing): %s\n",files[i]);stale=1;}free(actual);}
    free(h.data);free(c.data);free(o.data);return stale;
fail:free(h.data);free(c.data);free(o.data);return 1;
}
static int generate(bb_json_t *m,const char *mp,const char *out) { return generate_with_schema(m, NULL, mp, out); }
static int check(bb_json_t *m,const char *mp,const char *out) { return check_with_schema(m, NULL, mp, out); }
int bb_codegen_web_resource_generate_project(bb_json_t *m, bb_json_t *schema, const char *mp, const char *out) { return schema ? generate_with_schema(m, schema, mp, out) : 1; }
int bb_codegen_web_resource_check_project(bb_json_t *m, bb_json_t *schema, const char *mp, const char *out) { return schema ? check_with_schema(m, schema, mp, out) : 1; }
const bb_codegen_generator_t bb_codegen_web_resource_generator={.generate=generate,.check=check};
