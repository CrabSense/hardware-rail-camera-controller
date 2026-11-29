#include "json_field.h"

#include <stdio.h>
#include <string.h>

bool json_field(const char *body, const char *key, char *out, size_t out_len)
{
    char pattern[24];
    const char *found = body;
    const char *end;
    size_t len;
    size_t pattern_len;

    if (body == NULL || key == NULL || out == NULL || out_len < 2) {
        return false;
    }
    if (snprintf(pattern, sizeof(pattern), "\"%s\"", key) >= (int)sizeof(pattern)) {
        return false;
    }
    pattern_len = strlen(pattern);
    while ((found = strstr(found, pattern)) != NULL) {
        const char *after = found + pattern_len;
        while (*after == ' ' || *after == '\t') {
            after++;
        }
        if (*after == ':') {
            found = after + 1;
            break;
        }
        found += pattern_len;
    }
    if (found == NULL) {
        return false;
    }
    while (*found == ' ' || *found == '\t') {
        found++;
    }
    if (*found == '"') {
        found++;
        end = strchr(found, '"');
        if (end == NULL) {
            return false;
        }
    } else {
        end = found;
        while (*end >= '0' && *end <= '9') {
            end++;
        }
        if (end == found) {
            return false;
        }
    }
    len = (size_t)(end - found);
    if (len >= out_len) {
        return false;
    }
    memcpy(out, found, len);
    out[len] = 0;
    return true;
}

#ifdef JSON_FIELD_TEST
#include <assert.h>
#include <stdio.h>

int main(void)
{
    char out[8];
    const char *quoted = "{\"command\":\"hz\",\"channel\":\"1\",\"hz\":\"800\"}";
    const char *bare = "{\"channel\":1,\"command\":\"fwd\",\"hz\":800}";

    assert(json_field(quoted, "command", out, sizeof(out)) && strcmp(out, "hz") == 0);
    assert(json_field(quoted, "channel", out, sizeof(out)) && strcmp(out, "1") == 0);
    assert(json_field(quoted, "hz", out, sizeof(out)) && strcmp(out, "800") == 0);
    assert(json_field(bare, "channel", out, sizeof(out)) && strcmp(out, "1") == 0);
    assert(json_field(bare, "command", out, sizeof(out)) && strcmp(out, "fwd") == 0);
    assert(json_field(bare, "hz", out, sizeof(out)) && strcmp(out, "800") == 0);
    assert(json_field("{\"password\":\"\"}", "password", out, sizeof(out)) && out[0] == 0);
    return 0;
}
#endif
