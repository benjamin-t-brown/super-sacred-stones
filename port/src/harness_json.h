// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HARNESS_JSON_H
#define HARNESS_JSON_H

#include <stdio.h>

enum JsonType { JSON_OBJECT, JSON_ARRAY, JSON_STRING, JSON_INTEGER, JSON_BOOLEAN, JSON_NULL };

typedef struct Json {
    enum JsonType type;
    char *key;
    char *string;
    int integer;
    struct Json *child, *next;
} Json;

Json *JsonLoad(const char *path);
void JsonFree(Json *value);
const Json *JsonGet(const Json *value, const char *key);
int JsonCount(const Json *value);
void JsonWriteString(FILE *file, const char *string);

#endif
