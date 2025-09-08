// pmrunner_fast.c - Fixed for sequential execution
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include <pthread.h>
#include <curl/curl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <libgen.h>

#include "cJSON.h"
#include "duktape.h"
#include "sqlite3.h"

/*
 Single-file high-performance Postman runner (MVP) - SEQUENTIAL VERSION
 - Parses postman collection JSON + env JSON
 - Runs prerquest scripts and test scripts (Duktape per worker)
 - Executes HTTP requests in SEQUENTIAL ORDER (no parallel execution)
 - Writes test results into SQLite within a single transaction (fast)
 - Verbose live printing
*/

// ---------- Config ----------
static const char *DB_PATH = "build/results.db";
static int CURL_TIMEOUT_SECS = 15;

// ---------- Env map (shared) ----------
typedef struct kv { char *k,*v; struct kv *next; } kv_t;
static kv_t *env_head = NULL;
static pthread_mutex_t env_mu = PTHREAD_MUTEX_INITIALIZER;

static void env_set(const char *k, const char *v){
    pthread_mutex_lock(&env_mu);
    for(kv_t *p=env_head;p;p=p->next){
        if(strcmp(p->k,k)==0){ free(p->v); p->v = strdup(v); pthread_mutex_unlock(&env_mu); return; }
    }
    kv_t *n = malloc(sizeof(kv_t));
    n->k = strdup(k); n->v = strdup(v); n->next = env_head; env_head = n;
    pthread_mutex_unlock(&env_mu);
}
static const char* env_get(const char *k){
    pthread_mutex_lock(&env_mu);
    for(kv_t *p=env_head;p;p=p->next) if(strcmp(p->k,k)==0){ const char *ret = p->v; pthread_mutex_unlock(&env_mu); return ret; }
    pthread_mutex_unlock(&env_mu);
    return NULL;
}
static void env_free_all(){
    pthread_mutex_lock(&env_mu);
    kv_t *p = env_head;
    while(p){ kv_t *n = p->next; free(p->k); free(p->v); free(p); p=n; }
    env_head = NULL;
    pthread_mutex_unlock(&env_mu);
}

// ---------- Simple file reader ----------
static char *read_file(const char *path){
    FILE *f = fopen(path,"rb"); if(!f) return NULL;
    fseek(f,0,SEEK_END); long sz = ftell(f); fseek(f,0,SEEK_SET);
    char *buf = malloc(sz+1); fread(buf,1,sz,f); buf[sz]=0; fclose(f); return buf;
}

// ---------- Interpolate {{var}} using env map ----------
static char *interpolate(const char *in){
    if(!in) return strdup("");
    size_t cap = strlen(in)+1;
    char *out = malloc(cap);
    size_t o=0;
    for(size_t i=0; in[i]; ){
        if(in[i]=='{' && in[i+1]=='{'){
            size_t j=i+2; while(in[j] && !(in[j]=='}' && in[j+1]=='}')) j++;
            if(!in[j]) { // unmatched
                if(o+1>cap){ cap*=2; out=realloc(out,cap); }
                out[o++]=in[i++]; continue;
            }
            size_t klen = j-(i+2);
            char *key = malloc(klen+1); memcpy(key, in+i+2, klen); key[klen]=0;
            // trim
            char *s=key; while(*s && isspace((unsigned char)*s)) s++;
            char *e = key + strlen(key)-1; while(e> s && isspace((unsigned char)*e)) *e-- = 0;
            const char *val = env_get(s);
            if(!val) val = "";
            size_t vlen = strlen(val);
            if(o + vlen + 1 > cap){ cap = (o + vlen + 1) * 2; out = realloc(out, cap); }
            memcpy(out + o, val, vlen); o += vlen;
            free(key);
            i = j + 2;
        } else {
            if(o + 2 > cap){ cap *= 2; out = realloc(out, cap); }
            out[o++] = in[i++];
        }
    }
    out[o]=0;
    return out;
}

// ---------- CURL response sink ----------
typedef struct { char *data; size_t size; } mem_t;
static size_t write_cb(void *ptr, size_t size, size_t nmemb, void *userdata){
    size_t realsz = size * nmemb;
    mem_t *m = (mem_t*)userdata;
    m->data = realloc(m->data, m->size + realsz + 1);
    memcpy(m->data + m->size, ptr, realsz);
    m->size += realsz;
    m->data[m->size]=0;
    return realsz;
}

// ---------- SQLite helpers ----------
static sqlite3 *g_db = NULL;
static int g_run_id = 0;
static pthread_mutex_t db_mu = PTHREAD_MUTEX_INITIALIZER;

static void ensure_parent_dir(const char *path){
    char *dup = strdup(path);
    char *dir = dirname(dup);
    if(strcmp(dir,".")==0){ free(dup); return; }
    char accum[4096] = {0};
    const char *p = dir;
    if(*p=='/'){ strcat(accum,"/"); p++; }
    while(*p){
        const char *seg = strchr(p,'/');
        size_t len = seg ? (size_t)(seg - p) : strlen(p);
        if(strlen(accum)+len+2 >= sizeof(accum)) break;
        if(accum[0] != '\0' && strcmp(accum,"/")!=0) strcat(accum,"/");
        strncat(accum, p, len);
        struct stat st;
        if(stat(accum,&st)!=0){
            if(mkdir(accum,0755)!=0 && errno!=EEXIST){ /* ignore error */ }
        }
        if(!seg) break;
        p = seg + 1;
    }
    free(dup);
}

static void db_init(const char *path){
    ensure_parent_dir(path);
    int rc = sqlite3_open(path, &g_db);
    if(rc != SQLITE_OK){
        fprintf(stderr,"sqlite open error: %s\n", sqlite3_errmsg(g_db));
        if(g_db){ sqlite3_close(g_db); g_db = NULL; }
        exit(1);
    }
    const char *s1 = "CREATE TABLE IF NOT EXISTS runs(run_id INTEGER PRIMARY KEY AUTOINCREMENT, run_time TEXT, total_tests INT, total_pass INT, total_fail INT);";
    const char *s2 = "CREATE TABLE IF NOT EXISTS results(result_id INTEGER PRIMARY KEY AUTOINCREMENT, run_id INT, request_name TEXT, test_name TEXT, status TEXT, message TEXT, FOREIGN KEY(run_id) REFERENCES runs(run_id));";
    char *err = NULL;
    sqlite3_exec(g_db, s1, 0,0, &err); if(err){ fprintf(stderr,"schema1 error: %s\n",err); sqlite3_free(err); err=NULL; }
    sqlite3_exec(g_db, s2, 0,0, &err); if(err){ fprintf(stderr,"schema2 error: %s\n",err); sqlite3_free(err); err=NULL; }
}

static void db_start_run(){
    time_t t = time(NULL);
    char buf[64]; strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", localtime(&t));
    char *sql = sqlite3_mprintf("INSERT INTO runs(run_time,total_tests,total_pass,total_fail) VALUES('%q',0,0,0);", buf);
    sqlite3_exec(g_db, sql, 0,0,0);
    sqlite3_free(sql);
    g_run_id = (int)sqlite3_last_insert_rowid(g_db);
}

static void db_add_result(const char *request, const char *test, int passed, const char *msg){
    pthread_mutex_lock(&db_mu);
    char *escmsg = msg ? sqlite3_mprintf("%q", msg) : sqlite3_mprintf("%q", "");
    char *sql = sqlite3_mprintf("INSERT INTO results(run_id, request_name, test_name, status, message) VALUES(%d, '%q', '%q', '%q', '%q');",
                                g_run_id, request ? request : "", test ? test : "", (passed ? "PASS" : "FAIL"), escmsg);
    sqlite3_exec(g_db, sql, 0,0,0);
    sqlite3_free(escmsg);
    sqlite3_free(sql);
    pthread_mutex_unlock(&db_mu);
}

static void db_finish_run(int total, int pass, int fail){
    char *sql = sqlite3_mprintf("UPDATE runs SET total_tests=%d, total_pass=%d, total_fail=%d WHERE run_id=%d;", total, pass, fail, g_run_id);
    sqlite3_exec(g_db, sql, 0,0,0);
    sqlite3_free(sql);
}

// ---------- Task model ----------
typedef struct {
    char *name;
    char *method;
    char *url_raw;
    char *prereq_js; // nullable
    char *test_js;   // nullable
    char *body; // nullable
    char **headers; // array of "key: value" strings
    int header_count;
} task_t;

// Sequential task array (no queue needed)
static task_t *tasks = NULL;
static int task_count = 0;
static int task_capacity = 0;

static void add_task(task_t *t){
    if(task_count >= task_capacity){
        task_capacity = task_capacity ? task_capacity * 2 : 16;
        tasks = realloc(tasks, task_capacity * sizeof(task_t));
    }
    tasks[task_count++] = *t;
}

// ---------- Duktape bindings ----------
static duk_ret_t duk_pm_env_get(duk_context *ctx){
    const char *k = duk_require_string(ctx, 0);
    const char *v = env_get(k);
    if(v) duk_push_string(ctx, v);
    else duk_push_undefined(ctx);
    return 1;
}
static duk_ret_t duk_pm_env_set(duk_context *ctx){
    const char *k = duk_require_string(ctx, 0);
    const char *v = duk_require_string(ctx, 1);
    env_set(k, v);
    return 0;
}
static duk_ret_t duk_pm_test(duk_context *ctx){
    const char *name = duk_require_string(ctx, 0);
    if(!duk_is_function(ctx, 1)){
        // push into stash.tests array an object { name, passed:false, message: "not a function" }
        duk_push_global_stash(ctx);
        duk_get_prop_string(ctx, -1, "tests");
        if(!duk_is_array(ctx, -1)){ duk_pop(ctx); duk_push_array(ctx); duk_put_prop_string(ctx, -2, "tests"); duk_get_prop_string(ctx, -1, "tests"); }
        duk_push_object(ctx);
        duk_push_string(ctx, name); duk_put_prop_string(ctx, -2, "name");
        duk_push_boolean(ctx, 0); duk_put_prop_string(ctx, -2, "passed");
        duk_push_string(ctx, "test callback not a function"); duk_put_prop_string(ctx, -2, "message");
        duk_put_prop_index(ctx, -2, (duk_uarridx_t)duk_get_length(ctx, -2));
        duk_pop_2(ctx);
        return 0;
    }
    duk_dup(ctx, 1);
    if(duk_pcall(ctx, 0) != 0){
        const char *err = duk_safe_to_string(ctx, -1);
        duk_push_global_stash(ctx);
        duk_get_prop_string(ctx, -1, "tests");
        if(!duk_is_array(ctx, -1)){ duk_pop(ctx); duk_push_array(ctx); duk_put_prop_string(ctx, -2, "tests"); duk_get_prop_string(ctx, -1, "tests"); }
        duk_push_object(ctx);
        duk_push_string(ctx, name); duk_put_prop_string(ctx, -2, "name");
        duk_push_boolean(ctx, 0); duk_put_prop_string(ctx, -2, "passed");
        duk_push_string(ctx, err); duk_put_prop_string(ctx, -2, "message");
        duk_put_prop_index(ctx, -2, (duk_uarridx_t)duk_get_length(ctx, -2));
        duk_pop_2(ctx);
        duk_pop(ctx);
        return 0;
    }
    // success
    duk_push_global_stash(ctx);
    duk_get_prop_string(ctx, -1, "tests");
    if(!duk_is_array(ctx, -1)){ duk_pop(ctx); duk_push_array(ctx); duk_put_prop_string(ctx, -2, "tests"); duk_get_prop_string(ctx, -1, "tests"); }
    duk_push_object(ctx);
    duk_push_string(ctx, name); duk_put_prop_string(ctx, -2, "name");
    duk_push_boolean(ctx, 1); duk_put_prop_string(ctx, -2, "passed");
    duk_put_prop_index(ctx, -2, (duk_uarridx_t)duk_get_length(ctx, -2));
    duk_pop_2(ctx);
    return 0;
}

// attach pm to ctx
static void setup_pm(duk_context *ctx){
    // Create global pm object if missing
    duk_push_global_object(ctx);
    duk_get_prop_string(ctx, -1, "pm");
    if(!duk_is_object(ctx,-1)){
        duk_pop(ctx);
        duk_push_object(ctx);
        duk_put_prop_string(ctx, -2, "pm");
        duk_get_prop_string(ctx, -1, "pm");
    }

    // pm.environment
    duk_push_object(ctx);
    duk_push_c_function(ctx, duk_pm_env_get, 1);
    duk_put_prop_string(ctx, -2, "get");
    duk_push_c_function(ctx, duk_pm_env_set, 2);
    duk_put_prop_string(ctx, -2, "set");
    duk_put_prop_string(ctx, -2, "environment");

    // pm.test(name, fn)
    duk_push_c_function(ctx, duk_pm_test, 2);
    duk_put_prop_string(ctx, -2, "test");

    // stash array for tests
    duk_push_global_stash(ctx);
    duk_push_array(ctx);
    duk_put_prop_string(ctx, -2, "tests");
    duk_pop(ctx);

    // postman alias for backward compatibility
    duk_get_global_string(ctx, "pm");
    duk_put_global_string(ctx, "postman");

    duk_pop(ctx); // pop global object
}

// helper: set pm.response in ctx
static void set_pm_response(duk_context *ctx, long status, const char *body){
    duk_push_global_object(ctx);
    duk_get_prop_string(ctx, -1, "pm");
    if(!duk_is_object(ctx,-1)){
        duk_pop(ctx);
        duk_push_object(ctx);
        duk_dup(ctx, -1);              // duplicate object
        duk_put_prop_string(ctx, -2, "pm"); // global.pm = object
    }

    // now stack[-1] = pm object
    duk_push_object(ctx);
    duk_push_int(ctx, (int)status); duk_put_prop_string(ctx, -2, "code");
    duk_push_int(ctx, (int)status); duk_put_prop_string(ctx, -2, "status"); // optional for compatibility
    duk_push_string(ctx, body ? body : ""); duk_put_prop_string(ctx, -2, "body");

    duk_put_prop_string(ctx, -2, "response"); // pm.response = {...}
    duk_pop_2(ctx); // pop pm and global
}

// helper: url_encode 
static char *prepare_url(CURL *ch, const char *url_raw){
    if(!url_raw) return strdup("");

    char *interpolated = interpolate(url_raw);  // replace {{vars}}

    char *qmark = strchr(interpolated, '?');
    char final_url[4096] = {0};

    if(qmark){
        *qmark = 0;               // split base and query
        const char *base = interpolated;
        const char *query = qmark + 1;
        char encoded_query[2048] = {0};

        char *qcopy = strdup(query);
        char *tok = strtok(qcopy, "&");
        while(tok){
            char *eq = strchr(tok, '=');
            if(eq){
                *eq = 0;
                char *key = tok;
                char *val = eq + 1;
                char *enc_val = curl_easy_escape(ch, val, 0);
                if(strlen(encoded_query) > 0) strcat(encoded_query, "&");
                strcat(encoded_query, key);
                strcat(encoded_query, "=");
                strcat(encoded_query, enc_val);
                curl_free(enc_val);
            } else {
                if(strlen(encoded_query) > 0) strcat(encoded_query, "&");
                strcat(encoded_query, tok);
            }
            tok = strtok(NULL, "&");
        }
        free(qcopy);
        snprintf(final_url, sizeof(final_url), "%s?%s", base, encoded_query);
    } else {
        strncpy(final_url, interpolated, sizeof(final_url)-1);
        final_url[sizeof(final_url)-1] = 0;
    }

    free(interpolated);
    return strdup(final_url);
}

// ---------- Sequential Executor ----------
static void execute_tasks_sequentially(){
    duk_context *ctx = duk_create_heap_default();
    if(!ctx){ fprintf(stderr,"[EXECUTOR] failed to create duktape heap\n"); return; }
    setup_pm(ctx);

    CURL *ch = curl_easy_init();
    curl_easy_setopt(ch, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(ch, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(ch, CURLOPT_TIMEOUT, CURL_TIMEOUT_SECS);
    curl_easy_setopt(ch, CURLOPT_TCP_KEEPALIVE, 1L);
    curl_easy_setopt(ch, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(ch, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(ch, CURLOPT_USERAGENT, "pmrunner-fast/1.0");

    for(int i=0;i<task_count;i++){
        task_t *t = &tasks[i];
        printf("[START] %s (%d/%d)\n", t->name, i+1, task_count);

        // run prereq script
        if(t->prereq_js && t->prereq_js[0]){
            if(duk_peval_string(ctx, t->prereq_js)!=0){
                printf("[PREREQ-ERR] %s : %s\n", t->name, duk_safe_to_string(ctx,-1));
                duk_pop(ctx);
            } else duk_pop(ctx);
        }

        char *url = prepare_url(ch, t->url_raw);

        curl_easy_reset(ch);
        curl_easy_setopt(ch, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(ch, CURLOPT_WRITEFUNCTION, write_cb);
        curl_easy_setopt(ch, CURLOPT_TIMEOUT, CURL_TIMEOUT_SECS);
        curl_easy_setopt(ch, CURLOPT_TCP_KEEPALIVE, 1L);
        curl_easy_setopt(ch, CURLOPT_SSL_VERIFYPEER, 0L);
        curl_easy_setopt(ch, CURLOPT_SSL_VERIFYHOST, 0L);
        curl_easy_setopt(ch, CURLOPT_USERAGENT, "pmrunner-fast/1.0");
        curl_easy_setopt(ch, CURLOPT_URL, url);

        // setup headers
        struct curl_slist *headers = NULL;
        for(int h=0; h<t->header_count; h++){
            char *hdr = interpolate(t->headers[h]);
            headers = curl_slist_append(headers, hdr);
            free(hdr);
        }
        if(headers) curl_easy_setopt(ch, CURLOPT_HTTPHEADER, headers);

        // body
        char *post_body = NULL;
        if(strcasecmp(t->method,"POST")==0 || strcasecmp(t->method,"PUT")==0){
            if(t->body && t->body[0]){
                post_body = interpolate(t->body);
                curl_easy_setopt(ch, CURLOPT_POSTFIELDS, post_body);
                curl_easy_setopt(ch, CURLOPT_POSTFIELDSIZE, (long)strlen(post_body));
            }
            curl_easy_setopt(ch, CURLOPT_CUSTOMREQUEST, t->method);
        } else curl_easy_setopt(ch, CURLOPT_HTTPGET, 1L);

        mem_t m = {0};
        curl_easy_setopt(ch, CURLOPT_WRITEDATA, &m);

        CURLcode rc = curl_easy_perform(ch);
        if(rc != CURLE_OK) fprintf(stderr,"[CURL] %s\n", curl_easy_strerror(rc));

        long code = 0;
        curl_easy_getinfo(ch, CURLINFO_RESPONSE_CODE, &code);

        printf("[HTTP] %s %s -> %ld\n", t->method, url, code);
        set_pm_response(ctx, code, m.data ? m.data : "");

        if(t->test_js && t->test_js[0]){
            if(duk_peval_string(ctx, t->test_js)!=0){
                printf("[TEST-RUNTIME-ERR] %s : %s\n", t->name, duk_safe_to_string(ctx,-1));
                duk_pop(ctx);
            } else duk_pop(ctx);
        }

        // read tests array
        duk_push_global_stash(ctx);
        duk_get_prop_string(ctx, -1, "tests");
        if(duk_is_array(ctx,-1)){
            duk_uarridx_t len = duk_get_length(ctx,-1);
            for(duk_uarridx_t j=0;j<len;j++){
                duk_get_prop_index(ctx,-1,j);
                duk_get_prop_string(ctx,-1,"name"); const char *tname = duk_is_string(ctx,-1)?duk_get_string(ctx,-1):"(unnamed)"; duk_pop(ctx);
                duk_get_prop_string(ctx,-1,"passed"); int passed = duk_get_boolean(ctx,-1); duk_pop(ctx);
                duk_get_prop_string(ctx,-1,"message"); const char *msg = duk_is_string(ctx,-1)?duk_get_string(ctx,-1):""; duk_pop(ctx);

                printf("[TEST] %s : %s -> %s\n", t->name, tname, passed?"PASS":"FAIL");
                if(msg && strlen(msg)) printf("  Message: %s\n", msg);
                db_add_result(t->name,tname,passed,msg);

                duk_pop(ctx);
            }
        }
        duk_pop_2(ctx);

        // clear tests array
        duk_push_global_stash(ctx);
        duk_push_array(ctx);
        duk_put_prop_string(ctx,-2,"tests");
        duk_pop(ctx);

        if(url) free(url);
        if(post_body) free(post_body);
        if(headers) curl_slist_free_all(headers);
        if(m.data) free(m.data);

        printf("[DONE] %s\n\n", t->name);
    }

    curl_easy_cleanup(ch);
    duk_destroy_heap(ctx);
}


// ---------- Parse functions ----------
static void load_env_file(const char *path){
    char *txt = read_file(path);
    if(!txt){ fprintf(stderr,"Cannot read env file %s\n", path); exit(1); }
    cJSON *root = cJSON_Parse(txt);
    if(!root){ fprintf(stderr,"Invalid env json\n"); free(txt); exit(1); }
    cJSON *vals = cJSON_GetObjectItem(root,"values");
    if(vals && cJSON_IsArray(vals)){
        cJSON *it;
        cJSON_ArrayForEach(it, vals){
            cJSON *k = cJSON_GetObjectItem(it,"key");
            cJSON *v = cJSON_GetObjectItem(it,"value");
            if(cJSON_IsString(k) && cJSON_IsString(v)) env_set(k->valuestring, v->valuestring);
        }
    } else {
        // fallback: top-level key->value
        cJSON *child = root->child;
        while(child){
            if(cJSON_IsString(child)) env_set(child->string, child->valuestring);
            child = child->next;
        }
    }
    cJSON_Delete(root);
    free(txt);
}

// Helper to parse headers from request
static void parse_headers(cJSON *req, task_t *t){
    cJSON *headers = cJSON_GetObjectItem(req, "header");
    if(headers && cJSON_IsArray(headers)){
        int count = cJSON_GetArraySize(headers);
        if(count > 0){
            t->headers = malloc(count * sizeof(char*));
            t->header_count = 0;
            cJSON *header;
            cJSON_ArrayForEach(header, headers){
                cJSON *key = cJSON_GetObjectItem(header, "key");
                cJSON *value = cJSON_GetObjectItem(header, "value");
                if(cJSON_IsString(key) && cJSON_IsString(value)){
                    size_t len = strlen(key->valuestring) + strlen(value->valuestring) + 3;
                    char *header_str = malloc(len);
                    snprintf(header_str, len, "%s: %s", key->valuestring, value->valuestring);
                    t->headers[t->header_count++] = header_str;
                }
            }
        }
    }
}

static void load_collection_and_build_tasks(const char *path){
    char *txt = read_file(path);
    if(!txt){ fprintf(stderr,"Cannot read collection %s\n", path); exit(1); }
    cJSON *root = cJSON_Parse(txt);
    if(!root){ fprintf(stderr,"Invalid collection json\n"); free(txt); exit(1); }
    cJSON *items = cJSON_GetObjectItem(root,"item");
    if(!items || !cJSON_IsArray(items)){ fprintf(stderr,"Collection missing item[]\n"); cJSON_Delete(root); free(txt); exit(1); }

    cJSON *it;
    cJSON_ArrayForEach(it, items){
        // handle folders having item[] inside
        cJSON *subitems = cJSON_GetObjectItem(it, "item");
        if(subitems && cJSON_IsArray(subitems)){
            cJSON *sub;
            cJSON_ArrayForEach(sub, subitems){
                // treat sub as request item
                cJSON *req = cJSON_GetObjectItem(sub, "request");
                if(!req) continue;
                task_t t = {0};
                cJSON *name = cJSON_GetObjectItem(sub,"name");
                t.name = strdup(cJSON_IsString(name) ? name->valuestring : "unnamed");
                cJSON *method = cJSON_GetObjectItem(req,"method");
                t.method = strdup(cJSON_IsString(method) ? method->valuestring : "GET");
                cJSON *url = cJSON_GetObjectItem(cJSON_GetObjectItem(req,"url"),"raw");
                t.url_raw = strdup(cJSON_IsString(url) ? url->valuestring : "");
                
                // parse headers
                parse_headers(req, &t);
                
                cJSON *body = cJSON_GetObjectItem(req, "body");
                if(body){
                    cJSON *raw = cJSON_GetObjectItem(body,"raw");
                    if(cJSON_IsString(raw)) t.body = strdup(raw->valuestring);
                }

                // events
                cJSON *events = cJSON_GetObjectItem(sub,"event");
                if(events && cJSON_IsArray(events)){
                    cJSON *ev;
                    cJSON_ArrayForEach(ev, events){
                        cJSON *listen = cJSON_GetObjectItem(ev,"listen");
                        cJSON *script = cJSON_GetObjectItem(ev,"script");
                        if(listen && cJSON_IsString(listen) && script){
                            cJSON *exec = cJSON_GetObjectItem(script,"exec");
                            if(exec && cJSON_IsArray(exec)){
                                size_t len = 0; cJSON *line;
                                cJSON_ArrayForEach(line, exec) len += strlen(line->valuestring) + 1;
                                char *buf = malloc(len+1); buf[0]=0;
                                cJSON_ArrayForEach(line, exec){ strcat(buf, line->valuestring); strcat(buf, "\n"); }
                                if(strcmp(listen->valuestring,"prerequest")==0) t.prereq_js = buf;
                                else if(strcmp(listen->valuestring,"test")==0) t.test_js = buf;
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
        cJSON *req = cJSON_GetObjectItem(it,"request");
        if(!req) continue;
        task_t t = {0};
        cJSON *name = cJSON_GetObjectItem(it,"name");
        t.name = strdup(cJSON_IsString(name) ? name->valuestring : "unnamed");
        cJSON *method = cJSON_GetObjectItem(req,"method");
        t.method = strdup(cJSON_IsString(method) ? method->valuestring : "GET");
        cJSON *url = cJSON_GetObjectItem(cJSON_GetObjectItem(req,"url"),"raw");
        t.url_raw = strdup(cJSON_IsString(url) ? url->valuestring : "");

        // parse headers
        parse_headers(req, &t);

        cJSON *body = cJSON_GetObjectItem(req, "body");
        if(body){
            cJSON *raw = cJSON_GetObjectItem(body,"raw");
            if(cJSON_IsString(raw)) t.body = strdup(raw->valuestring);
        }

        // events
        cJSON *events = cJSON_GetObjectItem(it,"event");
        if(events && cJSON_IsArray(events)){
            cJSON *ev;
            cJSON_ArrayForEach(ev, events){
                cJSON *listen = cJSON_GetObjectItem(ev,"listen");
                cJSON *script = cJSON_GetObjectItem(ev,"script");
                if(listen && cJSON_IsString(listen) && script){
                    cJSON *exec = cJSON_GetObjectItem(script,"exec");
                    if(exec && cJSON_IsArray(exec)){
                        size_t len = 0; cJSON *line;
                        cJSON_ArrayForEach(line, exec) len += strlen(line->valuestring) + 1;
                        char *buf = malloc(len+1); buf[0]=0;
                        cJSON_ArrayForEach(line, exec){ strcat(buf, line->valuestring); strcat(buf, "\n"); }
                        if(strcmp(listen->valuestring,"prerequest")==0) t.prereq_js = buf;
                        else if(strcmp(listen->valuestring,"test")==0) t.test_js = buf;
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

// ---------- main ----------
int main(int argc, char **argv){
    const char *collection = NULL;
    const char *envfile = NULL;
    
    for(int i=1;i<argc;i++){
        if(strcmp(argv[i],"--collection")==0 && i+1<argc) collection = argv[++i];
        else if(strcmp(argv[i],"--env")==0 && i+1<argc) envfile = argv[++i];
    }
    if(!collection || !envfile){ 
        fprintf(stderr,"Usage: %s --collection <file> --env <file>\n", argv[0]); 
        return 1; 
    }

    printf("=== POSTMAN RUNNER (SEQUENTIAL MODE) ===\n");
    
    // init curl
    curl_global_init(CURL_GLOBAL_ALL);

    // init DB and begin transaction to speed inserts
    db_init(DB_PATH);
    db_start_run();
    sqlite3_exec(g_db, "BEGIN TRANSACTION;", 0,0,0);

    // load env
    printf("Loading environment from: %s\n", envfile);
    load_env_file(envfile);

    // parse collection and build task array
    printf("Loading collection from: %s\n", collection);
    load_collection_and_build_tasks(collection);
    
    printf("Found %d requests to execute sequentially.\n\n", task_count);

    // execute all tasks in order
    execute_tasks_sequentially();

    // commit DB
    sqlite3_exec(g_db, "END TRANSACTION;", 0,0,0);

    // compute summary
    int total=0, passed=0, failed=0;
    {
        sqlite3_stmt *stmt;
        sqlite3_prepare_v2(g_db, "SELECT COUNT(*) FROM results WHERE run_id=?;", -1, &stmt, NULL);
        sqlite3_bind_int(stmt, 1, g_run_id);
        if(sqlite3_step(stmt)==SQLITE_ROW) total = sqlite3_column_int(stmt, 0);
        sqlite3_finalize(stmt);
        sqlite3_prepare_v2(g_db, "SELECT COUNT(*) FROM results WHERE run_id=? AND status='PASS';", -1, &stmt, NULL);
        sqlite3_bind_int(stmt, 1, g_run_id);
        if(sqlite3_step(stmt)==SQLITE_ROW) passed = sqlite3_column_int(stmt, 0);
        sqlite3_finalize(stmt);
        failed = total - passed;
    }

    db_finish_run(total, passed, failed);


    if(tasks) free(tasks);

    // cleanup
    env_free_all();
    sqlite3_close(g_db);
    curl_global_cleanup();

    printf("=== SUMMARY ===\nTotal tests: %d | Passed: %d | Failed: %d\n", total, passed, failed);
    printf("Results saved to: %s\n", DB_PATH);
    
    return failed > 0 ? 1 : 0; // exit with error code if any tests failed
}