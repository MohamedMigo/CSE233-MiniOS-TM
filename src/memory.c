#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include "phase3.h"

#define MAX_FRAMES 16
#define MAX_REFS 128

/* Stamp a frame on insertion for FIFO, and on every access for LRU. */
static int simulate(const int *pages, int count, int capacity, int lru) {
    int frame[MAX_FRAMES], stamp[MAX_FRAMES], used = 0, faults = 0;
    const char *name = lru ? "LRU" : "FIFO";
    printf("\n%s    Step  Page  Result   Evicted   Frames\n", name);
    for (int t = 0; t < count; ++t) {
        int slot = 0, evicted = -1;
        while (slot < used && frame[slot] != pages[t]) ++slot;
        int hit = slot < used;  // A match must be inside the occupied frames.
        if (!hit) {
            ++faults;
            if (used < capacity) {
                ++used;  // Use a free frame before evicting a page.
            } else {
                slot = 0;  // The smallest timestamp identifies the page to evict.
                for (int i = 1; i < used; ++i)
                    if (stamp[i] < stamp[slot]) slot = i;
                evicted = frame[slot];
            }
            frame[slot] = pages[t];
        }
        if (!hit || lru) stamp[slot] = t;  // A hit refreshes the timestamp only for LRU.
        printf("        %4d  %4d  %-7s  ", t+1, pages[t], hit ? "HIT" : "FAULT");
        if (evicted < 0) printf("      -"); else printf("%7d", evicted);
        printf("   [");
        for (int i = 0; i < used; ++i) printf("%s%d", i ? " " : "", frame[i]);
        puts("]");
    }
    printf("[%s] hits=%d faults=%d hit rate=%.1f%%\n",
           name, count-faults, faults, 100.0*(count-faults)/count);
    return faults;
}

int compare_pages(const char *text, int frames) {
    int pages[MAX_REFS], n = 0;
    if (frames < 1 || frames > MAX_FRAMES) return -1;
    for (;;) {
        while (isspace((unsigned char)*text)) ++text;
        if (!*text) break;
        char *end;
        long page = strtol(text, &end, 10);
        if (n == MAX_REFS || text == end || page < 0 || page > 9999 ||
            (*end && !isspace((unsigned char)*end))) {
            puts("[Error] Use up to 128 space-separated page numbers (0-9999).");
            return -1;
        }
        pages[n++] = (int)page;
        text = end;
    }
    if (!n) { puts("[Error] No pages supplied."); return -1; }
    int fifo = simulate(pages, n, frames, 0);  // Give both policies the same page sequence.
    int lru = simulate(pages, n, frames, 1);
    printf("[PAGES] frames=%d references=%d FIFO=%d LRU=%d faults\n", frames, n, fifo, lru);
    FILE *file = fopen("page_results.csv", "ae");
    if (!file) { perror("page_results.csv"); return -1; }
    fprintf(file, "%d,%d,%d,%d,\"", frames, n, fifo, lru);
    for (int i = 0; i < n; ++i) fprintf(file, "%s%d", i ? " " : "", pages[i]);
    fprintf(file, "\"\n");
    int failed = ferror(file);
    if (fclose(file) || failed) { puts("[Error] Cannot save page results."); return -1; }
    puts("[SAVED] page_results.csv");
    return 0;
}
