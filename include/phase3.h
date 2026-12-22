#ifndef MINIOS_PHASE3_H
#define MINIOS_PHASE3_H
#include "task.h"

typedef enum { FCFS, SJF, RR } Policy;
typedef struct {
    int burst, kb;
    char command[MAX_CMD_LEN];
} Job;

const char *policy_name(Policy policy);
int load_jobs(const char *path, Job jobs[MAX_TASKS]);
int dispatch_batch(const Job *jobs, int count, Policy policy, int quantum_ms);
int load_and_run(const char *path, Policy policy, int quantum_ms);
int demo_work(int ms, const char *label);

void display_heap(void);
int compare_pages(const char *text, int frames);
int export_report(void);
#endif
