// SPDX-License-Identifier: GPL-3.0-or-later
#include "harness_json.h"
#include "port_harness.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char *input, *cursor;
    char path[512];
} Parser;

static void Error(Parser *parser, const char *message)
{
    Harness_Fail(2, "%s at %s (byte %zu)", message, parser->path,
                 (size_t)(parser->cursor - parser->input));
}

static void Space(Parser *parser)
{
    parser->cursor += strspn(parser->cursor, " \r\n\t");
}

static unsigned Hex(Parser *parser)
{
    unsigned value = 0;
    for (int i = 0; i < 4; ++i) {
        unsigned char c = *parser->cursor;
        if (!isxdigit(c))
            return UINT_MAX;
        ++parser->cursor;
        value = value * 16 + (isdigit(c) ? c - '0' : tolower(c) - 'a' + 10);
    }
    return value;
}

static char *Utf8(char *out, unsigned value)
{
    if (value < 0x80) {
        *out++ = value;
    } else {
        if (value >= 0x10000)
            *out++ = 0xf0 | (value >> 18);
        if (value >= 0x800)
            *out++ = (value < 0x10000 ? 0xe0 : 0x80) | ((value >> 12) & 63);
        *out++ = (value < 0x800 ? 0xc0 : 0x80) | ((value >> 6) & 63);
        *out++ = 0x80 | (value & 63);
    }
    return out;
}

static char *String(Parser *parser)
{
    const char *end = parser->cursor + 1;
    while (*end && *end != '"') {
        if (*end++ == '\\' && *end)
            ++end;
    }
    char *string = malloc((size_t)(end - parser->cursor) + 1);
    if (!string) {
        Harness_Fail(5, "out of memory parsing JSON");
        return NULL;
    }

    char *out = string;
    ++parser->cursor;
    while (*parser->cursor && *parser->cursor != '"') {
        unsigned char c = *parser->cursor++;
        if (c < 32)
            goto invalid;
        if (c != '\\') {
            if (c < 0x80) {
                *out++ = c;
                continue;
            }
            int trailing = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc2 ? 1 : 0;
            if (!trailing || c > 0xf4)
                goto invalid;
            unsigned value = c & (0x7f >> (trailing + 1));
            int read = 0;
            for (; read < trailing && ((unsigned char)*parser->cursor & 0xc0) == 0x80; ++read)
                value = (value << 6) | (*parser->cursor++ & 63);
            static const unsigned minimum[] = {0, 0x80, 0x800, 0x10000};
            if (read != trailing || value < minimum[trailing] || value > 0x10ffff ||
                (value >= 0xd800 && value <= 0xdfff))
                goto invalid;
            out = Utf8(out, value);
            continue;
        }
        c = *parser->cursor;
        if (!c)
            goto invalid;
        ++parser->cursor;
        if (c == 'u') {
            unsigned value = Hex(parser);
            if (value >= 0xd800 && value <= 0xdbff) {
                if (strncmp(parser->cursor, "\\u", 2) != 0)
                    goto invalid;
                parser->cursor += 2;
                unsigned low = Hex(parser);
                if (low < 0xdc00 || low > 0xdfff)
                    goto invalid;
                value = 0x10000 + ((value - 0xd800) << 10) + low - 0xdc00;
            }
            if (!value || value > 0x10ffff || (value >= 0xdc00 && value <= 0xdfff))
                goto invalid;
            out = Utf8(out, value);
        } else {
            const char *escapes = "\"\\/bfnrt";
            const char *escape = strchr(escapes, c);
            if (!escape)
                goto invalid;
            *out++ = "\"\\/\b\f\n\r\t"[escape - escapes];
        }
    }
    if (*parser->cursor == '"') {
        ++parser->cursor;
        *out = '\0';
        return string;
    }
invalid:
    Error(parser, "invalid JSON string");
    free(string);
    return NULL;
}

static Json *Value(Parser *parser, int depth);

static bool Container(Parser *parser, Json *value, int depth, char end)
{
    Json **tail = &value->child;
    ++parser->cursor;
    Space(parser);
    if (*parser->cursor == end) {
        ++parser->cursor;
        return true;
    }
    for (int i = 0;; ++i) {
        char *key = NULL;
        if (end == '}') {
            if (*parser->cursor != '"' || !(key = String(parser)))
                break;
        }
        size_t length = strlen(parser->path);
        if (key)
            snprintf(parser->path + length, sizeof(parser->path) - length, ".%s", key);
        else
            snprintf(parser->path + length, sizeof(parser->path) - length, "[%d]", i);
        if (key) {
            Space(parser);
            if (*parser->cursor != ':' || JsonGet(value, key)) {
                Error(parser, *parser->cursor == ':' ? "duplicate JSON key" : "expected ':'");
                free(key);
                return false;
            }
            ++parser->cursor;
        }
        *tail = Value(parser, depth + 1);
        if (!*tail) {
            free(key);
            return false;
        }
        (*tail)->key = key;
        tail = &(*tail)->next;
        parser->path[length] = '\0';
        Space(parser);
        if (*parser->cursor == end) {
            ++parser->cursor;
            return true;
        }
        if (*parser->cursor != ',')
            break;
        ++parser->cursor;
        Space(parser);
    }
    Error(parser, "invalid JSON container");
    return false;
}

static Json *Value(Parser *parser, int depth)
{
    Space(parser);
    if (depth > 32) {
        Error(parser, "JSON nesting exceeds 32 levels");
        return NULL;
    }

    Json *value = calloc(1, sizeof(*value));
    if (!value) {
        Harness_Fail(5, "out of memory parsing JSON");
        return NULL;
    }

    char c = *parser->cursor;
    if (c == '{' || c == '[') {
        value->type = c == '{' ? JSON_OBJECT : JSON_ARRAY;
        if (Container(parser, value, depth, c == '{' ? '}' : ']'))
            return value;
        JsonFree(value);
        return NULL;
    }
    if (c == '"') {
        value->type = JSON_STRING;
        if ((value->string = String(parser)))
            return value;
        JsonFree(value);
        return NULL;
    }
    if (c == '-' || isdigit((unsigned char)c)) {
        const char *digits = parser->cursor + (c == '-');
        char *end;
        errno = 0;
        long long number = strtoll(parser->cursor, &end, 10);
        if (isdigit((unsigned char)*digits) && !(*digits == '0' && end > digits + 1) &&
            errno == 0 && number >= INT_MIN && number <= INT_MAX && (!*end || !strchr(".eE", *end))) {
            value->type = JSON_INTEGER;
            value->integer = (int)number;
            parser->cursor = end;
            return value;
        }
    } else {
        static const char *const literals[] = {"false", "true", "null"};
        for (int i = 0; i < 3; ++i) {
            size_t length = strlen(literals[i]);
            if (strncmp(parser->cursor, literals[i], length) == 0) {
                value->type = i == 2 ? JSON_NULL : JSON_BOOLEAN;
                value->integer = i == 1;
                parser->cursor += length;
                return value;
            }
        }
    }
    Error(parser, "invalid JSON value or integer outside signed 32-bit range");
    JsonFree(value);
    return NULL;
}

Json *JsonLoad(const char *path)
{
    FILE *file = fopen(path, "rb");
    if (!file) {
        Harness_Fail(5, "cannot open scenario %s", path);
        return NULL;
    }

    const size_t max_size = 1024 * 1024;
    char *input = malloc(max_size + 1);
    size_t size = input ? fread(input, 1, max_size + 1, file) : 0;
    bool read_error = ferror(file);
    fclose(file);
    if (!input || read_error || size > max_size || memchr(input, 0, size)) {
        Harness_Fail(!input || read_error ? 5 : 2, "cannot read JSON scenario %s (limit 1 MiB)", path);
        free(input);
        return NULL;
    }
    input[size] = '\0';
    Parser parser = {.input = input, .cursor = input, .path = "$"};
    if (size >= 3 && memcmp(input, "\xef\xbb\xbf", 3) == 0)
        parser.cursor += 3;
    Json *value = Value(&parser, 0);
    Space(&parser);
    if (value && *parser.cursor) {
        Error(&parser, "trailing JSON data");
        JsonFree(value);
        value = NULL;
    }
    free(input);
    return value;
}

void JsonFree(Json *value)
{
    while (value) {
        Json *next = value->next;
        JsonFree(value->child);
        free(value->key);
        free(value->string);
        free(value);
        value = next;
    }
}

const Json *JsonGet(const Json *value, const char *key)
{
    for (const Json *member = value ? value->child : NULL; member; member = member->next)
        if (member->key && strcmp(member->key, key) == 0)
            return member;
    return NULL;
}

int JsonCount(const Json *value)
{
    int count = 0;
    for (const Json *item = value ? value->child : NULL; item; item = item->next)
        ++count;
    return count;
}

void JsonWriteString(FILE *file, const char *string)
{
    fputc('"', file);
    for (const unsigned char *c = (const unsigned char *)string; *c; ++c) {
        if (*c == '"' || *c == '\\')
            fputc('\\', file);
        if (*c < 32)
            fprintf(file, "\\u%04x", *c);
        else
            fputc(*c, file);
    }
    fputc('"', file);
}
