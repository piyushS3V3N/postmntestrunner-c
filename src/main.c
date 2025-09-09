
#define DB_PATH "results.db"
#include <stdio.h>
#include <string.h>
#include <curl/curl.h>
#include "db.h"
#include "task.h"
#include "js.h"

int main(int argc, char **argv) {
    const char *collection = NULL;
    const char *envfile = NULL;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--collection") == 0 && i + 1 < argc) collection = argv[++i];
        else if (strcmp(argv[i], "--env") == 0 && i + 1 < argc) envfile = argv[++i];
    }
    if (!collection || !envfile) {
        fprintf(stderr, "Usage: %s --collection <file> --env <file> [other options]\n", argv[0]);
        return 1;
    }

    printf("\033[1;35m=== POSTMAN RUNNER (SEQUENTIAL MODE) ===\033[0m\n");

    // init curl
    curl_global_init(CURL_GLOBAL_ALL);

    // init DB and begin transaction to speed inserts
    db_init(DB_PATH);
    db_start_run();
    db_begin_transaction();

    // load env
    printf("\033[1;33mLoading environment from:\033[0m %s\n", envfile);
    env_load_file(envfile);

    // parse collection and build task array
    printf("\033[1;33mLoading collection from:\033[0m %s\n", collection);
    task_load_collection(collection);

    int n_tasks = task_count();
    printf("\033[1;36mFound %d requests to execute sequentially.\033[0m\n\n", n_tasks);

    // execute all tasks in order
    task_execute_all();

    // commit DB
    db_end_transaction();

    // compute summary
    int total = 0, passed = 0, failed = 0;
    db_get_summary(&total, &passed, &failed);

    db_finish_run(total, passed, failed);
    // Free all dynamically allocated members of each task
    task_free_all();

    // cleanup
    env_free_all();
    db_close();
    curl_global_cleanup();
    printf("\033[1;35m=== SUMMARY ===\033[0m\nTotal tests: %d | \033[1;32mPassed: %d\033[0m | \033[1;31mFailed: %d\033[0m\n", total, passed, failed);
    printf("\033[1;33mResults saved to:\033[0m %s\n", DB_PATH);
    return failed > 0 ? 1 : 0;
}