#ifndef JS_H
#define JS_H
#include "duktape.h"

/* create and return a new duktape context with pm.* bindings */
duk_context* js_create_context();

/* destroy */
void js_free_context(duk_context *ctx);

/* run code in ctx; if error returns nonzero and err_out (must be freeable) will be filled */
int js_run_script(duk_context *ctx, const char *code, char **err_out);

/* helper: set pm.response object in ctx with status & body */
void js_set_response(duk_context *ctx, long status, const char *body);


// Modular API
void env_load_file(const char *path);
void env_free_all();
const char *env_get(const char *key);
void env_set(const char *key, const char *value);
char *interpolate(const char *input);
char *read_file(const char *path);
#endif
