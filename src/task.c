// ...existing code...

#include "task.h"
#include "cJSON.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <curl/curl.h>
#include <ctype.h>
#include "js.h"

#define CURL_TIMEOUT_SECS 30

// Helper types and functions
typedef struct { char *data; size_t size; } mem_t;
static size_t write_cb(void *ptr, size_t size, size_t nmemb, void *userdata) {
    size_t realsz = size * nmemb;
    mem_t *m = (mem_t*)userdata;
    char *new_data = realloc(m->data, m->size + realsz + 1);
    if (!new_data) return 0;
    m->data = new_data;
    memcpy(m->data + m->size, ptr, realsz);
    m->size += realsz;
    m->data[m->size] = 0;
    return realsz;
}

// Forward declarations for helpers
char *prepare_url(CURL *ch, const char *url_raw); // Should be implemented in js.c or here
void load_env_file(const char *path); // Should be implemented in js.c
// External helpers from js.c
extern char *interpolate(const char *input);
extern char *read_file(const char *path);
extern char *preprocess_js(const char *js);
extern void setup_pm(duk_context *ctx);
extern void set_pm_response(duk_context *ctx, long status, const char *body);
extern void db_add_result(const char *request, const char *test, int passed, const char *msg);

// Task model globals
task_t *tasks = NULL;
int task_count_var = 0;
int task_capacity = 0;

void add_task(task_t *t) {
    if (task_count_var >= task_capacity) {
        task_capacity = task_capacity ? task_capacity * 2 : 16;
        void *new_tasks = realloc(tasks, task_capacity * sizeof(*tasks));
        if (!new_tasks) {
            fprintf(stderr, "Failed to allocate memory for tasks\n");
            exit(1);
        }
        tasks = new_tasks;
    }
    tasks[task_count_var++] = *t;
}

int task_count(void) {
    return task_count_var;
}

void free_tasks() {
    for (int i = 0; i < task_count_var; i++) {
        task_t *t = &tasks[i];
        free(t->name);
        free(t->method);
        free(t->url_raw);
        if (t->prereq_js) free(t->prereq_js);
        if (t->test_js) free(t->test_js);
        if (t->body) free(t->body);
        if (t->headers) {
            for (int h = 0; h < t->header_count; h++) free(t->headers[h]);
            free(t->headers);
        }
    }
    free(tasks);
    tasks = NULL;
    task_count_var = 0;
    task_capacity = 0;
}
void free_tasks();

void task_free_all() {
    free_tasks();
}
// Helper to parse headers from request
static void parse_headers(cJSON *req, task_t *t) {
    cJSON *headers = cJSON_GetObjectItem(req, "header");
    if (headers && cJSON_IsArray(headers)) {
        int count = cJSON_GetArraySize(headers);
        if (count > 0) {
            t->headers = malloc(count * sizeof(char*));
            t->header_count = 0;
            cJSON *header;
            cJSON_ArrayForEach(header, headers) {
                cJSON *key = cJSON_GetObjectItem(header, "key");
                cJSON *value = cJSON_GetObjectItem(header, "value");
                if (cJSON_IsString(key) && cJSON_IsString(value)) {
                    size_t len = strlen(key->valuestring) + strlen(value->valuestring) + 3;
                    char *header_str = malloc(len);
                    snprintf(header_str, len, "%s: %s", key->valuestring, value->valuestring);
                    t->headers[t->header_count++] = header_str;
                }
            }
        }
    }
}

void task_load_collection(const char *path) {
    char *txt = read_file(path);
    if (!txt) { fprintf(stderr, "Cannot read collection %s\n", path); exit(1); }
    cJSON *root = cJSON_Parse(txt);
    if (!root) { fprintf(stderr, "Invalid collection json\n"); free(txt); exit(1); }
    cJSON *items = cJSON_GetObjectItem(root, "item");
    if (!items || !cJSON_IsArray(items)) { fprintf(stderr, "Collection missing item[]\n"); cJSON_Delete(root); free(txt); exit(1); }

    cJSON *it;
    cJSON_ArrayForEach(it, items) {
        // handle folders having item[] inside
        cJSON *subitems = cJSON_GetObjectItem(it, "item");
        if (subitems && cJSON_IsArray(subitems)) {
            cJSON *sub;
            cJSON_ArrayForEach(sub, subitems) {
                // treat sub as request item
                cJSON *req = cJSON_GetObjectItem(sub, "request");
                if (!req) continue;
                task_t t = {0};
                cJSON *name = cJSON_GetObjectItem(sub, "name");
                t.name = strdup(cJSON_IsString(name) ? name->valuestring : "unnamed");
                cJSON *method = cJSON_GetObjectItem(req, "method");
                t.method = strdup(cJSON_IsString(method) ? method->valuestring : "GET");
                cJSON *url = cJSON_GetObjectItem(cJSON_GetObjectItem(req, "url"), "raw");
                t.url_raw = strdup(cJSON_IsString(url) ? url->valuestring : "");
                parse_headers(req, &t);
                cJSON *body = cJSON_GetObjectItem(req, "body");
                if (body) {
                    cJSON *raw = cJSON_GetObjectItem(body, "raw");
                    if (cJSON_IsString(raw)) t.body = strdup(raw->valuestring);
                }
                cJSON *events = cJSON_GetObjectItem(sub, "event");
                if (events && cJSON_IsArray(events)) {
                    cJSON *ev;
                    cJSON_ArrayForEach(ev, events) {
                        cJSON *listen = cJSON_GetObjectItem(ev, "listen");
                        cJSON *script = cJSON_GetObjectItem(ev, "script");
                        if (listen && cJSON_IsString(listen) && script) {
                            cJSON *exec = cJSON_GetObjectItem(script, "exec");
                            if (exec && cJSON_IsArray(exec)) {
                                size_t len = 0; cJSON *line;
                                cJSON_ArrayForEach(line, exec) if (cJSON_IsString(line)) len += strlen(line->valuestring) + 1;
                                char *buf = malloc(len + 1); buf[0] = 0;
                                cJSON_ArrayForEach(line, exec) {
                                    if (cJSON_IsString(line)) {
                                        strcat(buf, line->valuestring);
                                        strcat(buf, "\n");
                                    }
                                }
                                if (strcmp(listen->valuestring, "prerequest") == 0) t.prereq_js = buf;
                                else if (strcmp(listen->valuestring, "test") == 0) t.test_js = buf;
                                else free(buf);
                            }
                        }
                    }
                }
                add_task(&t);
            }
            continue;
        }
        // top-level request item
        cJSON *req = cJSON_GetObjectItem(it, "request");
        if (!req) continue;
        task_t t = {0};
        cJSON *name = cJSON_GetObjectItem(it, "name");
        t.name = strdup(cJSON_IsString(name) ? name->valuestring : "unnamed");
        cJSON *method = cJSON_GetObjectItem(req, "method");
        t.method = strdup(cJSON_IsString(method) ? method->valuestring : "GET");
        cJSON *url = cJSON_GetObjectItem(cJSON_GetObjectItem(req, "url"), "raw");
        t.url_raw = strdup(cJSON_IsString(url) ? url->valuestring : "");
        parse_headers(req, &t);
        cJSON *body = cJSON_GetObjectItem(req, "body");
        if (body) {
            cJSON *raw = cJSON_GetObjectItem(body, "raw");
            if (cJSON_IsString(raw)) t.body = strdup(raw->valuestring);
        }
        cJSON *events = cJSON_GetObjectItem(it, "event");
        if (events && cJSON_IsArray(events)) {
            cJSON *ev;
            cJSON_ArrayForEach(ev, events) {
                cJSON *listen = cJSON_GetObjectItem(ev, "listen");
                cJSON *script = cJSON_GetObjectItem(ev, "script");
                if (listen && cJSON_IsString(listen) && script) {
                    cJSON *exec = cJSON_GetObjectItem(script, "exec");
                    if (exec && cJSON_IsArray(exec)) {
                        size_t len = 0; cJSON *line;
                        cJSON_ArrayForEach(line, exec) if (cJSON_IsString(line)) len += strlen(line->valuestring) + 1;
                        char *buf = malloc(len + 1); buf[0] = 0;
                        cJSON_ArrayForEach(line, exec) {
                            if (cJSON_IsString(line)) {
                                strcat(buf, line->valuestring);
                                strcat(buf, "\n");
                            }
                        }
                        if (strcmp(listen->valuestring, "prerequest") == 0) t.prereq_js = buf;
                        else if (strcmp(listen->valuestring, "test") == 0) t.test_js = buf;
                        else free(buf);
                    }
                }
            }
        }
        add_task(&t);
    }
    cJSON_Delete(root);
    free(txt);
}

void task_execute_all() {
    CURL *ch = curl_easy_init();
    curl_easy_setopt(ch, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(ch, CURLOPT_WRITEFUNCTION, NULL); // Use default
    curl_easy_setopt(ch, CURLOPT_TIMEOUT, CURL_TIMEOUT_SECS);
    curl_easy_setopt(ch, CURLOPT_TCP_KEEPALIVE, 1L);
    curl_easy_setopt(ch, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(ch, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(ch, CURLOPT_USERAGENT, "pmrunner-fast/1.0");

    for (int i = 0; i < task_count_var; i++) {
        duk_context *ctx = duk_create_heap_default();
        if (!ctx) { fprintf(stderr, "[EXECUTOR] failed to create duktape heap\n"); continue; }
        setup_pm(ctx);

        task_t *t = &tasks[i];
        printf("\033[1;36m[START]\033[0m %s (%d/%d)\n", t->name, i + 1, task_count_var);

        if (t->prereq_js && t->prereq_js[0]) {
            printf("\033[1;34m[DEBUG] Prereq JS:\033[0m\n%s\n", t->prereq_js);
            char *prep = preprocess_js(t->prereq_js);
            if (!prep) {
                printf("[PREREQ-ERR] %s : failed to preprocess script\n", t->name);
            } else {
                if (duk_peval_string(ctx, prep) != 0) {
                    printf("\033[1;31m[PREREQ-ERR]\033[0m %s : %s\n", t->name, duk_safe_to_string(ctx, -1));
                    duk_pop(ctx);
                } else duk_pop(ctx);
                free(prep);
            }
        }

        char *url = prepare_url(ch, t->url_raw);

        curl_easy_reset(ch);
        curl_easy_setopt(ch, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(ch, CURLOPT_TIMEOUT, CURL_TIMEOUT_SECS);
        curl_easy_setopt(ch, CURLOPT_TCP_KEEPALIVE, 1L);
        curl_easy_setopt(ch, CURLOPT_SSL_VERIFYPEER, 0L);
        curl_easy_setopt(ch, CURLOPT_SSL_VERIFYHOST, 0L);
        curl_easy_setopt(ch, CURLOPT_USERAGENT, "pmrunner-fast/1.0");
        curl_easy_setopt(ch, CURLOPT_URL, url);

        struct curl_slist *headers = NULL;
        for (int h = 0; h < t->header_count; h++) {
            char *hdr = interpolate(t->headers[h]);
            headers = curl_slist_append(headers, hdr);
            free(hdr);
        }
        if (headers) curl_easy_setopt(ch, CURLOPT_HTTPHEADER, headers);

        if (strcasecmp(t->method, "POST") == 0 || strcasecmp(t->method, "PUT") == 0) {
            if (t->body && t->body[0]) {
                char *post_body = interpolate(t->body);
                curl_easy_setopt(ch, CURLOPT_POSTFIELDS, post_body);
                curl_easy_setopt(ch, CURLOPT_POSTFIELDSIZE, (long)strlen(post_body));
                free(post_body);
            }
            curl_easy_setopt(ch, CURLOPT_CUSTOMREQUEST, t->method);
        } else curl_easy_setopt(ch, CURLOPT_HTTPGET, 1L);

        mem_t m = {0};
        curl_easy_setopt(ch, CURLOPT_WRITEDATA, &m);
        curl_easy_setopt(ch, CURLOPT_WRITEFUNCTION, write_cb);

        CURLcode rc = curl_easy_perform(ch);
        if (rc != CURLE_OK) fprintf(stderr, "[CURL] %s\n", curl_easy_strerror(rc));

        long code = 0;
        curl_easy_getinfo(ch, CURLINFO_RESPONSE_CODE, &code);

        printf("\033[1;33m[HTTP]\033[0m %s %s -> %ld\n", t->method, url, code);
        set_pm_response(ctx, code, m.data ? m.data : "");

        if (t->test_js && t->test_js[0]) {
            printf("\033[1;34m[DEBUG] Test JS:\033[0m\n%s\n", t->test_js);
            char *prep = preprocess_js(t->test_js);
            if (!prep) {
                printf("[TEST-RUNTIME-ERR] %s : failed to preprocess script\n", t->name);
            } else {
                if (duk_peval_string(ctx, prep) != 0) {
                    printf("\033[1;31m[TEST-RUNTIME-ERR]\033[0m %s : %s\n", t->name, duk_safe_to_string(ctx, -1));
                    duk_pop(ctx);
                } else duk_pop(ctx);
                free(prep);
            }
        }

        duk_push_global_stash(ctx);
        duk_get_prop_string(ctx, -1, "tests");
        if (duk_is_array(ctx, -1)) {
            duk_uarridx_t len = duk_get_length(ctx, -1);
            for (duk_uarridx_t j = 0; j < len; j++) {
                duk_get_prop_index(ctx, -1, j);
                duk_get_prop_string(ctx, -1, "name"); const char *tname = duk_is_string(ctx, -1) ? duk_get_string(ctx, -1) : "(unnamed)"; duk_pop(ctx);
                duk_get_prop_string(ctx, -1, "passed"); int passed = duk_get_boolean(ctx, -1); duk_pop(ctx);
                duk_get_prop_string(ctx, -1, "message"); const char *msg = duk_is_string(ctx, -1) ? duk_get_string(ctx, -1) : ""; duk_pop(ctx);

                if (passed)
                    printf("\033[1;32m[TEST]\033[0m %s : %s -> PASS\n", t->name, tname);
                else
                    printf("\033[1;31m[TEST]\033[0m %s : %s -> FAIL\n", t->name, tname);
                if (msg && strlen(msg)) printf("  \033[1;33mMessage:\033[0m %s\n", msg);
                db_add_result(t->name, tname, passed, msg);

                duk_pop(ctx);
            }
        }
        duk_pop_2(ctx);

        duk_push_global_stash(ctx);
        duk_push_array(ctx);
        duk_put_prop_string(ctx, -2, "tests");
        duk_pop(ctx);

        if (url) free(url);
        if (headers) curl_slist_free_all(headers);
        free(m.data);

        duk_destroy_heap(ctx);

        printf("\033[1;36m[DONE]\033[0m %s\n\n", t->name);
    }

    curl_easy_cleanup(ch);
}
