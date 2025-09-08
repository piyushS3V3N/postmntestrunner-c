#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sqlite3.h"

static sqlite3 *db = NULL;

static void open_db(const char *path) {
    if (sqlite3_open(path, &db) != SQLITE_OK) {
        fprintf(stderr, "Cannot open DB: %s\n", sqlite3_errmsg(db));
        exit(1);
    }
}

static void close_db() {
    if (db) sqlite3_close(db);
}

/* Print summary per run */
static void print_summary() {
    const char *sql = "SELECT run_id, run_time, total_tests, total_pass, total_fail FROM runs ORDER BY run_id;";
    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        fprintf(stderr, "Query error: %s\n", sqlite3_errmsg(db));
        return;
    }
    printf("RunID | Time                | Total | Pass | Fail\n");
    printf("-------------------------------------------------\n");
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        int run_id = sqlite3_column_int(stmt, 0);
        const char *time = (const char*)sqlite3_column_text(stmt, 1);
        int total = sqlite3_column_int(stmt, 2);
        int pass = sqlite3_column_int(stmt, 3);
        int fail = sqlite3_column_int(stmt, 4);
        printf("%5d | %-19s | %5d | %4d | %4d\n", run_id, time, total, pass, fail);
    }
    sqlite3_finalize(stmt);
}

/* Print failure details */
static void print_failures() {
    const char *sql = "SELECT run_id, request_name, test_name, message FROM results WHERE status='FAIL' ORDER BY run_id;";
    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        fprintf(stderr, "Query error: %s\n", sqlite3_errmsg(db));
        return;
    }
    printf("\nFailures:\n");
    printf("RunID | Request          | Test             | Message\n");
    printf("-----------------------------------------------------------\n");
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        int run_id = sqlite3_column_int(stmt, 0);
        const char *req = (const char*)sqlite3_column_text(stmt, 1);
        const char *test = (const char*)sqlite3_column_text(stmt, 2);
        const char *msg = (const char*)sqlite3_column_text(stmt, 3);
        printf("%5d | %-15s | %-16s | %s\n", run_id, req, test, msg ? msg : "");
    }
    sqlite3_finalize(stmt);
}

/* Export results to CSV */
static void export_csv(const char *filename) {
    FILE *f = fopen(filename, "w");
    if (!f) { fprintf(stderr, "Cannot write to %s\n", filename); return; }

    const char *sql = "SELECT run_id, request_name, test_name, status, message FROM results ORDER BY run_id;";
    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        fprintf(stderr, "Query error: %s\n", sqlite3_errmsg(db));
        fclose(f);
        return;
    }

    fprintf(f, "run_id,request_name,test_name,status,message\n");
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        int run_id = sqlite3_column_int(stmt, 0);
        const char *req = (const char*)sqlite3_column_text(stmt, 1);
        const char *test = (const char*)sqlite3_column_text(stmt, 2);
        const char *status = (const char*)sqlite3_column_text(stmt, 3);
        const char *msg = (const char*)sqlite3_column_text(stmt, 4);
        fprintf(f, "%d,%s,%s,%s,%s\n", run_id, req, test, status, msg ? msg : "");
    }

    sqlite3_finalize(stmt);
    fclose(f);
    printf("Exported CSV to %s\n", filename);
}

int main(int argc, char **argv) {
    if (argc < 2) {
        printf("Usage: %s results.db [--summary] [--failures] [--csv file]\n", argv[0]);
        return 1;
    }

    open_db(argv[1]);

    int i = 2;
    while (i < argc) {
        if (strcmp(argv[i], "--summary") == 0) {
            print_summary();
        } else if (strcmp(argv[i], "--failures") == 0) {
            print_failures();
        } else if (strcmp(argv[i], "--csv") == 0 && i+1 < argc) {
            export_csv(argv[i+1]);
            i++;
        }
        i++;
    }

    close_db();
    return 0;
}
