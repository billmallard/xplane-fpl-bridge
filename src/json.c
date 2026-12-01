/* SPDX-License-Identifier: Apache-2.0 */
#define _CRT_SECURE_NO_WARNINGS
#include "json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *skip_ws(const char *s)
{
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
    return s;
}

/* Skip a JSON string starting at the opening quote. Returns the char after the
 * closing quote, or NULL if unterminated. */
static const char *skip_string(const char *s)
{
    if (*s != '"') return NULL;
    s++;
    while (*s) {
        if (*s == '\\') {
            if (!s[1]) return NULL;
            s += 2;
        } else if (*s == '"') {
            return s + 1;
        } else {
            s++;
        }
    }
    return NULL;
}

/* Skip any JSON value. Returns the char after it, or NULL if malformed. */
static const char *skip_value(const char *s)
{
    s = skip_ws(s);
    if (*s == '"') return skip_string(s);
    if (*s == '{' || *s == '[') {
        int depth = 0;
        while (*s) {
            if (*s == '"') {
                s = skip_string(s);
                if (!s) return NULL;
                continue;
            }
            if (*s == '{' || *s == '[') depth++;
            else if (*s == '}' || *s == ']') {
                depth--;
                if (depth == 0) return s + 1;
            }
            s++;
        }
        return NULL;
    }
    /* number or literal */
    const char *start = s;
    while (*s && *s != ',' && *s != '}' && *s != ']' && *s != ' ' && *s != '\t' &&
           *s != '\r' && *s != '\n')
        s++;
    return s > start ? s : NULL;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Unescape the string whose opening quote is at `s` into `out` (if not NULL).
 * Returns the unescaped length, or -1 if malformed or longer than `cap - 1`. */
static long unescape(const char *s, char *out, size_t cap)
{
    size_t n = 0;
    if (*s++ != '"') return -1;
    while (*s && *s != '"') {
        unsigned long cp;
        if (*s == '\\') {
            s++;
            switch (*s) {
            case '"': cp = '"'; break;
            case '\\': cp = '\\'; break;
            case '/': cp = '/'; break;
            case 'b': cp = '\b'; break;
            case 'f': cp = '\f'; break;
            case 'n': cp = '\n'; break;
            case 'r': cp = '\r'; break;
            case 't': cp = '\t'; break;
            case 'u': {
                int i;
                cp = 0;
                for (i = 1; i <= 4; i++) {
                    int h = hexval(s[i]);
                    if (h < 0) return -1;
                    cp = cp * 16 + (unsigned long)h;
                }
                s += 4;
                if (cp >= 0xD800 && cp <= 0xDBFF && s[1] == '\\' && s[2] == 'u') {
                    unsigned long lo = 0;
                    for (i = 3; i <= 6; i++) {
                        int h = hexval(s[i]);
                        if (h < 0) return -1;
                        lo = lo * 16 + (unsigned long)h;
                    }
                    if (lo >= 0xDC00 && lo <= 0xDFFF) {
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        s += 6;
                    }
                }
                break;
            }
            default: return -1;
            }
            s++;
        } else {
            cp = (unsigned char)*s++;
            if (out) {
                if (n + 1 >= cap) return -1;
                out[n] = (char)cp;
            }
            n++;
            continue;
        }
        /* encode cp as UTF-8 */
        {
            char tmp[4];
            int k = 0, i;
            if (cp < 0x80) tmp[k++] = (char)cp;
            else if (cp < 0x800) {
                tmp[k++] = (char)(0xC0 | (cp >> 6));
                tmp[k++] = (char)(0x80 | (cp & 0x3F));
            } else if (cp < 0x10000) {
                tmp[k++] = (char)(0xE0 | (cp >> 12));
                tmp[k++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                tmp[k++] = (char)(0x80 | (cp & 0x3F));
            } else {
                tmp[k++] = (char)(0xF0 | (cp >> 18));
                tmp[k++] = (char)(0x80 | ((cp >> 12) & 0x3F));
                tmp[k++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                tmp[k++] = (char)(0x80 | (cp & 0x3F));
            }
            for (i = 0; i < k; i++) {
                if (out) {
                    if (n + 1 >= cap) return -1;
                    out[n] = tmp[i];
                }
                n++;
            }
        }
    }
    if (*s != '"') return -1;
    if (out) out[n] = 0;
    return (long)n;
}

/* Find top-level member `key`. Returns a pointer to its value (after the
 * colon, whitespace skipped), NULL if absent; sets *bad on malformed input. */
static const char *find_member(const char *obj, const char *key, int *bad)
{
    const char *s = skip_ws(obj);
    size_t klen = strlen(key);
    *bad = 0;
    if (*s != '{') { *bad = 1; return NULL; }
    s = skip_ws(s + 1);
    if (*s == '}') return NULL;
    for (;;) {
        const char *kstart, *kend;
        if (*s != '"') { *bad = 1; return NULL; }
        kstart = s + 1;
        kend = skip_string(s);
        if (!kend) { *bad = 1; return NULL; }
        s = skip_ws(kend);
        if (*s != ':') { *bad = 1; return NULL; }
        s = skip_ws(s + 1);
        /* keys in this protocol carry no escapes, so a raw compare is exact */
        if ((size_t)(kend - 1 - kstart) == klen && memcmp(kstart, key, klen) == 0) return s;
        s = skip_value(s);
        if (!s) { *bad = 1; return NULL; }
        s = skip_ws(s);
        if (*s == ',') { s = skip_ws(s + 1); continue; }
        if (*s == '}') return NULL;
        *bad = 1;
        return NULL;
    }
}

int json_get_str(const char *obj, const char *key, char *out, size_t cap, size_t *outlen)
{
    int bad;
    long n;
    const char *v = find_member(obj, key, &bad);
    if (bad) return -1;
    if (!v) return 0;
    if (*v != '"') return -1;
    n = unescape(v, out, cap);
    if (n < 0) return -1;
    if (outlen) *outlen = (size_t)n;
    return 1;
}

char *json_get_str_alloc(const char *obj, const char *key, size_t *outlen, int *status)
{
    int bad;
    long n;
    char *out;
    const char *v = find_member(obj, key, &bad);
    if (bad || (v && *v != '"')) { *status = -1; return NULL; }
    if (!v) { *status = 0; return NULL; }
    n = unescape(v, NULL, 0);
    if (n < 0) { *status = -1; return NULL; }
    out = (char *)malloc((size_t)n + 1);
    if (!out) { *status = -1; return NULL; }
    unescape(v, out, (size_t)n + 1);
    if (outlen) *outlen = (size_t)n;
    *status = 1;
    return out;
}

int json_get_int(const char *obj, const char *key, long long *out)
{
    int bad;
    char *end;
    long long val;
    const char *v = find_member(obj, key, &bad);
    if (bad) return -1;
    if (!v) return 0;
    if (!(*v == '-' || (*v >= '0' && *v <= '9'))) return -1;
    val = strtoll(v, &end, 10);
    if (end == v) return -1;
    if (*end == '.' || *end == 'e' || *end == 'E') return -1;
    *out = val;
    return 1;
}

/* ---- writer ----------------------------------------------------------- */

void jb_init(jbuf *b) { memset(b, 0, sizeof(*b)); }
void jb_free(jbuf *b) { free(b->p); jb_init(b); }
void jb_reset(jbuf *b) { b->len = 0; b->err = 0; if (b->p) b->p[0] = 0; }

static int jb_grow(jbuf *b, size_t extra)
{
    size_t need, cap;
    char *p;
    if (b->err) return 0;
    need = b->len + extra + 1;
    if (need <= b->cap) return 1;
    cap = b->cap ? b->cap : 256;
    while (cap < need) cap *= 2;
    p = (char *)realloc(b->p, cap);
    if (!p) { b->err = 1; return 0; }
    b->p = p;
    b->cap = cap;
    return 1;
}

void jb_rawn(jbuf *b, const char *s, size_t n)
{
    if (!jb_grow(b, n)) return;
    memcpy(b->p + b->len, s, n);
    b->len += n;
    b->p[b->len] = 0;
}

void jb_raw(jbuf *b, const char *s) { jb_rawn(b, s, strlen(s)); }

void jb_strn(jbuf *b, const char *s, size_t n)
{
    size_t i;
    jb_rawn(b, "\"", 1);
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
        case '"': jb_rawn(b, "\\\"", 2); break;
        case '\\': jb_rawn(b, "\\\\", 2); break;
        case '\n': jb_rawn(b, "\\n", 2); break;
        case '\r': jb_rawn(b, "\\r", 2); break;
        case '\t': jb_rawn(b, "\\t", 2); break;
        default:
            if (c < 0x20) {
                char tmp[8];
                snprintf(tmp, sizeof(tmp), "\\u%04x", c);
                jb_raw(b, tmp);
            } else {
                jb_rawn(b, (const char *)&s[i], 1);
            }
        }
    }
    jb_rawn(b, "\"", 1);
}

void jb_str(jbuf *b, const char *s) { jb_strn(b, s, strlen(s)); }

void jb_int(jbuf *b, long long v)
{
    char tmp[32];
    snprintf(tmp, sizeof(tmp), "%lld", v);
    jb_raw(b, tmp);
}

void jb_num(jbuf *b, double v, int decimals)
{
    char tmp[64];
    if (v != v) { jb_raw(b, "null"); return; } /* NaN is not JSON */
    snprintf(tmp, sizeof(tmp), "%.*f", decimals, v);
    jb_raw(b, tmp);
}

void jb_key(jbuf *b, const char *key, int first)
{
    if (!first) jb_rawn(b, ",", 1);
    jb_str(b, key);
    jb_rawn(b, ":", 1);
}
