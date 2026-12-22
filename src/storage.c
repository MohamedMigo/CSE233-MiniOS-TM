#define _POSIX_C_SOURCE 200809L
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "phase3.h"

static int read_field(char **cursor, int min, int max, int *value) {
    char *end;
    errno = 0;
    long n = strtol(*cursor, &end, 10);
    if (end == *cursor || errno || n < min || n > max) return -1;
    while (isspace((unsigned char)*end)) ++end;
    if (*end != '|') return -1;
    *cursor = end + 1;
    *value = (int)n;
    return 0;
}

/* Read the entire file before the first task is allowed into the queue. */
int load_jobs(const char *path, Job jobs[MAX_TASKS]) {
    FILE *file = fopen(path, "re");
    if (!file) { perror(path); return -1; }
    char line[512];
    int count = 0, number = 0;
    while (fgets(line, sizeof line, file)) {
        ++number;
        if (!strchr(line, '\n') && !feof(file)) goto invalid;
        char *p = line;
        while (isspace((unsigned char)*p)) ++p;
        if (*p == '#' || !*p) continue;
        if (count == MAX_TASKS) goto invalid;
        Job *job = &jobs[count];
        if (read_field(&p, 1, 3600, &job->burst) ||
            read_field(&p, 1, 1048576, &job->kb)) goto invalid;
        while (isspace((unsigned char)*p)) ++p;
        size_t len = strlen(p);
        while (len && isspace((unsigned char)p[len-1])) --len;
        if (!len || len >= MAX_CMD_LEN) goto invalid;
        memcpy(job->command, p, len);
        job->command[len] = '\0';
        ++count;
    }
    if (ferror(file)) { perror(path); fclose(file); return -1; }
    fclose(file);
    if (!count) { puts("[Error] Empty batch."); return -1; }
    return count;
invalid:
    fprintf(stderr, "[Error] Invalid batch line %d. Expected burst_s|KB|command.\n", number);
    fclose(file);
    return -1;
}
