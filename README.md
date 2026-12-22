# MiniOS-TM v4.0 · Phase 3

CSE233 Operating Systems · Galala University · Group 04 · Category 2

| Team member | Student ID |
|---|---|
| Mohamed Ashraf (Leader) | 224109680 |
| Nour Eldin Mahmoud | 224130194 |
| Kareem Mohamed | 224114103 |

This Linux task manager runs external commands in child processes and captures their output through pipes. Phase 3 adds scheduling to the worker queue, tracks heap allocations, simulates page replacement and keeps results on disk.

## Project milestones

| Phase | Implementation |
|---|---|
| 1 · Process control | Run foreground and background commands, collect exit status and cancel active tasks. |
| 2 · IPC and threads | Three POSIX workers share a linked queue. A mutex protects task state, a semaphore signals work and pipes return child output. A logger thread writes events. |
| 3 · Scheduling, memory and storage | Load batches, schedule jobs using FCFS, SJF or Round Robin, compare FIFO with LRU and export session results. |

[دليل التشغيل بالعربي](DEMO_GUIDE_AR.md)

## Ubuntu or WSL2

Use a writable project directory. Install missing dependencies with `sudo apt update` and `sudo apt install build-essential python3`. For a fresh checkout, run

```bash
git clone https://github.com/MohamedMigo/CSE233-MiniOS-TM.git
cd CSE233-MiniOS-TM
make
make test
make demo
./minios_tm
```

The demo executes the included example files, prints results and exits. The interactive program opens a menu. Run `make clean` to remove the executable and object files. Logs and reports are retained. Tests use temporary working directories.

## Interactive walkthrough

| Choice | Action |
|---|---|
| 12 | Select 1 for FCFS, 2 for non-preemptive SJF or 3 for Round Robin. For RR, enter a quantum in milliseconds (10–5000). Press Enter at the path prompt to use the corresponding sample. |
| 11 | Wait until all jobs finish before starting another batch or exporting. |
| 3, 8, 9 | View process status, inspect a task by ID, or see recent worker events. |
| 13 | Enter 3 frames and press Enter for the default page sequence. Each step shows the current frames and any eviction. |
| 14 | Inspect actual bytes in task records and ready nodes. Finished records stay available for output lookup. |
| 15 | Write the current session's execution report. |
| 5 | Cancel pending work, join threads and free history. Check the final heap count. |

Options 1 and 2 submit foreground and background commands. Use 4 for cancellation by task ID, 6 for timed monitoring, 7 for system calls and 10 for an internal sum on a worker.

## Batch format and scheduling

Use only trusted input files. The program runs the commands with your user permissions. Lines contain estimated seconds (1–3600), estimated KB (1–1048576) and a command separated by two vertical bars. Blank lines and lines starting with # are ignored. Example from `examples/jobs.txt`

```text
3 | 128 | echo A
1 | 64  | echo B
2 | 96  | echo C
```

The parser supports quoting and escapes. It directly runs the resolved executable with execve. Shell expansion, redirection and pipelines are not interpreted. Syntax and capacity are checked before admission. A missing executable ends that task with status 127. Session capacity is 50 tasks with at most 255 command bytes and 31 arguments including the program. Up to 8192 bytes of combined stdout and stderr are retained per task.

- Manual submissions use all three worker threads. A batch requires an idle pool. One semaphore token circulates for that batch, so only one job runs at a time. Other submissions are blocked until the batch ends.
- FCFS preserves file order (A, B, C). SJF inserts by ascending estimate (B, C, A) with stable ties. The estimates control order, not actual running time.
- RR uses a wall-clock quantum. SIGSTOP and waitpid with WUNTRACED confirm a pause. The same node returns to the tail. SIGCONT resumes the same direct child with its original pipe and PID. Use single-process jobs. Descendant processes are outside this scheduler. OS load and polling can affect slice timing.
- The RR example runs CPU-bound jobs with 320 and 220 ms of process CPU work. Each starts and ends once, even when resumed by a different worker.

## Memory and storage

The heap audit counts requested sizes of manager-owned records and queue nodes. A node is released when its task leaves the queue for good. Records are freed at shutdown. Estimated KB are metadata, independent of actual storage. The page simulator uses a separate reference sequence of up to 128 integers (0–9999) and 1–16 frames. FIFO evicts the oldest insertion. LRU evicts the oldest last access. It simulates frames in user space.

| Output in the current directory | Behavior |
|---|---|
| task_manager.log | Appends timestamped task transitions across runs. |
| runtime_events.log | Replaced at startup for the latest session. |
| execution_report.txt | Replaced by option 15 or the demo. Includes command text, so avoid entering secrets. |
| page_results.csv | Appends one headerless row per comparison. Fields are frames, reference count, FIFO faults, LRU faults and page sequence. |

Timing uses CLOCK_MONOTONIC. Turnaround spans admission to finish. Response spans admission to first dispatch. Waiting is turnaround minus time in dispatched intervals, including all returns to READY. These wall-clock measurements include scheduler overhead. Averages use successful tasks. The report is captured before cleanup, so it includes retained history.

## Source map

| File | Main functions |
|---|---|
| src/main.c and src/ui.c | Menu, samples, demo and terminal rendering |
| src/scheduler.c | enqueue, dequeue, load_and_run and the example CPU workload |
| src/process_mgr.c | dispatch_batch, worker_main, run_external, monitor_main, heap audit and export_report |
| src/memory.c | compare_pages and simulate |
| src/storage.c | load_jobs and numeric field validation |
| include/ | Shared data structures and public function declarations |
| tests/ | `make test` runs 11 Phase 2 checks and 9 Phase 3 checks. Run `bash tests/test_phase1.sh` for the seven original CLI scenarios adapted to v4.0. |
| evidence/ | Earlier Phase 1 captures and test output, plus [the current Linux test results](evidence/phase3_tests.txt) |

### Reading the demo

Eight tasks should complete. Read the `DISPATCH` lines for execution order, since the registry lists tasks by ID. For the sample sequence with three frames, FIFO has 10 faults and LRU has 9. The heap audit reaches zero tracked bytes when the manager exits. PIDs, timings, worker assignments and slice counts vary across runs.
