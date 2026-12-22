#define _POSIX_C_SOURCE 200809L
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "scheduler.h"
#include "ui.h"

#define WORKERS 3
#define OUT_CAP 8192
#define EVENT_CAP (MAX_TASKS * 8)
#define PATH_CAP 4096
extern char **environ;

typedef struct {
    TaskPCB pcb;
    char output[OUT_CAP + 1];
    size_t used, received;  // Keep draining the pipe even when the output buffer fills.
    int cancel, pipe_fd, slices;
    Policy policy;
    struct timespec admitted;
    double service;  // Total wall time across this task's dispatched intervals.
    struct timespec started, ended, cancel_at;
} Record;
// Store each task record until shutdown so its output stays available.
static Record *records[MAX_TASKS];
static size_t task_count, peak, active, event_count, logged;
static Queue ready;
static int batch_active;

/* Only task records and ready queue nodes use the managed heap. */
static size_t allocations, releases, live_bytes, peak_bytes;

static void *tracked_alloc(size_t size) {
    void *ptr = malloc(size);
    if (ptr) {  // Count only successful allocations.
        ++allocations;
        live_bytes += size;
        if (live_bytes > peak_bytes) peak_bytes = live_bytes;
    }
    return ptr;
}

static void tracked_free(void *ptr, size_t size) {
    if (!ptr) return;  // Skip NULL after a worker requeues its node.
    free(ptr);
    ++releases;
    live_bytes -= size;
}

static void print_heap(FILE *out) {
    fprintf(out, "[HEAP] allocations=%zu frees=%zu live=%zu bytes peak=%zu bytes\n",
            allocations, releases, live_bytes, peak_bytes);
}

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;  // Wake waiters when task or log state changes.
static sem_t available;  // Workers need one permit per dispatch.
static pthread_t workers[WORKERS], monitor;
static int worker_ids[WORKERS], stopping, monitor_stop, log_error;
static char events[EVENT_CAP][180];
static size_t worker_done[WORKERS];
static int worker_task[WORKERS];

static double elapsed(struct timespec a, struct timespec b) {
    return (double)(b.tv_sec-a.tv_sec)+(double)(b.tv_nsec-a.tv_nsec)/1e9;
}
static struct timespec now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return t; }
// Convert a task state to text.
const char *get_state_name(TaskState s) {
    switch(s) {
        case TASK_NEW: return "NEW"; case TASK_READY: return "READY";
        case TASK_RUNNING: return "RUNNING"; case TASK_WAITING: return "WAITING";
        case TASK_COMPLETED: return "COMPLETED"; case TASK_TERMINATED: return "TERMINATED";
        default: return "UNKNOWN";
    }
}
/* All state and event operations below require the manager mutex. */
static void event_locked(const Record *r, const char *action) {
    /* Keep a rolling history without overwriting events before the logger reads them. */
    while (event_count - logged == EVENT_CAP) pthread_cond_wait(&changed, &lock);
    snprintf(events[event_count % EVENT_CAP], sizeof events[0],
             "[EVENT %03zu] Task #%d | worker=%d | PID=%ld | %s | %s",
             event_count+1, r->pcb.task_id, r->pcb.worker_id, (long)r->pcb.pid,
             get_state_name(r->pcb.state), action);
    ++event_count;
    pthread_cond_broadcast(&changed);
}
static void finish_locked(Record *r, int code, int sig) {
    r->pcb.exit_status=code; r->pcb.term_signal=sig;
    r->pcb.state=(code==0 && sig==0)?TASK_COMPLETED:TASK_TERMINATED;
    r->ended=now();
    char message[90];
    snprintf(message, sizeof message, "result collected exit=%d signal=%d", code, sig);
    event_locked(r,message);
}
static void append_locked(Record *r,const char *buf,size_t n) {
    size_t take=n; r->received+=n;
    if(take>OUT_CAP-r->used) take=OUT_CAP-r->used;  // Reserve the extra byte for the terminator.
    memcpy(r->output+r->used,buf,take); r->used+=take; r->output[r->used]='\0';
}
static void append_text_locked(Record *r,const char *s) { append_locked(r,s,strlen(s)); }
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
            if (*read == '\\' && read[1] && quote != '\'') {
                read++;
                if (write >= end - 1) return -1;
                *write++ = *read++;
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
    // End the argument list for execve.
    argv[argc] = NULL;
    return (int)argc;
}

/* Resolve executable before fork: the multithreaded child must not call execvp,
 * stdio, malloc, or acquire a lock between fork and exec. */
static int resolve_path(const char *name,char path[PATH_CAP]) {
    if (strchr(name,'/')) {
        if(strlen(name)>=PATH_CAP) return -1;
        strcpy(path,name); return 0;
    }
    const char *p=getenv("PATH"); if(!p) p="/bin:/usr/bin";
    for (;;) {
        const char *e=strchr(p,':'); size_t n=e?(size_t)(e-p):strlen(p);
        int len=n?snprintf(path,PATH_CAP,"%.*s/%s",(int)n,p,name):snprintf(path,PATH_CAP,"./%s",name);
        if(len>0 && len<PATH_CAP && access(path,X_OK)==0) return 0;
        if(!e) break;
        p=e+1;
    }
    return -1;
}
static int setup_pipe(int fd[2]) {
    if(pipe(fd)<0) return -1;
    if(fcntl(fd[0],F_SETFD,FD_CLOEXEC)<0 || fcntl(fd[1],F_SETFD,FD_CLOEXEC)<0 ||
       fcntl(fd[0],F_SETFL,O_NONBLOCK)<0) {  // Read without blocking the scheduler.
        close(fd[0]);close(fd[1]);return -1;
    }
    return 0;
}
static void request_cancel_locked(Record *r) {
    if(r->pcb.state==TASK_READY) {
        r->cancel=1;
        if (r->pipe_fd >= 0) {
            /* A suspended RR child still owns a PID and a pipe. */
            (void)kill(r->pcb.pid, SIGKILL);
            while (waitpid(r->pcb.pid, NULL, 0) < 0 && errno == EINTR) {}
            close(r->pipe_fd);
            r->pipe_fd = -1;
            finish_locked(r,128+SIGKILL,SIGKILL);
        } else finish_locked(r,125,0); /* node is consumed with its semaphore token */
    } else if(r->pcb.state==TASK_RUNNING && !r->cancel) {
        r->cancel=1; r->cancel_at=now();
        if(r->pcb.pid>0) (void)kill(r->pcb.pid,SIGTERM);
        event_locked(r,"cancellation requested (SIGTERM for child)");
    }
}
/* Entered with lock held; returns with lock held. */
static void launch_child(Record *r) {
    char storage[MAX_CMD_LEN],path[PATH_CAP]; char *argv[MAX_ARGS]; int fd[2];
    if(parse_command(r->pcb.command,storage,sizeof storage,argv)<=0 || resolve_path(argv[0],path)<0) {
        append_text_locked(r,"[EXEC] executable not found or invalid command\n"); finish_locked(r,127,0); return;
    }
    /* Serialize pipe setup and fork with the same mutex so other children cannot
       inherit a not-yet-CLOEXEC pipe. All child actions are async-signal-safe. */
    if(setup_pipe(fd)<0) { append_text_locked(r,"[IPC] pipe setup failed\n"); finish_locked(r,125,0); return; }
    // Create a child process.
    pid_t pid=fork();
    if(pid==0) {
        close(fd[0]);  // The child only writes to the pipe.
        if(dup2(fd[1],STDOUT_FILENO)<0 || dup2(fd[1],STDERR_FILENO)<0) _exit(126);
        close(fd[1]);  // stdout and stderr now point to the pipe.
        /* Prevent background jobs from stealing the controller's keyboard input. */
        int input=open("/dev/null",O_RDONLY);
        if(input<0 || dup2(input,STDIN_FILENO)<0) _exit(126);
        if(input!=STDIN_FILENO) close(input);
        // Run the requested command.
        execve(path,argv,environ);
        static const char msg[]="[EXEC] execve failed\n";
        (void)write(STDERR_FILENO,msg,sizeof msg-1); _exit(127);
    }
    close(fd[1]);  // The parent must close its writer so the reader can see EOF.
    if(pid<0) { close(fd[0]); append_text_locked(r,"[PROCESS] fork failed\n");finish_locked(r,125,0);return; }
    // Save the child PID and the read end of its output pipe.
    r->pcb.pid=pid;
    r->pipe_fd=fd[0];
    event_locked(r,"fork + pipe + dup2 + execve; child launched");
}

/* A stopped child retains both its PID and its pipe across time slices. */
static void run_external(Record *r) {
    if (r->pipe_fd < 0) launch_child(r);
    else {
        (void)kill(r->pcb.pid, SIGCONT);  // Resume the same PID instead of launching the command again.
        event_locked(r,"SIGCONT resumed");
    }
    if (r->pipe_fd < 0) return;
    int status=0, fd_read=r->pipe_fd;
    pid_t pid=r->pcb.pid;
    int quantum = r->policy == RR ? ready.quantum_ms : 0;
    struct timespec slice_start = now();  // Measure the time slice with the monotonic clock.
    pthread_mutex_unlock(&lock);  // Allow other workers to run while we poll for output.
    int done=0, eof=0, wait_error=0;
    while(!done) {
        int timeout = eof ? 1 : (quantum ? 5 : 50);
        char buf[2048];
        if(!eof) {
            struct pollfd p={.fd=fd_read,.events=POLLIN};
            (void)poll(&p,1,timeout);
            for(int j=0;j<16;++j) {  // Limit reads so the worker checks time and status regularly.
                ssize_t n=read(fd_read,buf,sizeof buf);
                if(n>0) {pthread_mutex_lock(&lock);append_locked(r,buf,(size_t)n);pthread_mutex_unlock(&lock);}
                else if(n==0){eof=1;break;} else if(errno!=EINTR) break;
            }
        } else { struct timespec delay={0,timeout * 1000000L};nanosleep(&delay,NULL); }
        pthread_mutex_lock(&lock);
        // Check for completion without blocking the pipe reader.
        pid_t got=waitpid(pid,&status,WNOHANG);
        if(got==pid) {done=1; r->pcb.pid=pid;}
        else if(got<0 && errno!=EINTR) {done=1;wait_error=1;}
        if(!done && r->cancel && elapsed(r->cancel_at,now())>=1.0) (void)kill(pid,SIGKILL);
        if (!done && !r->cancel && quantum && elapsed(slice_start,now())*1000 >= quantum) {
            /* Confirm the stop before releasing the CPU slot. The child may
               finish between the non-blocking check and the stop signal. */
            if (kill(pid,SIGSTOP)==0) {  // Pause the child when its time slice expires.
                do { got=waitpid(pid,&status,WUNTRACED); } while (got<0 && errno==EINTR);
                if (got==pid && WIFSTOPPED(status)) {
                    r->pcb.state=TASK_READY;  // The worker will put this task back at the tail.
                    event_locked(r,"SIGSTOP time slice ended");
                    return;
                }
                done=1;
                wait_error=got<0;
            }
        }
        if(done) {
            /* Drain the remaining currently available bytes. Never wait forever
               for descendants that inherited the child's stdout/stderr. */
            for(int j=0;j<64;++j) {
                ssize_t n=read(fd_read,buf,sizeof buf);
                if(n>0) append_locked(r,buf,(size_t)n); else if(n<0 && errno==EINTR) continue; else break;
            }
            close(fd_read); r->pipe_fd=-1;
            if(wait_error) finish_locked(r,125,0);
            else if(WIFEXITED(status)) finish_locked(r,WEXITSTATUS(status),0);
            else if(WIFSIGNALED(status)) finish_locked(r,128+WTERMSIG(status),WTERMSIG(status));
            else finish_locked(r,125,0);
            return;
        }
        pthread_mutex_unlock(&lock);
    }
}
static void run_internal(Record *r) {
    unsigned long long sum=0; int limit=r->pcb.internal_limit, cancelled=0;
    pthread_mutex_unlock(&lock);
    for(int i=1;i<=limit;++i) {
        sum+=(unsigned)i;
        if(i%4096==0) {pthread_mutex_lock(&lock);cancelled=r->cancel;pthread_mutex_unlock(&lock);if(cancelled) break;}
    }
    pthread_mutex_lock(&lock);
    if(r->cancel) finish_locked(r,125,0);
    else {char buf[120];snprintf(buf,sizeof buf,"[THREAD] sum(1..%d) = %llu\n",limit,sum);append_text_locked(r,buf);finish_locked(r,0,0);}
}
static void *worker_main(void *arg) {
    int id=*(int *)arg;
    for(;;) {
        int rc; do{rc=sem_wait(&available);}while(rc<0 && errno==EINTR);  // Wait for permission to take a job.
        if(rc<0) return NULL;
        pthread_mutex_lock(&lock);  // Protect the dequeue and state update together.
        Node *node = dequeue(&ready);
        if (!node) {
            int quit = stopping;
            pthread_mutex_unlock(&lock);
            if (quit) break;
            continue;
        }
        Record *r = records[node->index];
        if (r->pcb.state == TASK_READY) {
            struct timespec begin = now();
            if (!r->slices) r->started = begin;  // Response time uses the first turn only.
            ++r->slices;
            r->pcb.worker_id = id;
            r->pcb.state = TASK_RUNNING;
            worker_task[id-1] = r->pcb.task_id;
            if (++active > peak) peak = active;
            event_locked(r,"sem_wait acquired; dequeued under mutex");
            if (batch_active) {
                printf("[DISPATCH] %s task=%d slice=%d burst=%ds | %s\n",
                       policy_name(r->policy),r->pcb.task_id,r->slices,
                       r->pcb.burst_time,r->pcb.command);
            }
            if (r->pcb.internal_limit) run_internal(r);
            else run_external(r);
            r->service += elapsed(begin, r->pcb.state == TASK_READY ? now() : r->ended);
            --active;
            worker_task[id-1]=0;
            if (r->pcb.state == TASK_READY) {
                enqueue(&ready,node);
                node = NULL;  // The queue owns the node again, so skip freeing it below.
            } else ++worker_done[id-1];
        }
        tracked_free(node,sizeof *node);
        /* One token enforces one running task during a scheduling experiment. */
        if (batch_active) {
            if (ready.head) sem_post(&available);
            else batch_active = 0;
        }
        pthread_cond_broadcast(&changed);
        pthread_mutex_unlock(&lock);
    }
    return NULL;
}

/* Keep the latest run for compatibility and append a timestamped history. */
static void *monitor_main(void *unused) {
    (void)unused;
    FILE *history = fopen("task_manager.log","ae");  // Keep events across runs.
    int logfd=open("runtime_events.log",O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0644);
    FILE *f=logfd>=0?fdopen(logfd,"w"):NULL;
    if(!f && logfd>=0)close(logfd);
    pthread_mutex_lock(&lock); if(!f || !history)log_error=1;
    while(!monitor_stop || logged<event_count) {
        while(logged==event_count && !monitor_stop)pthread_cond_wait(&changed,&lock);
        if(logged==event_count && monitor_stop)break;
        char line[180];
        snprintf(line,sizeof line,"%s",events[logged % EVENT_CAP]);
        pthread_mutex_unlock(&lock);  // Do file I/O outside the shared lock.
        int failed=f && (fprintf(f,"%s\n",line)<0 || fflush(f)!=0);
        time_t stamp = time(NULL);
        struct tm when;
        char date[40];
        localtime_r(&stamp,&when);
        strftime(date,sizeof date,"%Y-%m-%d %H:%M:%S",&when);
        if (history && (fprintf(history,"%s | %s\n",date,line)<0 || fflush(history))) failed=1;
        pthread_mutex_lock(&lock);
        if (failed) log_error=1;
        ++logged;
        pthread_cond_broadcast(&changed);
    }
    pthread_mutex_unlock(&lock);
    if (f) fclose(f);
    if (history) fclose(history);
    return NULL;
}
int init_task_manager(void) {
    if(sem_init(&available,0,0)<0) {perror("sem_init");return -1;}
    int rc=pthread_create(&monitor,NULL,monitor_main,NULL);
    if(rc){fprintf(stderr,"pthread_create monitor: %s\n",strerror(rc));sem_destroy(&available);return -1;}
    int n=0;
    for(;n<WORKERS;++n){worker_ids[n]=n+1;rc=pthread_create(&workers[n],NULL,worker_main,&worker_ids[n]);if(rc)break;}
    if(n!=WORKERS){
        fprintf(stderr,"pthread_create worker: %s\n",strerror(rc));
        pthread_mutex_lock(&lock);stopping=1;monitor_stop=1;pthread_cond_broadcast(&changed);pthread_mutex_unlock(&lock);
        for(int i=0;i<n;++i)sem_post(&available);
        for(int i=0;i<n;++i)pthread_join(workers[i],NULL);
        pthread_join(monitor,NULL);sem_destroy(&available);return -1;
    }
    printf("[POOL] %d POSIX workers + 1 monitor/logger started | sem_init(0)\n",WORKERS);return 0;
}
/* Build a task privately so an allocation failure can roll back the batch. */
static Node *prepare(size_t index, const char *cmd, int burst, int kb, int bg, int internal) {
    Record *r = tracked_alloc(sizeof *r);  // Keep the result available until shutdown.
    if (!r) return NULL;
    Node *node = tracked_alloc(sizeof *node);  // The queue node refers to the record by index.
    if (!node) {
        tracked_free(r,sizeof *r);  // Undo the first allocation if the second fails.
        return NULL;
    }
    memset(r,0,sizeof *r);
    r->pipe_fd = -1;
    r->pcb = (TaskPCB){.task_id=(int)index+1, .parent_pid=getpid(), .state=TASK_READY,
        .burst_time=burst, .memory_size=kb, .is_background=bg,
        .exit_status=-1, .internal_limit=internal};
    snprintf(r->pcb.command,sizeof r->pcb.command,"%s",cmd);
    records[index] = r;
    *node = (Node){.index=index,.burst=burst};
    return node;
}

static void admit(Node *node, struct timespec arrival) {
    Record *r = records[node->index];
    r->admitted = arrival;
    r->policy = ready.policy;
    ++task_count;
    enqueue(&ready,node);
    char msg[90];
    snprintf(msg,sizeof msg,"%s enqueued under mutex burst=%ds kb=%d",
             policy_name(r->policy),r->pcb.burst_time,r->pcb.memory_size);
    event_locked(r,msg);
}

static int valid_command(const char *cmd) {
    char storage[MAX_CMD_LEN], *args[MAX_ARGS];
    return cmd && strlen(cmd)<MAX_CMD_LEN &&
        parse_command(cmd,storage,sizeof storage,args)>0 && args[0][0];
}

int dispatch_batch(const Job *jobs, int count, Policy policy, int quantum_ms) {
    if (count < 1 || count > MAX_TASKS || policy < FCFS || policy > RR ||
        (policy == RR && (quantum_ms < 10 || quantum_ms > 5000))) return -1;
    for (int i=0; i<count; ++i) {
        if (!valid_command(jobs[i].command)) {
            printf("[Error] Malformed command in job %d. Batch rejected.\n",i+1);
            return -1;
        }
    }
    pthread_mutex_lock(&lock);
    if (stopping || active || ready.head || batch_active || task_count+count>MAX_TASKS) {
        puts("[Error] Batch needs an idle pool and enough free task IDs.");
        pthread_mutex_unlock(&lock);
        return -1;
    }
    Node *pending[MAX_TASKS];
    for (int i=0; i<count; ++i) {
        pending[i] = prepare(task_count+i,jobs[i].command,jobs[i].burst,jobs[i].kb,1,0);
        if (!pending[i]) {
            while (i>0) {  // Roll back earlier jobs before any worker sees the batch.
                --i;
                tracked_free(pending[i],sizeof(Node));
                tracked_free(records[task_count+i],sizeof(Record));
                records[task_count+i]=NULL;
            }
            pthread_mutex_unlock(&lock);
            puts("[Error] Cannot allocate batch.");
            return -1;
        }
    }
    ready.policy = policy;
    ready.quantum_ms = quantum_ms;
    batch_active = 1;
    struct timespec arrival = now();  // All jobs in the batch share one arrival time.
    for (int i=0; i<count; ++i) admit(pending[i],arrival);
    printf("[BATCH] %s jobs=%d slots=1 quantum=%d ms\n",policy_name(policy),count,quantum_ms);
    sem_post(&available);  // One permit starts the first turn of this batch.
    pthread_mutex_unlock(&lock);
    return 0;
}

static int submit(const char *cmd,int burst,int memory,int bg,int internal) {
    if(!valid_command(cmd)){puts("[Error] malformed command");return -1;}
    pthread_mutex_lock(&lock);
    if(stopping || batch_active || task_count>=MAX_TASKS) {
        pthread_mutex_unlock(&lock);
        puts("[Error] Batch active, task table full or stopping. Use 11 to wait.");
        return -1;
    }
    ready.policy = FCFS;
    Node *node = prepare(task_count,cmd,burst,memory,bg,internal);
    if (!node) {pthread_mutex_unlock(&lock);perror("malloc");return -1;}
    Record *r=records[task_count];
    admit(node,now());
    sem_post(&available);  // Manual jobs each release their own permit.
    printf("[QUEUE] Task #%d READY | sem_post | %s\n",r->pcb.task_id,bg?"background":"foreground");
    int id=r->pcb.task_id;
    if(!bg){
        puts("[FG] Controller waits for worker result (condition variable; worker uses waitpid).");
        while(r->pcb.state==TASK_READY || r->pcb.state==TASK_RUNNING)pthread_cond_wait(&changed,&lock);
        printf("[FG] Task #%d: %s | exit code %d | child PID=%ld PPID=%ld\n",id,get_state_name(r->pcb.state),r->pcb.exit_status,(long)r->pcb.pid,(long)r->pcb.parent_pid);
    }
    pthread_mutex_unlock(&lock);
    if(!bg)display_task_output(id);
    return id;
}
int create_and_run_task(const char *cmd,int burst,int memory_kb,int background){return submit(cmd,burst,memory_kb,background,0);}
int submit_internal_sum(int limit){char cmd[64];snprintf(cmd,sizeof cmd,"internal sum %d",limit);return submit(cmd,0,0,1,limit);}
/* Completion is collected by each owning worker, not the main thread. */
void update_background_tasks(void) { }
// Count tasks by state.
void get_task_stats(TaskStats *s){
    pthread_mutex_lock(&lock);memset(s,0,sizeof *s);s->total=task_count;
    for (size_t i=0; i<task_count; ++i) {
        switch (records[i]->pcb.state) {
            case TASK_READY: ++s->ready; break;
            case TASK_RUNNING: ++s->running; break;
            case TASK_COMPLETED: ++s->completed; break;
            case TASK_TERMINATED: ++s->terminated; break;
            default: break;
        }
    }
    pthread_mutex_unlock(&lock);
}
// Display tasks in ID order, independent of scheduling order.
void display_tasks_table(void){
    pthread_mutex_lock(&lock);
    puts("\nID | Command                  | PID     | PPID    | Mode | Worker | State       | Exit");
    puts("--------------------------------------------------------------------------------------");
    for(size_t i=0;i<task_count;++i){TaskPCB *t=&records[i]->pcb;char exitbuf[16]="-";
        if(t->term_signal)snprintf(exitbuf,sizeof exitbuf,"SIG%d",t->term_signal);else if(t->state==TASK_COMPLETED||t->state==TASK_TERMINATED)snprintf(exitbuf,sizeof exitbuf,"%d",t->exit_status);
        printf("%-2d | %-24.24s | %-7ld | %-7ld | %-4s | %-6d | %s%-11s%s | %s\n",t->task_id,t->command,(long)t->pid,(long)t->parent_pid,t->internal_limit?"THR":t->is_background?"BG":"FG",t->worker_id,ui_state_color(t->state),get_state_name(t->state),ui_reset_color(),exitbuf);
    }
    if(!task_count)puts("No tasks submitted yet.");
    puts("--------------------------------------------------------------------------------------");
    pthread_mutex_unlock(&lock);
}
void display_task_output(int id){
    pthread_mutex_lock(&lock);
    if(id<1 || (size_t)id>task_count){puts("[Error] Task not found.");pthread_mutex_unlock(&lock);return;}
    Record *r=records[id-1];
    printf("[RESULT] Task #%d | %s | worker=%d | PID=%ld | PPID=%ld\n",id,get_state_name(r->pcb.state),r->pcb.worker_id,(long)r->pcb.pid,(long)r->pcb.parent_pid);
    printf("[METADATA] estimated burst=%d s | estimated memory=%d KB\n",r->pcb.burst_time,r->pcb.memory_size);
    if(r->pcb.state==TASK_COMPLETED||r->pcb.state==TASK_TERMINATED){
        printf("[STATUS] exit=%d signal=%d",r->pcb.exit_status,r->pcb.term_signal);
        if(r->pcb.worker_id)printf(" | elapsed wall=%.3f s",elapsed(r->started,r->ended));
        putchar('\n');
    }
    printf("[%s] %zu bytes captured (%zu retained)\n",r->pcb.internal_limit?"THREAD":"PIPE",r->received,r->used);
    if(r->used) {fwrite(r->output,1,r->used,stdout);if(r->output[r->used-1]!='\n')putchar('\n');}
    if(r->received>r->used)puts("[RESULT] output truncated; remaining pipe data drained/discarded.");
    pthread_mutex_unlock(&lock);
}
// Stop a task by its ID.
int terminate_task(int id){
    pthread_mutex_lock(&lock);
    if(id<1 || (size_t)id>task_count){puts("[Error] Task not found.");pthread_mutex_unlock(&lock);return -1;}
    Record *r=records[id-1];
    if(r->pcb.state!=TASK_READY && r->pcb.state!=TASK_RUNNING){printf("[Info] Task #%d is %s, not active.\n",id,get_state_name(r->pcb.state));pthread_mutex_unlock(&lock);return -1;}
    request_cancel_locked(r);printf("[CANCEL] Task #%d | SIGTERM for running child; queued tasks cancelled directly.\n",id);
    while(r->pcb.state==TASK_RUNNING)pthread_cond_wait(&changed,&lock);
    printf("[REAP] Task #%d -> %s (exit=%d, signal=%d)\n",id,get_state_name(r->pcb.state),r->pcb.exit_status,r->pcb.term_signal);
    pthread_mutex_unlock(&lock);return 0;
}
void display_worker_pool(void){
    pthread_mutex_lock(&lock);
    printf("[POOL] workers=%d | active=%zu | peak concurrent=%zu | queue nodes=%zu\n",WORKERS,active,peak,ready.depth);
    for(int i=0;i<WORKERS;++i)printf("Worker %d | %s | task=%d | finished=%zu\n",i+1,worker_task[i]?"BUSY":"IDLE",worker_task[i],worker_done[i]);
    printf("[MONITOR] events=%zu | flushed/processed=%zu | log=%s\n",event_count,logged,log_error?"unavailable":"task_manager.log + runtime_events.log");
    puts("[SYNC] pthread_mutex protects queue, PCB and output | semaphore grants dispatch slots");
    size_t from=event_count>12?event_count-12:0;for(size_t i=from;i<event_count;++i)puts(events[i % EVENT_CAP]);
    pthread_mutex_unlock(&lock);
}
void wait_all_tasks(void){
    pthread_mutex_lock(&lock);
    while (batch_active || active || ready.head) {
        pthread_cond_wait(&changed,&lock);
    }
    pthread_mutex_unlock(&lock);puts("[WAIT] All submitted tasks finished or cancelled.");
}
// Stop and clean up remaining tasks.
void shutdown_task_manager(void){
    pthread_mutex_lock(&lock);stopping=1;
    for(size_t i=0;i<task_count;++i)request_cancel_locked(records[i]);
    pthread_mutex_unlock(&lock);
    for(int i=0;i<WORKERS;++i)sem_post(&available);
    for(int i=0;i<WORKERS;++i)pthread_join(workers[i],NULL);  // Wait for workers before freeing shared task records.
    pthread_mutex_lock(&lock);monitor_stop=1;pthread_cond_broadcast(&changed);pthread_mutex_unlock(&lock);
    pthread_join(monitor,NULL);sem_destroy(&available);
    for (size_t i=0;i<task_count;++i) tracked_free(records[i],sizeof(Record));
    print_heap(stdout);
    if (log_error) fputs("[Warning] Could not write all log files.\n",stderr);
    pthread_cond_destroy(&changed);pthread_mutex_destroy(&lock);
    puts("[CLEANUP] All worker threads joined; monitor joined; child processes reaped; semaphore destroyed.");
}

void display_heap(void) {
    pthread_mutex_lock(&lock);
    print_heap(stdout);
    printf("[HEAP] %zu records retained for results, %zu ready nodes.\n",task_count,ready.depth);
    puts("The KB field is an estimate. The audit counts actual record and node bytes.");
    pthread_mutex_unlock(&lock);
}

/* Export only a settled snapshot. Waiting excludes all running intervals. */
int export_report(void) {
    pthread_mutex_lock(&lock);
    if (active || ready.head || batch_active || !task_count) {
        pthread_mutex_unlock(&lock);
        puts("[Error] Run tasks first and wait for completion with option 11.");
        return -1;
    }
    FILE *f = fopen("execution_report.txt","we");
    if (!f) {
        pthread_mutex_unlock(&lock);
        perror("execution_report.txt");
        return -1;
    }
    double waiting=0, turnaround=0, response=0;
    size_t completed=0;
    fprintf(f,"MiniOS-TM | Group 04 | Phase 3 | wall time in milliseconds\n");
    fprintf(f,"ID Policy PID      State       Exit Slices   Wait_ms    TAT_ms   Response_ms  Command\n");
    for (size_t i=0; i<task_count; ++i) {
        Record *r=records[i];
        double tat = elapsed(r->admitted,r->ended)*1000;
        double wait = tat - r->service*1000;  // Exclude every running interval, including resumed turns.
        double resp = r->slices ? elapsed(r->admitted,r->started)*1000 : -1;
        if (wait<0) wait=0;
        if (r->pcb.state == TASK_COMPLETED) {  // Only successful tasks contribute to the averages.
            waiting += wait;
            turnaround += tat;
            response += resp;
            ++completed;
        }
        fprintf(f,"%2d %-6s %-8ld %-11s %4d %6d %9.3f %9.3f %13.3f  %s\n",
                r->pcb.task_id,policy_name(r->policy),(long)r->pcb.pid,
                get_state_name(r->pcb.state),r->pcb.exit_status,r->slices,
                wait,tat,resp,r->pcb.command);
    }
    fprintf(f,"Completed %zu/%zu. Response -1 means never dispatched.\n",completed,task_count);
    if (completed) fprintf(f,"Mean (completed only) wait=%.3f ms turnaround=%.3f ms response=%.3f ms\n",
                           waiting/completed,turnaround/completed,response/completed);
    print_heap(f);
    int failed=ferror(f);
    if (fclose(f)) failed=1;
    pthread_mutex_unlock(&lock);
    if (failed) { puts("[Error] Report write failed."); return -1; }
    printf("[SAVED] execution_report.txt | completed=%zu/%zu\n",completed,task_count);
    return 0;
}
