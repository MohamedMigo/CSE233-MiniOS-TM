#ifndef MINIOS_SCHEDULER_H
#define MINIOS_SCHEDULER_H
#include "phase3.h"
typedef struct Node {
    size_t index;
    int burst;
    struct Node *next;
} Node;

typedef struct {
    Node *head, *tail;
    size_t depth;
    Policy policy;
    int quantum_ms;
} Queue;

void enqueue(Queue *q, Node *node);
Node *dequeue(Queue *q);
#endif
