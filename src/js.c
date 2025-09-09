#include "js.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include <ctype.h>
#include <curl/curl.h>

// Simple environment store (can be replaced with a better structure)
typedef struct env_kv {
    char *key;
    char *value;
    struct env_kv *next;
} env_kv_t;
static env_kv_t *env_head = NULL;

const char *env_get(const char *key) {
    env_kv_t *cur = env_head;
    while (cur) {
        if (strcmp(cur->key, key) == 0) return cur->value;
        cur = cur->next;
    }
    return NULL;
}

void env_set(const char *key, const char *value) {
    env_kv_t *cur = env_head;
    while (cur) {
        if (strcmp(cur->key, key) == 0) {
            free(cur->value);
            cur->value = strdup(value);
            return;
        }
        cur = cur->next;
    }
    env_kv_t *new_kv = malloc(sizeof(env_kv_t));
    new_kv->key = strdup(key);
    new_kv->value = strdup(value);
    new_kv->next = env_head;
    env_head = new_kv;
}

void env_free_all() {
    env_kv_t *cur = env_head;
    while (cur) {
        env_kv_t *next = cur->next;
        free(cur->key);
        free(cur->value);
        free(cur);
        cur = next;
    }
    env_head = NULL;
}

char *interpolate(const char *input) {
    // Simple implementation: replace {{key}} with env value
    size_t cap = strlen(input) + 1;
    char *out = malloc(cap);
    size_t o = 0;
    for (size_t i = 0; input[i]; ) {
        if (input[i] == '{' && input[i+1] == '{') {
            size_t j = i+2;
            while (input[j] && !(input[j] == '}' && input[j+1] == '}')) j++;
            if (!input[j]) break;
            char *key = strndup(input+i+2, j-i-2);
            // trim
            char *s = key; while (*s && isspace((unsigned char)*s)) s++;
            char *e = key + strlen(key)-1; while (e > s && isspace((unsigned char)*e)) *e-- = 0;
            const char *val = env_get(s);
            if (!val) val = "";
            size_t vlen = strlen(val);
            if (o + vlen + 1 > cap) { cap = (o + vlen + 1) * 2; out = realloc(out, cap); }
            memcpy(out + o, val, vlen); o += vlen;
            free(key);
            i = j + 2;
        } else {
            if (o + 2 > cap) { cap *= 2; out = realloc(out, cap); }
            out[o++] = input[i++];
        }
    }
    out[o] = 0;
    return out;
}

char *read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = malloc(sz+1);
    if (fread(buf, 1, sz, f) != sz) { fclose(f); free(buf); return NULL; }
    buf[sz] = 0;
    fclose(f);
    return buf;
}
// Modular API implementations
void env_load_file(const char *path) {
    // Stub: just a no-op for now
}

// Missing JS helper stubs
void setup_pm(duk_context *ctx) {
    // Stub: no-op
}

char *prepare_url(CURL *ch, const char *url_raw) {
    // Stub: just return a copy of url_raw
    return url_raw ? strdup(url_raw) : strdup("");
}

void set_pm_response(duk_context *ctx, long status, const char *body) {
    // Stub: no-op
}

char *preprocess_js(const char *js) {
    // Stub: just return a copy
    return js ? strdup(js) : strdup("");
}
