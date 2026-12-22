#ifndef MINIOS_TASK_H
#define MINIOS_TASK_H

#include <sys/types.h>
#include <stddef.h>

#define MAX_TASKS 50
#define MAX_CMD_LEN 256
#define MAX_ARGS 32

typedef enum {
    TASK_NEW,
    TASK_READY,
    TASK_RUNNING,
    TASK_WAITING,
    TASK_COMPLETED,
    TASK_TERMINATED
} TaskState;

/* Task control block shared by CLI and worker pool. */
typedef struct {
    int task_id;
    char command[MAX_CMD_LEN];
    pid_t pid;
    pid_t parent_pid;
    TaskState state;
    int burst_time;          /* User-estimated seconds, not CPU time */
    int memory_size;         /* Requested KB, separate from actual heap usage */
    int is_background;       /* 0 = foreground, 1 = background */
    int exit_status;         /* Unix exit code; -1 while running */
    int worker_id;
    int internal_limit;
    int term_signal;         /* Signal number when killed; 0 otherwise */
} TaskPCB;

/* Read-only summary used by the optional terminal dashboard. */
typedef struct {
    size_t total;
    size_t ready;
    size_t running;
    size_t completed;
    size_t terminated;
} TaskStats;

void get_task_stats(TaskStats *stats);
int init_task_manager(void);
int submit_internal_sum(int limit);
void display_task_output(int task_id);
void display_worker_pool(void);
void wait_all_tasks(void);
int create_and_run_task(const char *cmd_str, int burst_time, int memory_size,
                        int is_background);
void update_background_tasks(void);
int terminate_task(int task_id);
void display_tasks_table(void);
void shutdown_task_manager(void);
const char *get_state_name(TaskState state);

#endif
