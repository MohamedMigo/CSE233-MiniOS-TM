#define _POSIX_C_SOURCE 200809L
#include <ctype.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "task.h"
#include "ui.h"

// Store all tasks.
static TaskPCB tasks[MAX_TASKS];
// Count the registered tasks.
static size_t task_count = 0;

// Reset the task count.
void init_task_manager(void) { task_count = 0; }

// Count tasks by state.
void get_task_stats(TaskStats *stats) {
    if (!stats) return;
    // Clear the statistics before counting.
    memset(stats, 0, sizeof(*stats));
    stats->total = task_count;
    // Check the state of each task.
    for (size_t i = 0; i < task_count; ++i) {
        switch (tasks[i].state) {
            case TASK_RUNNING: ++stats->running; break;
            case TASK_COMPLETED: ++stats->completed; break;
            case TASK_TERMINATED: ++stats->terminated; break;
            default: break;
        }
    }
}

// Convert a task state to text.
const char *get_state_name(TaskState state) {
    switch (state) {
        case TASK_NEW: return "NEW";
        case TASK_READY: return "READY";
        case TASK_RUNNING: return "RUNNING";
        case TASK_WAITING: return "WAITING";
        case TASK_COMPLETED: return "COMPLETED";
        case TASK_TERMINATED: return "TERMINATED";
        default: return "UNKNOWN";
    }
}

/* No shell is used. Parse whitespace, quoted arguments and backslash escapes. */
static int parse_command(const char *input, char *storage, size_t storage_size,
                         char *argv[MAX_ARGS]) {
    // Track the number of arguments.
    size_t argc = 0;
    char *write = storage;
    char *end = storage + storage_size;
    const char *read = input;

    while (*read) {
        char quote = '\0';
        // Skip extra spaces.
        while (isspace((unsigned char)*read)) read++;
        if (!*read) break;
        // Leave room for the final NULL pointer.
        if (argc >= MAX_ARGS - 1) return -1;
        // Save the start of the next argument.
        argv[argc++] = write;
        while (*read && (quote || !isspace((unsigned char)*read))) {
            // Handle escaped characters.
            if (*read == '\\' && read[1] && quote != '\'') {
                read++;
                if (write >= end - 1) return -1;
                *write++ = *read++;
            // Handle quoted text.
            } else if (*read == '\'' || *read == '"') {
                if (!quote) quote = *read++;
                else if (quote == *read) { read++; quote = '\0'; }
                else {
                    if (write >= end - 1) return -1;
                    *write++ = *read++;
                }
            } else {
                if (write >= end - 1) return -1;
                *write++ = *read++;
            }
        }
        // Reject unfinished quotes or a full buffer.
        if (quote || write >= end) return -1;
        *write++ = '\0';
    }
    // End the argument list for execvp.
    argv[argc] = NULL;
    return (int)argc;
}

// Update the task after it ends.
static void set_final_state(TaskPCB *task, int status) {
    // Check for normal exit.
    if (WIFEXITED(status)) {
        // Get the normal exit code.
        task->exit_status = WEXITSTATUS(status);
        task->term_signal = 0;
        task->state = task->exit_status == 0 ? TASK_COMPLETED : TASK_TERMINATED;
    // Check for signal termination.
    } else if (WIFSIGNALED(status)) {
        // Get the signal that ended the child.
        task->term_signal = WTERMSIG(status);
        // Represent signal termination as an exit code.
        task->exit_status = 128 + task->term_signal;
        task->state = TASK_TERMINATED;
    }
}

// Wait for a child and retry if interrupted.
static pid_t wait_for_pid(pid_t pid, int *status, int options) {
    pid_t ret;
    do { ret = waitpid(pid, status, options); }
    while (ret == -1 && errno == EINTR);
    return ret;
}

// Create and run a new task.
int create_and_run_task(const char *cmd, int burst, int memory_kb, int background) {
    char storage[MAX_CMD_LEN];
    // Store the command arguments.
    char *argv[MAX_ARGS];
    int count, status;
    pid_t pid;
    TaskPCB *task;

    // Validate the command.
    if (!cmd || strlen(cmd) >= MAX_CMD_LEN) {
        puts("[Error] Command missing or too long.");
        return -1;
    }
    // Split the command into arguments.
    count = parse_command(cmd, storage, sizeof(storage), argv);
    if (count <= 0) {
        puts("[Error] Empty/malformed command or too many arguments.");
        return -1;
    }
    // Check if the task table is full.
    if (task_count == MAX_TASKS) {
        puts("[Error] Task table full (50 tasks).");
        return -1;
    }
    // Initialize the new task.
    task = &tasks[task_count];
    memset(task, 0, sizeof(*task));
    // Assign a unique task ID.
    task->task_id = (int)task_count + 1;
    snprintf(task->command, sizeof(task->command), "%s", cmd);
    // Save the controller PID.
    task->parent_pid = getpid();
    // Save estimated time and memory.
    task->burst_time = burst;
    task->memory_size = memory_kb;
    task->is_background = background;
    task->exit_status = -1;
    // Mark the task as ready.
    task->state = TASK_READY;

    /* Flush buffered output so fork() will not duplicate it in the child. */
    fflush(NULL);
    // Create a child process.
    pid = fork();
    // Check if fork failed.
    if (pid < 0) {
        perror("[Error] fork");
        return -1;
    }
    // Child process.
    if (pid == 0) {
        printf("[CHILD] PID=%ld PPID=%ld | execvp(%s)\n",
               (long)getpid(), (long)getppid(), argv[0]);
        fflush(stdout);
        // Run the requested command.
        execvp(argv[0], argv);
        perror("[CHILD] execvp failed");
        _exit(127); /* No return to the parent's menu if execvp fails. */
    }

    // Register the child in the parent.
    task_count++;
    // Save the child PID.
    task->pid = pid;
    task->state = TASK_RUNNING;
    printf("[%s] Task #%d | parent PID=%ld -> child PID=%ld | command: %s\n",
           background ? "BG" : "FG", task->task_id,
           (long)getpid(), (long)pid, task->command);
    // Return without waiting for background tasks.
    if (background) {
        puts("[BG] Controller remains interactive; waitpid(WNOHANG) polls completion.");
        return task->task_id;
    }

    puts("[FG] Master Controller is waiting: waitpid(child, ..., 0)");
    // Wait for the child to finish.
    pid = wait_for_pid(task->pid, &status, 0);
    if (pid == task->pid) {
        // Save the final task state.
        set_final_state(task, status);
        printf("[FG] Task #%d: %s | exit code %d%s\n", task->task_id,
               get_state_name(task->state), task->exit_status,
               task->term_signal ? " (signal termination)" : "");
    } else {
        perror("[Error] waitpid");
    }
    return task->task_id;
}

// Check background tasks.
void update_background_tasks(void) {
    size_t i;
    for (i = 0; i < task_count; i++) {
        TaskPCB *task = &tasks[i];
        int status;
        pid_t pid;
        // Skip tasks that are not running in the background.
        if (!task->is_background || task->state != TASK_RUNNING) continue;
        // Check without blocking.
        pid = wait_for_pid(task->pid, &status, WNOHANG);
        if (pid == task->pid) {
            set_final_state(task, status);
            printf("[REAP] Task #%d PID=%ld -> %s (exit=%d, signal=%d)\n",
                   task->task_id, (long)task->pid,
                   get_state_name(task->state), task->exit_status,
                   task->term_signal);
        } else if (pid < 0) {
            perror("[Error] waitpid(WNOHANG)");
        }
    }
}

// Stop a task by its ID.
int terminate_task(int task_id) {
    size_t i;
    update_background_tasks();
    for (i = 0; i < task_count; i++) {
        TaskPCB *task = &tasks[i];
        int status;
        pid_t pid;
        // Find the requested task.
        if (task->task_id != task_id) continue;
        if (task->state != TASK_RUNNING) {
            printf("[Info] Task #%d is %s, not running.\n",
                   task_id, get_state_name(task->state));
            return -1;
        }
        // Request process termination.
        if (kill(task->pid, SIGTERM) < 0) {
            perror("[Error] kill(SIGTERM)");
            update_background_tasks();
            return -1;
        }
        printf("[SIGNAL] kill(PID=%ld, SIGTERM) sent by Master PID=%ld\n",
               (long)task->pid, (long)getpid());
        // Collect the child after sending SIGTERM.
        pid = wait_for_pid(task->pid, &status, 0);
        if (pid == task->pid) {
            set_final_state(task, status);
            printf("[REAP] waitpid PID=%ld -> %s (exit=%d, signal=%d)\n",
                   (long)task->pid, get_state_name(task->state),
                   task->exit_status, task->term_signal);
            return 0;
        }
        perror("[Error] waitpid after kill");
        return -1;
    }
    printf("[Error] Task #%d not found.\n", task_id);
    return -1;
}

// Display task information.
void display_tasks_table(void) {
    size_t i;
    update_background_tasks();
    puts("\n=======================================================================================================");
    printf("%-4s | %-24s | %-7s | %-7s | %-4s | %-5s | %-7s | %-11s | %-5s\n",
           "ID", "Command", "PID", "PPID", "Mode", "Burst", "Mem(KB)", "State", "Exit");
    puts("-------------------------------------------------------------------------------------------------------");
    if (!task_count) puts("No tasks submitted yet.");
    for (i = 0; i < task_count; i++) {
        const TaskPCB *t = &tasks[i];
        char exit_display[16];
        // Choose what to show in the exit column.
        if (t->state == TASK_RUNNING) snprintf(exit_display, sizeof(exit_display), "-");
        else if (t->term_signal) snprintf(exit_display, sizeof(exit_display), "SIG%d", t->term_signal);
        else snprintf(exit_display, sizeof(exit_display), "%d", t->exit_status);
        printf("%-4d | %-24.24s | %-7ld | %-7ld | %-4s | %-5d | %-7d | ",
               t->task_id, t->command, (long)t->pid, (long)t->parent_pid,
               t->is_background ? "BG" : "FG", t->burst_time, t->memory_size);
        // Print the task state in color.
        printf("%s%-11s%s | %-5s\n", ui_state_color(t->state),
               get_state_name(t->state), ui_reset_color(), exit_display);
    }
    puts("=======================================================================================================");
}

// Stop and clean up remaining tasks.
void shutdown_task_manager(void) {
    size_t i;
    struct timespec pause_time = {0, 50000000L}; /* 50 ms */
    int round;

    update_background_tasks();
    for (i = 0; i < task_count; i++) {
        if (tasks[i].state == TASK_RUNNING) {
            printf("[CLEANUP] SIGTERM to task #%d PID=%ld\n",
                   tasks[i].task_id, (long)tasks[i].pid);
            // Send SIGTERM to running tasks.
            if (kill(tasks[i].pid, SIGTERM) == -1 && errno != ESRCH)
                perror("[CLEANUP] kill(SIGTERM)");
        }
    }
    /* Reap each child without leaving zombies; escalate if SIGTERM is ignored. */
    // Give running tasks time to stop.
    for (round = 0; round < 20; round++) {
        int any_running = 0;
        update_background_tasks();
        for (i = 0; i < task_count; i++)
            if (tasks[i].state == TASK_RUNNING) any_running = 1;
        // Finish cleanup when all tasks have ended.
        if (!any_running) return;
        nanosleep(&pause_time, NULL);
    }
    for (i = 0; i < task_count; i++) {
        int status;
        pid_t result;
        if (tasks[i].state != TASK_RUNNING) continue;
        printf("[CLEANUP] SIGKILL to unresponsive PID=%ld\n", (long)tasks[i].pid);
        // Force unresponsive tasks to stop.
        if (kill(tasks[i].pid, SIGKILL) == -1 && errno != ESRCH)
            perror("[CLEANUP] kill(SIGKILL)");
        // Collect the child exit status.
        result = wait_for_pid(tasks[i].pid, &status, 0);
        if (result == tasks[i].pid) set_final_state(&tasks[i], status);
    }
}
