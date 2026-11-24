#ifndef VERTEX_JSON_H
#define VERTEX_JSON_H

#include <stdbool.h>
#include <stddef.h>

// A small JSON reader for the graph block inside the .vrt header. It builds a full tree,
// so later steps (hotspots, rules, variables) can read the same parsed graph.

typedef enum json_type {
    JSON_NULL,
    JSON_BOOL,
    JSON_NUMBER,
    JSON_STRING,
    JSON_ARRAY,
    JSON_OBJECT,
} json_type;

typedef struct json_value {
    json_type type;
    bool boolean;
    double number;
    char *string;               // JSON_STRING: UTF-8, zero-terminated
    int count;                  // JSON_ARRAY / JSON_OBJECT: number of items
    struct json_value *items;   // JSON_ARRAY / JSON_OBJECT: the items
    char **keys;                // JSON_OBJECT: one key per item
} json_value;

// Parses `len` bytes. Returns NULL and logs the byte position on malformed input.
json_value *json_parse(const char *text, size_t len);
void json_free(json_value *value);

// Object lookup by key; NULL when `object` is not an object or the key is missing.
const json_value *json_get(const json_value *object, const char *key);
// Array item; NULL when out of range or `array` is not an array.
const json_value *json_at(const json_value *array, int index);

#endif // VERTEX_JSON_H
