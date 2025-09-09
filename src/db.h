#ifndef DB_HELPERS_H
#define DB_HELPERS_H

#include <sqlite3.h>
#include <pthread.h>

extern sqlite3 *g_db;
extern int g_run_id;
extern pthread_mutex_t db_mu;

void db_init(const char *path);
void db_start_run();
void db_add_result(const char *request, const char *test, int passed, const char *msg);
void db_finish_run(int total, int pass, int fail);

// Modular API
void db_begin_transaction();
void db_end_transaction();
void db_get_summary(int *total, int *passed, int *failed);
void db_close();

#endif // DB_HELPERS_H
