#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <time.h>
#include "scheduler.h"

const char *policy_name(Policy policy) {
    switch (policy) {
        case FCFS: return "FCFS";
        case SJF:  return "SJF";
        case RR:   return "RR";
        default:   return "unknown";
    }
}

int load_and_run(const char *path, Policy policy, int quantum_ms) {
    Job jobs[MAX_TASKS];  // Hold input here until the whole file is valid.
    int count = load_jobs(path, jobs);
    if (count < 1) return -1;
    return dispatch_batch(jobs, count, policy, quantum_ms);  // Workers run the batch after admission.
}

/* A short CPU-bound child for repeatable preemption demonstrations.
   Stopped processes do not consume their remaining CPU budget. */
int demo_work(int ms, const char *label) {
    struct timespec start, current;
    if (ms < 1 || ms > 10000 || clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &start)) return 2;
    printf("start %s\n", label);
    fflush(stdout);
    double used;  // Count CPU time in milliseconds, excluding pauses.
    do {
        if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &current)) return 2;
        used = (current.tv_sec - start.tv_sec) * 1000.0 +
               (current.tv_nsec - start.tv_nsec) / 1e6;
    } while (used < ms);
    printf("done %s\n", label);
    return 0;
}


/* The manager holds its mutex while modifying the ready queue.
   Equal SJF estimates retain their file order. RR returns to the tail. */
void enqueue(Queue *q, Node *node) {
    node->next = NULL;
    if (q->policy == SJF) {
        Node **link = &q->head;  // Start with the pointer that owns the first node.
        while (*link && (*link)->burst <= node->burst) link = &(*link)->next;  // Skip ties to preserve arrival order.
        node->next = *link;  // Keep the rest of the list attached.
        *link = node;  // This updates either the head or the previous node's next pointer.
        if (!node->next) q->tail = node;
    } else {
        if (q->tail) q->tail->next = node;  // FCFS and RR both append at the tail.
        else q->head = node;
        q->tail = node;
    }
    ++q->depth;
}

Node *dequeue(Queue *q) {
    Node *first = q->head;
    if (!first) return NULL;
    q->head = first->next;
    if (!q->head) q->tail = NULL;  // Removing the last node empties both ends.
    --q->depth;
    return first;  // The worker can reuse this node for another RR turn.
}
