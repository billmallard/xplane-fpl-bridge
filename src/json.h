/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Just enough JSON for the bridge protocol: read a string or an integer field
 * from a top-level object, and write objects into a growable buffer. Values of
 * other members (nested objects, arrays, literals) are skipped correctly.
 */
#ifndef FPLB_JSON_H
#define FPLB_JSON_H

#include <stddef.h>

/* Read top-level string member `key` of the object in `obj`, unescaped, into
 * `out` (NUL-terminated). Returns 1 if found, 0 if absent, -1 if the object
 * is malformed, the member is not a string, or it does not fit in `cap`. */
int json_get_str(const char *obj, const char *key, char *out, size_t cap, size_t *outlen);

/* Same, but allocates the result (caller frees). Returns NULL if absent or
 * malformed; `*status` gets 1, 0 or -1 as above. */
char *json_get_str_alloc(const char *obj, const char *key, size_t *outlen, int *status);

/* Read top-level integer member `key`. Returns 1, 0 or -1 as above. */
int json_get_int(const char *obj, const char *key, long long *out);

/* Growable output buffer. `err` is set on allocation failure and every later
 * write is ignored, so callers check once at the end. */
typedef struct {
    char *p;
    size_t len;
    size_t cap;
    int err;
} jbuf;

void jb_init(jbuf *b);
void jb_free(jbuf *b);
void jb_reset(jbuf *b);
void jb_raw(jbuf *b, const char *s);
void jb_rawn(jbuf *b, const char *s, size_t n);
void jb_str(jbuf *b, const char *s);              /* quoted and escaped */
void jb_strn(jbuf *b, const char *s, size_t n);
void jb_int(jbuf *b, long long v);
void jb_num(jbuf *b, double v, int decimals);
/* `"key":` with a leading comma unless `first` */
void jb_key(jbuf *b, const char *key, int first);

#endif
