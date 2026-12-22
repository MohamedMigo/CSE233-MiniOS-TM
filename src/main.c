#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "phase3.h"
#include "ui.h"

/* Parse entire input lines so malformed input cannot desynchronize the menu. */
static int read_line(const char *prompt, char *buffer, size_t size) {
    int c;
    size_t len;
    fputs(prompt, stdout);
    fflush(stdout);
    if (fgets(buffer, (int)size, stdin) == NULL) return 0;
    len = strlen(buffer);
    if (len && buffer[len - 1] == '\n') {
        buffer[len - 1] = '\0';
    } else if (!feof(stdin)) {
        c = getchar();
        if (c != EOF) {
            while (c != '\n' && c != EOF) c = getchar();
            puts("[Error] Input was too long.");
            return -1;
        }
    }
    return 1;
}

static int read_int(const char *prompt, int minimum, int maximum, int *value) {
    char line[64], *end;
    long parsed;
    int result = read_line(prompt, line, sizeof(line));
    if (result <= 0) return result;
    errno = 0;
    parsed = strtol(line, &end, 10);  // Keep the first unparsed character to catch input like 12x.
    if (end == line) { puts("[Error] Enter an integer."); return -1; }
    while (*end == ' ' || *end == '\t') ++end;
    if (errno || end == line || *end || parsed < minimum || parsed > maximum) {
        printf("[Error] Enter an integer from %d to %d.\n", minimum, maximum);
        return -1;
    }
    *value = (int)parsed;
    return 1;
}

static void watch_tasks(int seconds) {
    const struct timespec one_second = {.tv_sec = 1, .tv_nsec = 0};
    ui_watch_notice(seconds);
    for (int i = 0; i < seconds; ++i) {
        printf("\n[MONITOR] Snapshot %d/%d\n", i + 1, seconds);
        display_tasks_table();
        if (i + 1 < seconds) {
            struct timespec remaining = one_second;
            while (nanosleep(&remaining, &remaining) == -1 && errno == EINTR) { }
        }
    }
}

static void batch_menu(void) {
    int choice, ms = 0;  // Only Round Robin needs a time slice.
    char path[512];
    ui_section("BATCH SCHEDULING / ONE EXECUTION SLOT");
    puts("Use trusted files only. Each row runs a Linux command.");
    if (read_int("[1] FCFS  [2] SJF  [3] Round Robin: ",1,3,&choice)<=0) return;
    if (choice==3 && read_int("Quantum in ms [10-5000]: ",10,5000,&ms)<=0) return;
    const char *sample = choice==3 ? "examples/rr.txt" : "examples/jobs.txt";  // CPU-bound jobs show RR pauses.
    printf("Press Enter for %s\n",sample);
    if (read_line("Batch path: ",path,sizeof path)<=0) return;
    if (!load_and_run(*path ? path : sample,(Policy)(choice-1),ms))  // The menu starts at 1, the enum at 0.
        puts("Use 11 to wait, 8 to read a result or 4 to cancel.");
}

#define SAMPLE "7 0 1 2 0 3 0 4 2 3 0 3 2"

static void page_menu(void) {
    int frames;
    char pages[1024];
    ui_section("FIFO / LRU PAGE REPLACEMENT");
    if (read_int("Frames [1-16]: ",1,16,&frames)<=0) return;
    puts("Press Enter for " SAMPLE);
    if (read_line("Page numbers separated by spaces: ",pages,sizeof pages)<=0) return;
    compare_pages(*pages ? pages : SAMPLE,frames);  // An empty line selects the built-in page sequence.
}

static int demo(void) {
    for (Policy p=FCFS; p<=RR; ++p) {
        ui_section(policy_name(p));
        if (load_and_run(p==RR ? "examples/rr.txt" : "examples/jobs.txt",p,p==RR ? 100 : 0))
            return 1;
        wait_all_tasks();  // Finish this batch before changing the scheduling policy.
    }
    display_tasks_table();
    display_task_output(7);
    display_task_output(8);
    display_heap();
    TaskStats stats;
    get_task_stats(&stats);
    return compare_pages(SAMPLE,3) || export_report() || stats.terminated || stats.completed!=8;
}

int main(int argc, char **argv) {
    int choice, burst, memory_kb, task_id, seconds, result;
    char command[MAX_CMD_LEN];
    TaskStats stats;

    if (argc == 2 && strcmp(argv[1], "--version") == 0) {
        puts("MiniOS-TM v4.0 Phase 3 (C11, POSIX Linux) - CSE233 Group 04");
        return 0;
    }
    if (argc==4 && !strcmp(argv[1],"--work")) {
        char *end;
        long ms=strtol(argv[2],&end,10);
        if (*end || ms<1 || ms>10000) return 2;
        return demo_work((int)ms,argv[3]);
    }
    int run_demo=argc==2 && !strcmp(argv[1],"--demo");
    if (argc != 1 && !run_demo) {
        fprintf(stderr, "Usage: %s [--version | --demo]\n", argv[0]);
        return 2;
    }

    setvbuf(stdout, NULL, _IOLBF, 0);
    ui_init();
    if (init_task_manager() != 0) return 1;  // Start the workers and the event logger before accepting jobs.
    ui_banner(getpid(), getppid());
    if (run_demo) {
        int status = demo();
        shutdown_task_manager();
        return status;
    }

    for (;;) {
        update_background_tasks();
        get_task_stats(&stats);
        ui_menu(&stats);
        result = read_int("minios> Select [1-15]: ", 1, 15, &choice);
        if (result == 0) break;  // End of input goes through normal cleanup.
        if (result < 0) continue;

        switch (choice) {
            case 1:
            case 2:
                ui_section(choice == 1 ? "FOREGROUND DISPATCH" : "BACKGROUND DISPATCH");
                result = read_line("Linux command (e.g. ls -l, sleep 30): ",
                                   command, sizeof(command));
                if (result == 0) goto done;
                if (result < 0) break;
                result = read_int("Estimated burst (seconds, 0-3600): ", 0, 3600, &burst);
                if (result == 0) goto done;
                if (result < 0) break;
                result = read_int("Estimated memory (KB, 1-1048576): ", 1, 1048576, &memory_kb);
                if (result == 0) goto done;
                if (result < 0) break;
                create_and_run_task(command, burst, memory_kb, choice == 2);  // Option 2 returns to the menu immediately.
                break;
            case 3:
                ui_section("TASK REGISTRY / PROCESS STATUS");
                display_tasks_table();
                break;
            case 4:
                ui_section("PROCESS TERMINATION");
                display_tasks_table();
                result = read_int("Task ID to terminate (NOT Linux PID): ", 1, MAX_TASKS, &task_id);
                if (result == 0) goto done;
                if (result > 0) terminate_task(task_id);
                break;
            case 5:
                goto done;
            case 6:
                result = read_int("Monitor snapshots [1-15]: ", 1, 15, &seconds);
                if (result == 0) goto done;
                if (result > 0) watch_tasks(seconds);
                break;
            case 7:
                ui_system_calls_guide();
                break;
            case 8:
                result = read_int("Task ID for captured output: ", 1, MAX_TASKS, &task_id);
                if (result == 0) goto done;
                if (result > 0) display_task_output(task_id);
                break;
            case 9:
                display_worker_pool();
                break;
            case 10:
                result = read_int("Internal sum upper bound [1-10000000]: ", 1, 10000000, &task_id);
                if (result == 0) goto done;
                if (result > 0) submit_internal_sum(task_id);
                break;
            case 11:
                wait_all_tasks();
                break;
            case 12: batch_menu(); break;
            case 13: page_menu(); break;
            case 14: display_heap(); break;
            case 15: export_report(); break;
            default:
                break;
        }
    }
done:  // Both option 5 and end of input reach this cleanup path.
    shutdown_task_manager();
    puts("MiniOS-TM exited cleanly. Goodbye!");
    return 0;
}
