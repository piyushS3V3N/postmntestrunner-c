#include "db.h"
#include <stdio.h>
#include <time.h>
#include <sqlite3.h>
#include <pthread.h>
#include <stdlib.h>
sqlite3 *g_db = NULL;
int g_run_id = 0;
pthread_mutex_t db_mu = PTHREAD_MUTEX_INITIALIZER;

void db_init(const char *path) {
    // Ensure parent dir exists
    // ...existing code for ensure_parent_dir if needed...
    if (sqlite3_open(path, &g_db) != SQLITE_OK) {
        fprintf(stderr, "Failed to open DB: %s\n", path);
        exit(1);
    }
}

void db_start_run() {
    time_t t = time(NULL);
    char buf[64]; strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", localtime(&t));
    char *sql = sqlite3_mprintf("INSERT INTO runs(run_time,total_tests,total_pass,total_fail) VALUES('%q',0,0,0);", buf);
    sqlite3_exec(g_db, sql, 0,0,0);
    sqlite3_free(sql);
    g_run_id = (int)sqlite3_last_insert_rowid(g_db);
}

void db_add_result(const char *request, const char *test, int passed, const char *msg) {
    pthread_mutex_lock(&db_mu);
    char *escmsg = msg ? sqlite3_mprintf("%q", msg) : sqlite3_mprintf("%q", "");
    char *sql = sqlite3_mprintf("INSERT INTO results(run_id, request_name, test_name, status, message) VALUES(%d, '%q', '%q', '%q', '%q');",
                                g_run_id, request ? request : "", test ? test : "", (passed ? "PASS" : "FAIL"), escmsg);
    sqlite3_exec(g_db, sql, 0,0,0);
    sqlite3_free(escmsg);
    sqlite3_free(sql);
    pthread_mutex_unlock(&db_mu);
}

void db_finish_run(int total, int pass, int fail) {
    char *sql = sqlite3_mprintf("UPDATE runs SET total_tests=%d, total_pass=%d, total_fail=%d WHERE run_id=%d;", total, pass, fail, g_run_id);
    sqlite3_exec(g_db, sql, 0,0,0);
    sqlite3_free(sql);
}
// Modular API implementations
void db_begin_transaction() {
    sqlite3_exec(g_db, "BEGIN TRANSACTION;", 0, 0, 0);
}

void db_end_transaction() {
    sqlite3_exec(g_db, "END TRANSACTION;", 0, 0, 0);
}

void db_get_summary(int *total, int *passed, int *failed) {
    *total = 0; *passed = 0; *failed = 0;
    sqlite3_stmt *stmt;
    sqlite3_prepare_v2(g_db, "SELECT COUNT(*) FROM results WHERE run_id=?;", -1, &stmt, NULL);
    sqlite3_bind_int(stmt, 1, g_run_id);
    if (sqlite3_step(stmt) == SQLITE_ROW) *total = sqlite3_column_int(stmt, 0);
    sqlite3_finalize(stmt);
    sqlite3_prepare_v2(g_db, "SELECT COUNT(*) FROM results WHERE run_id=? AND status='PASS';", -1, &stmt, NULL);
    sqlite3_bind_int(stmt, 1, g_run_id);
    if (sqlite3_step(stmt) == SQLITE_ROW) *passed = sqlite3_column_int(stmt, 0);
    sqlite3_finalize(stmt);
    *failed = *total - *passed;
}

void db_close() {
    sqlite3_close(g_db);
}
