/* SPDX-License-Identifier: Apache-2.0 */
#include <stdlib.h>

#include "check.h"
#include "json.h"

int main(void)
{
    char s[64];
    size_t n = 0;
    long long v = 0;
    int st;
    char *a;
    jbuf b;

    /* fields, in any order, past values of every kind */
    const char *obj = "{ \"x\": {\"op\":\"no\",\"a\":[1,{\"b\":\"}\"}]}, \"n\" : -42 ,"
                      "\"t\":true, \"op\":\"push\", \"plan\":\"I\\n1100 Version\\nCYCLE 2511\\n\\\"q\\\"\\\\\"}";
    CHECK(json_get_str(obj, "op", s, sizeof(s), &n) == 1);
    CHECK_STR(s, "push");
    CHECK(n == 4);
    CHECK(json_get_int(obj, "n", &v) == 1 && v == -42);
    CHECK(json_get_str(obj, "missing", s, sizeof(s), NULL) == 0);
    CHECK(json_get_int(obj, "op", &v) == -1);   /* a string, not an int */
    CHECK(json_get_str(obj, "n", s, sizeof(s), NULL) == -1);
    a = json_get_str_alloc(obj, "plan", &n, &st);
    CHECK(st == 1 && a != NULL);
    if (a) {
        CHECK_STR(a, "I\n1100 Version\nCYCLE 2511\n\"q\"\\");
        CHECK(n == strlen(a));
        free(a);
    }

    /* too small a buffer is an error, not a silent truncation */
    CHECK(json_get_str("{\"op\":\"abcdef\"}", "op", s, 4, NULL) == -1);
    /* \u escapes become UTF-8 */
    CHECK(json_get_str("{\"k\":\"\\u00e9\\u0041\"}", "k", s, sizeof(s), &n) == 1);
    CHECK(n == 3 && (unsigned char)s[0] == 0xC3 && (unsigned char)s[1] == 0xA9 && s[2] == 'A');
    /* floats are not ints */
    CHECK(json_get_int("{\"g\":1.5}", "g", &v) == -1);
    /* malformed */
    CHECK(json_get_str("not json", "op", s, sizeof(s), NULL) == -1);
    CHECK(json_get_str("{\"op\":\"x", "op", s, sizeof(s), NULL) == -1);
    CHECK(json_get_str("{\"a\":[1,2}", "op", s, sizeof(s), NULL) == -1);
    CHECK(json_get_str("{}", "op", s, sizeof(s), NULL) == 0);

    /* writer escapes so the reader gets the text back exactly */
    jb_init(&b);
    jb_raw(&b, "{");
    jb_key(&b, "plan", 1);
    jb_str(&b, "A\"B\\C\nD\tE\x01");
    jb_key(&b, "n", 0);
    jb_int(&b, 7);
    jb_key(&b, "x", 0);
    jb_num(&b, 34.123456789, 6);
    jb_raw(&b, "}");
    CHECK(!b.err);
    CHECK_HAS(b.p, "\\u0001");
    CHECK_HAS(b.p, "34.123457");
    a = json_get_str_alloc(b.p, "plan", &n, &st);
    CHECK(st == 1 && a && strcmp(a, "A\"B\\C\nD\tE\x01") == 0);
    free(a);
    CHECK(json_get_int(b.p, "n", &v) == 1 && v == 7);
    jb_free(&b);

    CHECK_DONE("test_json");
}
