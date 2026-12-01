/* SPDX-License-Identifier: Apache-2.0 -- a minimal test harness */
#ifndef FPLB_CHECK_H
#define FPLB_CHECK_H

#include <stdio.h>
#include <string.h>

static int check_failures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, \
                    #cond);                                                  \
            check_failures++;                                                \
        }                                                                    \
    } while (0)

#define CHECK_STR(a, b) CHECK(strcmp((a), (b)) == 0)
#define CHECK_HAS(hay, needle) CHECK(strstr((hay), (needle)) != NULL)

#define CHECK_DONE(name)                                                     \
    do {                                                                     \
        if (check_failures) {                                                \
            fprintf(stderr, "%s: %d failure(s)\n", name, check_failures);    \
            return 1;                                                        \
        }                                                                    \
        printf("%s: ok\n", name);                                            \
        return 0;                                                            \
    } while (0)

#endif
