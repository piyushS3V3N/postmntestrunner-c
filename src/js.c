#include "js.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

/* pm.* bindings implemented here */
static duk_ret_t js_pm_env_get(duk_context *ctx) {
    /* we'll make the environment accessor call into C via a pointer set on the global stash */
    duk_push_global_stash(ctx);
    duk_get_prop_string(ctx, -1, "env_map_ptr");
    const char *(*get_fn)(const char *) = NULL;
    if (duk_is_pointer(ctx, -1)) {
        get_fn = (const char *(*)(const char *))duk_get_pointer(ctx, -1);
    }
    duk_pop_2(ctx);
    const char *k = duk_require_string(ctx, 0);
    if (get_fn) {
        const char *v = get_fn(k);
        if (v) duk_push_string(ctx, v);
        else duk_push_undefined(ctx);
    } else duk_push_undefined(ctx);
    return 1;
}
static duk_ret_t js_pm_env_set(duk_context *ctx) {
    duk_push_global_stash(ctx);
    void (*set_fn)(const char *, const char *) = NULL;
    duk_get_prop_string(ctx, -1, "env_set_ptr");
    if (duk_is_pointer(ctx, -1)) set_fn = (void (*)(const char *, const char *))duk_get_pointer(ctx, -1);
    duk_pop_2(ctx);
    const char *k = duk_require_string(ctx, 0);
    const char *v = duk_require_string(ctx, 1);
    if (set_fn) set_fn(k, v);
    return 0;
}

/* pm.test(name, fn) implementation: call fn(); if it throws, create fail result by throwing back via stash */
static duk_ret_t js_pm_test(duk_context *ctx) {
    const char *name = duk_require_string(ctx, 0);
    if (!duk_is_function(ctx, 1)) {
        /* record failure by pushing onto stash.tests array */
        duk_push_global_stash(ctx);
        duk_get_prop_string(ctx, -1, "tests");
        if (!duk_is_array(ctx, -1)) { duk_pop(ctx); duk_push_array(ctx); duk_dup_top(ctx); duk_put_prop_string(ctx, -2, "tests"); }
        /* create result object and push */
        duk_push_object(ctx);
        duk_push_string(ctx, name); duk_put_prop_string(ctx, -2, "name");
        duk_push_boolean(ctx, 0); duk_put_prop_string(ctx, -2, "passed");
        duk_push_string(ctx, "test callback not a function"); duk_put_prop_string(ctx, -2, "message");
        duk_put_prop_index(ctx, -2, duk_get_length(ctx, -2)); /* tests.push(obj) */
        duk_pop_2(ctx);
        return 0;
    }
    duk_dup(ctx, 1);
    if (duk_pcall(ctx, 0) != 0) {
        const char *err = duk_safe_to_string(ctx, -1);
        duk_push_global_stash(ctx);
        duk_get_prop_string(ctx, -1, "tests");
        if (!duk_is_array(ctx, -1)) { duk_pop(ctx); duk_push_array(ctx); duk_dup_top(ctx); duk_put_prop_string(ctx, -2, "tests"); }
        duk_push_object(ctx);
        duk_push_string(ctx, name); duk_put_prop_string(ctx, -2, "name");
        duk_push_boolean(ctx, 0); duk_put_prop_string(ctx, -2, "passed");
        duk_push_string(ctx, err); duk_put_prop_string(ctx, -2, "message");
        duk_put_prop_index(ctx, -2, duk_get_length(ctx, -2));
        duk_pop_2(ctx);
        duk_pop(ctx);
        return 0;
    }
    /* success: record pass */
    duk_push_global_stash(ctx);
    duk_get_prop_string(ctx, -1, "tests");
    if (!duk_is_array(ctx, -1)) { duk_pop(ctx); duk_push_array(ctx); duk_dup_top(ctx); duk_put_prop_string(ctx, -2, "tests"); }
    duk_push_object(ctx);
    duk_push_string(ctx, name); duk_put_prop_string(ctx, -2, "name");
    duk_push_boolean(ctx, 1); duk_put_prop_string(ctx, -2, "passed");
    duk_put_prop_index(ctx, -2, duk_get_length(ctx, -2));
    duk_pop_2(ctx);
    duk_pop(ctx);
    return 0;
}

duk_context* js_create_context() {
    duk_context *ctx = duk_create_heap_default();
    if (!ctx) return NULL;

    /* create pm object and environment hooks */
    duk_push_global_object(ctx);
    duk_push_object(ctx); // pm

    /* environment object */
    duk_push_object(ctx);
    duk_push_c_function(ctx, js_pm_env_get, 1); duk_put_prop_string(ctx, -2, "get");
    duk_push_c_function(ctx, js_pm_env_set, 2); duk_put_prop_string(ctx, -2, "set");
    duk_put_prop_string(ctx, -2, "environment");

    /* test */
    duk_push_c_function(ctx, js_pm_test, 2); duk_put_prop_string(ctx, -2, "test");

    duk_put_prop_string(ctx, -2, "pm");
    duk_pop(ctx);

    /* stash tests array pointer for results */
    duk_push_global_stash(ctx);
    duk_push_array(ctx);
    duk_put_prop_string(ctx, -2, "tests");
    duk_pop(ctx);

    return ctx;
}

void js_free_context(duk_context *ctx) {
    if (ctx) duk_destroy_heap(ctx);
}

int js_run_script(duk_context *ctx, const char *code, char **err_out) {
    if (!code || !ctx) return 0;
    if (duk_peval_string(ctx, code) != 0) {
        const char *e = duk_safe_to_string(ctx, -1);
        if (err_out) *err_out = strdup(e);
        duk_pop(ctx);
        return 1;
    }
    duk_pop(ctx);
    return 0;
}

void js_set_response(duk_context *ctx, long status, const char *body) {
    if (!ctx) return;
    duk_push_global_stash(ctx);
    /* ensure pm exists */
    duk_push_global_object(ctx);
    duk_get_prop_string(ctx, -1, "pm");
    if (!duk_is_object(ctx, -1)) {
        duk_pop(ctx); duk_push_object(ctx); duk_put_prop_string(ctx, -2, "pm");
        duk_get_prop_string(ctx, -1, "pm");
    }
    duk_pop(ctx); // pop global
    /* build response object on stack */
    duk_push_object(ctx);
    duk_push_int(ctx, (int)status); duk_put_prop_string(ctx, -2, "status");
    duk_push_string(ctx, body ? body : ""); duk_put_prop_string(ctx, -2, "body");
    /* attach to pm.response */
    duk_put_prop_string(ctx, -2, "response");
    duk_pop(ctx); // pop stash
}
