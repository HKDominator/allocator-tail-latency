/* A minimal streaming JSON writer.
 *
 * Run records are JSON because they have to be readable by a human marking the
 * work, diffable in git, and parseable by the Python analysis without a schema
 * negotiation. The writer streams straight to a FILE* and never builds a
 * document in memory, so dumping a run record cannot itself become a source of
 * allocation pressure at the end of a run.
 *
 * No JSON library is linked in. json-c and jansson both allocate per node,
 * which in this program would mean the reporting path perturbing the heap whose
 * state is being reported. Writing is the only direction the C side needs --
 * reading happens in Python -- and writing is a few hundred lines.
 *
 * The writer tracks nesting depth and whether a separator is due, so callers
 * cannot emit malformed JSON by forgetting a comma. Depth overflow and write
 * errors are sticky and surface through atl_json_error().
 */
#ifndef ATL_JSONW_H
#define ATL_JSONW_H

#include <stdint.h>
#include <stdio.h>
#include <stdbool.h>

#define ATL_JSON_MAX_DEPTH 16

typedef struct {
    FILE *out;
    int   depth;
    bool  need_comma[ATL_JSON_MAX_DEPTH + 1];
    bool  pretty;
    int   error;
} atl_json;

void atl_json_init(atl_json *j, FILE *out, bool pretty);
int  atl_json_error(const atl_json *j);

void atl_json_object_begin(atl_json *j);
void atl_json_object_end(atl_json *j);
void atl_json_array_begin(atl_json *j);
void atl_json_array_end(atl_json *j);

/* Named members, for use inside an object. */
void atl_json_key(atl_json *j, const char *key);
void atl_json_kv_str(atl_json *j, const char *key, const char *value);
void atl_json_kv_i64(atl_json *j, const char *key, int64_t value);
void atl_json_kv_u64(atl_json *j, const char *key, uint64_t value);
void atl_json_kv_double(atl_json *j, const char *key, double value);
void atl_json_kv_bool(atl_json *j, const char *key, bool value);
void atl_json_kv_null(atl_json *j, const char *key);

/* Bare values, for use inside an array. */
void atl_json_str(atl_json *j, const char *value);
void atl_json_i64(atl_json *j, int64_t value);
void atl_json_u64(atl_json *j, uint64_t value);
void atl_json_double(atl_json *j, double value);

/* Escape hatch for a value this writer does not build itself -- the histogram
 * serialises its own sparse bucket list, and re-encoding it through this API
 * would cost more than it is worth. The caller is responsible for the fragment
 * being valid JSON. */
void atl_json_raw(atl_json *j, const char *fragment);
void atl_json_key_raw(atl_json *j, const char *key, const char *fragment);

#endif /* ATL_JSONW_H */
