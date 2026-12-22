"""Integration tests against the real Linux executable; no mocked processes."""
import subprocess, time, re, pathlib

def run(data, timeout=15):
    return subprocess.run(['./minios_tm'],input=data,text=True,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,check=True,timeout=timeout).stdout

def need(out,*parts):
    for p in parts:
        assert p in out, f'Missing {p!r}\n{out[-4000:]}'

def submit(cmd,bg=True): return f'{2 if bg else 1}\n{cmd}\n1\n64\n'
def ok(n,name): print(f'[PASS {n:02}] {name}',flush=True)

o=run(submit('echo "HELLO IPC"',False)+'3\n5\n');need(o,'HELLO IPC','[PIPE] 10 bytes','COMPLETED','child PID=','PPID=');ok(1,'Foreground fork, execve, pipe capture and wait status')
o=run(submit('sh -c "echo OUT; echo ERR >&2; exit 7"',False)+'5\n');need(o,'OUT\nERR','exit code 7','TERMINATED');ok(2,'Both stdout and stderr + nonzero exit status')
o=run(submit('missing_min_os_test_998877',False)+'5\n');need(o,'executable not found','exit code 127');ok(3,'Missing executable returns 127')
# Four jobs: three workers, at least one queued. Test a stable state after a short pause.
p=subprocess.Popen(['./minios_tm'],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True)
p.stdin.write(submit('sleep 2')*4);p.stdin.flush();time.sleep(.25)
p.stdin.write('3\n9\n11\n3\n9\n5\n');p.stdin.flush();o,_=p.communicate(timeout=12);assert p.returncode==0
need(o,'peak concurrent=3','active=3','queue nodes=1','READY','[WAIT] All submitted tasks finished','finished=');assert len(re.findall(r'\| COMPLETED\s+\| 0',o))>=4;ok(4,'Three concurrent workers, fourth READY, all complete')
o=run(submit('echo BACKGROUND_IPC')+'11\n8\n1\n5\n');need(o,'BACKGROUND_IPC\n','[PIPE] 15 bytes','COMPLETED');ok(5,'Background output retrieved from the pipe')
p=subprocess.Popen(['./minios_tm'],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True)
p.stdin.write(submit('sleep 30')*4);p.stdin.flush();time.sleep(.3)
p.stdin.write('4\n4\n4\n1\n3\n5\n');p.stdin.flush();o,_=p.communicate(timeout=12);assert p.returncode==0;need(o,'Task #4 -> TERMINATED (exit=125, signal=0)','Task #1 -> TERMINATED (exit=143, signal=15)','SIG15','All worker threads joined');ok(6,'Cancel queued task, SIGTERM running child, shutdown joins workers')
o=run('10\n100\n11\n8\n1\n5\n');need(o,'sum(1..100) = 5050','[THREAD]','COMPLETED');ok(7,'Internal computation on a POSIX worker thread')
o=run(submit('head -c 100000 /dev/zero',False)+'5\n');need(o,'100000 bytes captured (8192 retained)','output truncated','COMPLETED');ok(8,'Large pipe output drained without deadlock; bounded retention')
o=run(submit('sleep 1')+'6\n3\n3\n9\n5\n');need(o,'[MONITOR] Snapshot 3/3','COMPLETED','result collected');log=pathlib.Path('runtime_events.log').read_text();need(log,'enqueued under mutex','sem_wait acquired','child launched','result collected');ok(9,'Timed view and asynchronous monitor/logger event flush')
o=run(submit('true')*45+'11\n9\n3\n5\n');assert len(re.findall(r'\| COMPLETED\s+\| 0',o))==45;need(o,'queue nodes=0','All worker threads joined');ok(10,'Stress test: 45 queued tasks, no lost jobs')
o=run(submit('sleep 20')*3+'5\n');need(o,'All worker threads joined','child processes reaped');log=pathlib.Path('runtime_events.log').read_text();need(log,'TERMINATED');ok(11,'Immediate exit cancels pending work and cleans up')
print('[PASS] All 11 Phase 2 integration tests passed on Linux.')
