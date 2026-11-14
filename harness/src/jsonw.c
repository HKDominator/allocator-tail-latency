#include "atl/jsonw.h"

#include <math.h>
#include <string.h>

void atl_json_init(atl_json *j, FILE *out, bool pretty)
{
    memset(j, 0, sizeof(*j));
    j->out = out;
    j->pretty = pretty;
}

int atl_json_error(const atl_json *j)
{
    return j->error;
}

static void fail(atl_json *j, int code)
{
    if (j->error == 0)
        j->error = code;
}

static void emit(atl_json *j, const char *s)
{
    if (j->error)
        return;
    if (fputs(s, j->out) == EOF)
        fail(j, 1);
}

static void newline_indent(atl_json *j)
{
    if (!j->pretty || j->error)
        return;
    if (fputc('\n', j->out) == EOF) {
        fail(j, 1);
        return;
    }
    for (int i = 0; i < j->depth; i++)
        if (fputs("  ", j->out) == EOF) {
            fail(j, 1);
            return;
        }
}

/* Called before every value or key. Emits the separator the grammar requires
 * at this point, so callers never deal with commas. */
static void separate(atl_json *j)
{
    if (j->error)
        return;
    if (j->depth < 0 || j->depth > ATL_JSON_MAX_DEPTH) {
        fail(j, 2);
        return;
    }
    if (j->need_comma[j->depth])
        emit(j, ",");
    newline_indent(j);
    j->need_comma[j->depth] = true;
}

static void push(atl_json *j)
{
    if (j->depth >= ATL_JSON_MAX_DEPTH) {
        fail(j, 2);
        return;
    }
    j->depth++;
    j->need_comma[j->depth] = false;
}

static void pop(atl_json *j)
{
    if (j->depth <= 0) {
        fail(j, 2);
        return;
    }
    j->depth--;
}

static void write_escaped(atl_json *j, const char *s)
{
    if (j->error)
        return;
    if (s == NULL) {
        emit(j, "null");
        return;
    }
    emit(j, "\"");
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        switch (*p) {
        case '"':  emit(j, "\\\""); break;
        case '\\': emit(j, "\\\\"); break;
        case '\n': emit(j, "\\n");  break;
        case '\r': emit(j, "\\r");  break;
        case '\t': emit(j, "\\t");  break;
        case '\b': emit(j, "\\b");  break;
        case '\f': emit(j, "\\f");  break;
        default:
            if (*p < 0x20) {
                /* Control characters have to be escaped as \u00XX. They turn up
                 * in practice because allocator version strings and /proc
                 * fields are not always as clean as they look. */
                char buf[8];
                snprintf(buf, sizeof(buf), "\\u%04x", (unsigned)*p);
                emit(j, buf);
            } else {
                char c[2] = {(char)*p, 0};
                emit(j, c);
            }
        }
    }
    emit(j, "\"");
}

static void write_double(atl_json *j, double v)
{
    char buf[40];
    if (isnan(v) || isinf(v)) {
        /* JSON has no representation for these. Emitting null and leaving the
         * absence visible beats emitting a token no parser accepts. */
        emit(j, "null");
        return;
    }
    /* 17 significant digits round-trips an IEEE double exactly. */
    snprintf(buf, sizeof(buf), "%.17g", v);
    emit(j, buf);
}

/* ------------------------------------------------------------- structure */

void atl_json_object_begin(atl_json *j)
{
    separate(j);
    emit(j, "{");
    push(j);
}

void atl_json_object_end(atl_json *j)
{
    pop(j);
    newline_indent(j);
    emit(j, "}");
}

void atl_json_array_begin(atl_json *j)
{
    separate(j);
    emit(j, "[");
    push(j);
}

void atl_json_array_end(atl_json *j)
{
    pop(j);
    newline_indent(j);
    emit(j, "]");
}

/* ------------------------------------------------------------ named members */

void atl_json_key(atl_json *j, const char *key)
{
    separate(j);
    write_escaped(j, key);
    emit(j, j->pretty ? ": " : ":");
    /* The value that follows is part of this member, so it must not emit a
     * separator of its own. */
    j->need_comma[j->depth] = false;
}

/* After a key, the value writes itself and then the member is complete. */
static void after_value(atl_json *j)
{
    j->need_comma[j->depth] = true;
}

void atl_json_kv_str(atl_json *j, const char *key, const char *value)
{
    atl_json_key(j, key);
    write_escaped(j, value);
    after_value(j);
}

void atl_json_kv_i64(atl_json *j, const char *key, int64_t value)
{
    char buf[32];
    atl_json_key(j, key);
    snprintf(buf, sizeof(buf), "%lld", (long long)value);
    emit(j, buf);
    after_value(j);
}

void atl_json_kv_u64(atl_json *j, const char *key, uint64_t value)
{
    char buf[32];
    atl_json_key(j, key);
    snprintf(buf, sizeof(buf), "%llu", (unsigned long long)value);
    emit(j, buf);
    after_value(j);
}

void atl_json_kv_double(atl_json *j, const char *key, double value)
{
    atl_json_key(j, key);
    write_double(j, value);
    after_value(j);
}

void atl_json_kv_bool(atl_json *j, const char *key, bool value)
{
    atl_json_key(j, key);
    emit(j, value ? "true" : "false");
    after_value(j);
}

void atl_json_kv_null(atl_json *j, const char *key)
{
    atl_json_key(j, key);
    emit(j, "null");
    after_value(j);
}

void atl_json_key_raw(atl_json *j, const char *key, const char *fragment)
{
    atl_json_key(j, key);
    emit(j, fragment);
    after_value(j);
}

/* -------------------------------------------------------------- bare values */

void atl_json_str(atl_json *j, const char *value)
{
    separate(j);
    write_escaped(j, value);
}

void atl_json_i64(atl_json *j, int64_t value)
{
    char buf[32];
    separate(j);
    snprintf(buf, sizeof(buf), "%lld", (long long)value);
    emit(j, buf);
}

void atl_json_u64(atl_json *j, uint64_t value)
{
    char buf[32];
    separate(j);
    snprintf(buf, sizeof(buf), "%llu", (unsigned long long)value);
    emit(j, buf);
}

void atl_json_double(atl_json *j, double value)
{
    separate(j);
    write_double(j, value);
}

void atl_json_raw(atl_json *j, const char *fragment)
{
    separate(j);
    emit(j, fragment);
}
