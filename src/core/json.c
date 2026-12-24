#include "core/json.h"

#include "core/util.h"

#include <string.h>

static const char *skip_ws(const char *p) {
    while (p && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
    return p;
}

/* Parses a JSON string starting at the opening quote. Copies decoded bytes
 * into out when provided, trimming trailing bytes until valid UTF-8. Sets
 * *overflow when decoded output did not fit. Returns the position after the
 * closing quote, or NULL when malformed. */
static const char *parse_json_string(const char *p, char *out, size_t outsz,
                                     bool *overflow) {
    if (overflow) *overflow = false;
    if (!p || *p != '"') return NULL;
    p++;
    size_t o = 0;
    if (out && outsz) out[0] = '\0';
    while (*p && *p != '"') {
        unsigned char c = (unsigned char)*p++;
        if (c < 0x20) return NULL;
        if (c == '\\') {
            char e = *p++;
            if (!e) return NULL;
            switch (e) {
            case '"': c = '"'; break;
            case '\\': c = '\\'; break;
            case '/': c = '/'; break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case 'n': c = '\n'; break;
            case 'r': c = '\r'; break;
            case 't': c = '\t'; break;
            case 'u': {
                unsigned v = 0;
                for (int i = 0; i < 4; i++) {
                    char h = p[i];
                    if (!h) return NULL;
                    unsigned d;
                    if (h >= '0' && h <= '9')
                        d = (unsigned)(h - '0');
                    else if (h >= 'a' && h <= 'f')
                        d = (unsigned)(h - 'a' + 10);
                    else if (h >= 'A' && h <= 'F')
                        d = (unsigned)(h - 'A' + 10);
                    else
                        return NULL;
                    v = (v << 4) | d;
                }
                p += 4;
                c = v < 0x80 ? (unsigned char)v : '?';
                break;
            }
            default:
                return NULL;
            }
        }
        if (out && outsz) {
            if (o + 1 < outsz)
                out[o++] = (char)c;
            else if (overflow)
                *overflow = true;
        }
    }
    if (*p != '"') return NULL;
    if (out && outsz) {
        out[o] = '\0';
        while (o > 0 && !disk_utf8_valid(out, o)) out[--o] = '\0';
    }
    return p + 1;
}

static const char *skip_json_value(const char *p, int depth) {
    if (depth > 32) return NULL;
    p = skip_ws(p);
    if (*p == '"') return parse_json_string(p, NULL, 0, NULL);
    if (*p == '{' || *p == '[') {
        char open = *p;
        char close = open == '{' ? '}' : ']';
        p++;
        for (;;) {
            p = skip_ws(p);
            if (*p == close) return p + 1;
            if (!*p) return NULL;
            if (open == '{') {
                p = parse_json_string(p, NULL, 0, NULL);
                if (!p) return NULL;
                p = skip_ws(p);
                if (*p != ':') return NULL;
                p++;
            }
            p = skip_json_value(p, depth + 1);
            if (!p) return NULL;
            p = skip_ws(p);
            if (*p == ',') {
                p++;
                continue;
            }
            if (*p == close) return p + 1;
            return NULL;
        }
    }
    const char *start = p;
    while (*p && *p != ',' && *p != '}' && *p != ']' && *p != ' ' &&
           *p != '\t' && *p != '\n' && *p != '\r')
        p++;
    if (p == start) return NULL;
    return p;
}

static bool json_top_field_impl(const char *json, const char *want, char *out,
                                size_t outsz, bool *overflow) {
    if (overflow) *overflow = false;
    if (out && outsz) out[0] = '\0';
    if (!json || !want) return false;
    const char *p = skip_ws(json);
    if (*p != '{') return false;
    p = skip_ws(p + 1);
    bool found = false;
    if (*p != '}') {
        for (;;) {
            p = skip_ws(p);
            if (*p != '"') return false;
            char key[64];
            p = parse_json_string(p, key, sizeof key, NULL);
            if (!p) return false;
            p = skip_ws(p);
            if (*p != ':') return false;
            p = skip_ws(p + 1);
            if (!*p) return false;
            bool match = !found && strcmp(key, want) == 0;
            if (*p == '"') {
                if (match) {
                    bool ov = false;
                    const char *end = parse_json_string(p, out, outsz, &ov);
                    if (!end) return false;
                    if (overflow) *overflow = ov;
                    found = true;
                    p = end;
                } else {
                    p = parse_json_string(p, NULL, 0, NULL);
                    if (!p) return false;
                }
            } else {
                const char *val = p;
                p = skip_json_value(p, 0);
                if (!p) return false;
                if (match) {
                    found = true;
                    if (out && outsz) {
                        size_t n = (size_t)(p - val);
                        if (n >= outsz) {
                            if (overflow) *overflow = true;
                            n = outsz - 1;
                        }
                        memcpy(out, val, n);
                        out[n] = '\0';
                    }
                }
            }
            p = skip_ws(p);
            if (*p == ',') {
                p++;
                continue;
            }
            if (*p == '}') {
                p++;
                break;
            }
            return false;
        }
    } else {
        p++;
    }
    p = skip_ws(p);
    if (*p != '\0') return false;
    if (!found) {
        if (out && outsz) out[0] = '\0';
        return false;
    }
    return true;
}

bool disk_json_get_field(const char *json, const char *want, char *out,
                        size_t outsz) {
    return json_top_field_impl(json, want, out, outsz, NULL);
}

bool disk_json_get_field_exact(const char *json, const char *want, char *out,
                              size_t outsz) {
    bool overflow = false;
    if (!json_top_field_impl(json, want, out, outsz, &overflow)) return false;
    return !overflow;
}

void disk_json_write_string(FILE *f, const char *s) {
    disk_json_string(f, s);
}
