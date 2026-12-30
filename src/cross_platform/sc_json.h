// SPDX-License-Identifier: MIT
// Bounded, locale-neutral C17 JSON DOM parser and emitter for cross-platform
// Synapse Continuity (eliminates external libjson-c DLL dependencies on Windows/macOS).
#ifndef SYNAPSE_CONTINUITY_SC_JSON_H
#define SYNAPSE_CONTINUITY_SC_JSON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SC_JSON_NULL = 0,
    SC_JSON_BOOL,
    SC_JSON_INT,
    SC_JSON_STRING,
    SC_JSON_ARRAY,
    SC_JSON_OBJECT
} sc_json_type;

typedef struct sc_json sc_json;

sc_json *sc_json_parse(const char *text, size_t len);
void sc_json_free(sc_json *node);

sc_json *sc_json_new_null(void);
sc_json *sc_json_new_bool(bool v);
sc_json *sc_json_new_int(int64_t v);
sc_json *sc_json_new_string(const char *s);
sc_json *sc_json_new_array(void);
sc_json *sc_json_new_object(void);

bool sc_json_array_append(sc_json *arr, sc_json *item);
bool sc_json_object_set(sc_json *obj, const char *key, sc_json *val);

sc_json_type sc_json_get_type(const sc_json *node);
size_t sc_json_array_len(const sc_json *arr);
const sc_json *sc_json_array_at(const sc_json *arr, size_t idx);
sc_json *sc_json_array_at_mut(sc_json *arr, size_t idx);
bool sc_json_array_remove(sc_json *arr, size_t idx);

const sc_json *sc_json_object_get(const sc_json *obj, const char *key);
sc_json *sc_json_object_get_mut(sc_json *obj, const char *key);
const char *sc_json_get_string(const sc_json *node, const char *def_val);
int64_t sc_json_get_int(const sc_json *node, int64_t def_val);
bool sc_json_get_bool(const sc_json *node, bool def_val);

const char *sc_json_obj_str(const sc_json *obj, const char *key, const char *def_val);
int64_t sc_json_obj_int(const sc_json *obj, const char *key, int64_t def_val);
bool sc_json_obj_bool(const sc_json *obj, const char *key, bool def_val);

char *sc_json_stringify(const sc_json *node, size_t *out_len);
void sc_json_fprint_escaped(FILE *fp, const char *s);

#ifdef __cplusplus
}
#endif

#endif /* SYNAPSE_CONTINUITY_SC_JSON_H */
