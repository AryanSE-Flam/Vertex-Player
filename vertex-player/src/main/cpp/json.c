#include "json.h"
#include "vertex_log.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define JSON_MAX_DEPTH 64

typedef struct json_reader {
    const char *text;
    size_t len;
    size_t pos;
    bool failed;
} json_reader;

static void json_value_clear(json_value *value);

static void fail(json_reader *r, const char *what) {
    if (!r->failed) {
        LOGE("json: %s at byte %zu", what, r->pos);
    }
    r->failed = true;
}

static void skip_space(json_reader *r) {
    while (r->pos < r->len) {
        char c = r->text[r->pos];
        if (c != ' ' && c != '\t' && c != '\n' && c != '\r') break;
        r->pos++;
    }
}

static bool match_word(json_reader *r, const char *word) {
    size_t n = strlen(word);
    if (r->len - r->pos < n || memcmp(r->text + r->pos, word, n) != 0) return false;
    r->pos += n;
    return true;
}

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool read_hex4(json_reader *r, uint32_t *out) {
    if (r->len - r->pos < 4) return false;
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        int d = hex_digit(r->text[r->pos + i]);
        if (d < 0) return false;
        v = (v << 4) | (uint32_t)d;
    }
    r->pos += 4;
    *out = v;
    return true;
}

static size_t put_utf8(char *out, uint32_t cp) {
    if (cp < 0x80) { out[0] = (char)cp; return 1; }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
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

// Reads a string starting at the opening quote. The decoded text is never longer than
// the escaped text, so one allocation of the remaining length bound is enough.
static char *read_string(json_reader *r) {
    r->pos++; // opening quote
    size_t start = r->pos;
    size_t end = start;
    while (end < r->len && r->text[end] != '"') {
        end += (r->text[end] == '\\') ? 2 : 1;
    }
    if (end >= r->len) { fail(r, "unterminated string"); return NULL; }

    char *out = malloc(end - start + 1);
    if (!out) { fail(r, "out of memory"); return NULL; }
    size_t n = 0;
    while (r->pos < end) {
        char c = r->text[r->pos++];
        if ((unsigned char)c < 0x20) { fail(r, "control character in string"); free(out); return NULL; }
        if (c != '\\') { out[n++] = c; continue; }
        char e = r->text[r->pos++];
        switch (e) {
            case '"': out[n++] = '"'; break;
            case '\\': out[n++] = '\\'; break;
            case '/': out[n++] = '/'; break;
            case 'b': out[n++] = '\b'; break;
            case 'f': out[n++] = '\f'; break;
            case 'n': out[n++] = '\n'; break;
            case 'r': out[n++] = '\r'; break;
            case 't': out[n++] = '\t'; break;
            case 'u': {
                uint32_t cp;
                if (!read_hex4(r, &cp)) { fail(r, "bad \\u escape"); free(out); return NULL; }
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    uint32_t low;
                    if (r->pos + 2 <= end && r->text[r->pos] == '\\' && r->text[r->pos + 1] == 'u') {
                        r->pos += 2;
                        if (!read_hex4(r, &low) || low < 0xDC00 || low > 0xDFFF) {
                            fail(r, "bad surrogate pair"); free(out); return NULL;
                        }
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                    } else {
                        cp = 0xFFFD;
                    }
                } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                    cp = 0xFFFD;
                }
                n += put_utf8(out + n, cp);
                break;
            }
            default:
                fail(r, "unknown escape"); free(out); return NULL;
        }
    }
    r->pos = end + 1; // closing quote
    out[n] = '\0';
    return out;
}

static bool read_number(json_reader *r, double *out) {
    size_t start = r->pos;
    if (r->pos < r->len && r->text[r->pos] == '-') r->pos++;
    while (r->pos < r->len) {
        char c = r->text[r->pos];
        if ((c >= '0' && c <= '9') || c == '.' || c == 'e' || c == 'E' || c == '+' || c == '-') r->pos++;
        else break;
    }
    size_t n = r->pos - start;
    if (n == 0 || n > 63) { fail(r, "bad number"); return false; }
    char buf[64];
    memcpy(buf, r->text + start, n);
    buf[n] = '\0';
    char *endp = NULL;
    *out = strtod(buf, &endp);
    if (endp != buf + n) { fail(r, "bad number"); return false; }
    return true;
}

static bool read_value(json_reader *r, json_value *out, int depth);

// Appends one item to an array or object, growing the storage by doubling.
static json_value *push_item(json_reader *r, json_value *container, int *capacity, char *key) {
    if (container->count == *capacity) {
        int cap = *capacity ? *capacity * 2 : 8;
        json_value *items = realloc(container->items, sizeof(json_value) * (size_t)cap);
        if (!items) { fail(r, "out of memory"); return NULL; }
        container->items = items;
        if (container->type == JSON_OBJECT) {
            char **keys = realloc(container->keys, sizeof(char *) * (size_t)cap);
            if (!keys) { fail(r, "out of memory"); return NULL; }
            container->keys = keys;
        }
        *capacity = cap;
    }
    json_value *item = &container->items[container->count];
    memset(item, 0, sizeof(*item));
    if (container->type == JSON_OBJECT) container->keys[container->count] = key;
    container->count++;
    return item;
}

static bool read_container(json_reader *r, json_value *out, int depth, bool is_object) {
    out->type = is_object ? JSON_OBJECT : JSON_ARRAY;
    char close = is_object ? '}' : ']';
    int capacity = 0;
    r->pos++; // opening bracket
    skip_space(r);
    if (r->pos < r->len && r->text[r->pos] == close) { r->pos++; return true; }
    for (;;) {
        char *key = NULL;
        if (is_object) {
            skip_space(r);
            if (r->pos >= r->len || r->text[r->pos] != '"') { fail(r, "expected object key"); return false; }
            key = read_string(r);
            if (!key) return false;
            skip_space(r);
            if (r->pos >= r->len || r->text[r->pos] != ':') { free(key); fail(r, "expected ':'"); return false; }
            r->pos++;
        }
        json_value *item = push_item(r, out, &capacity, key);
        if (!item) { free(key); return false; }
        if (!read_value(r, item, depth + 1)) return false;
        skip_space(r);
        if (r->pos >= r->len) { fail(r, "unterminated container"); return false; }
        char c = r->text[r->pos++];
        if (c == close) return true;
        if (c != ',') { fail(r, "expected ',' or closing bracket"); return false; }
    }
}

static bool read_value(json_reader *r, json_value *out, int depth) {
    memset(out, 0, sizeof(*out));
    if (depth > JSON_MAX_DEPTH) { fail(r, "nesting too deep"); return false; }
    skip_space(r);
    if (r->pos >= r->len) { fail(r, "unexpected end"); return false; }
    char c = r->text[r->pos];
    switch (c) {
        case '{': return read_container(r, out, depth, true);
        case '[': return read_container(r, out, depth, false);
        case '"':
            out->type = JSON_STRING;
            out->string = read_string(r);
            return out->string != NULL;
        case 't':
            if (!match_word(r, "true")) break;
            out->type = JSON_BOOL; out->boolean = true;
            return true;
        case 'f':
            if (!match_word(r, "false")) break;
            out->type = JSON_BOOL; out->boolean = false;
            return true;
        case 'n':
            if (!match_word(r, "null")) break;
            out->type = JSON_NULL;
            return true;
        default:
            if (c == '-' || (c >= '0' && c <= '9')) {
                out->type = JSON_NUMBER;
                return read_number(r, &out->number);
            }
            break;
    }
    fail(r, "unexpected character");
    return false;
}

json_value *json_parse(const char *text, size_t len) {
    json_reader r = {.text = text, .len = len};
    json_value *root = calloc(1, sizeof(json_value));
    if (!root) return NULL;
    bool ok = read_value(&r, root, 0);
    if (ok) {
        skip_space(&r);
        if (r.pos != r.len) { fail(&r, "trailing bytes after JSON"); ok = false; }
    }
    if (!ok) { json_free(root); return NULL; }
    return root;
}

static void json_value_clear(json_value *value) {
    if (value->type == JSON_STRING) free(value->string);
    if (value->type == JSON_ARRAY || value->type == JSON_OBJECT) {
        for (int i = 0; i < value->count; i++) {
            json_value_clear(&value->items[i]);
            if (value->type == JSON_OBJECT) free(value->keys[i]);
        }
        free(value->items);
        free(value->keys);
    }
}

void json_free(json_value *value) {
    if (!value) return;
    json_value_clear(value);
    free(value);
}

const json_value *json_get(const json_value *object, const char *key) {
    if (!object || object->type != JSON_OBJECT) return NULL;
    for (int i = 0; i < object->count; i++) {
        if (strcmp(object->keys[i], key) == 0) return &object->items[i];
    }
    return NULL;
}

const json_value *json_at(const json_value *array, int index) {
    if (!array || array->type != JSON_ARRAY || index < 0 || index >= array->count) return NULL;
    return &array->items[index];
}
