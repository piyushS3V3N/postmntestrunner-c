#ifndef TASK_HELPERS_H
#define TASK_HELPERS_H

#include <stddef.h>

typedef struct {
    char *name;
    char *method;
    char *url_raw;
    char *prereq_js;
    char *test_js;
    char *body;
    char **headers;
    int header_count;
} task_t;

extern task_t *tasks;
extern int task_count_var;
extern int task_capacity;
int task_count(void);
void add_task(task_t *t);
void free_tasks();

// Modular API
void task_load_collection(const char *path);
void task_execute_all();
void task_free_all();

#endif // TASK_HELPERS_H
