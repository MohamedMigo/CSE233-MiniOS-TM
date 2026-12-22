"""End-to-end tests invoked in an isolated directory by run.py."""
import csv
from pathlib import Path
import re
import subprocess
import time


def run(data="", *args):
    p = subprocess.run(["./minios_tm", *args], input=data, text=True, timeout=15,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=True)
    assert "live=0 bytes" in p.stdout, p.stdout[-800:]
    return p.stdout


def passed(label):
    print("[PASS] " + label, flush=True)


def order(out, policy):
    return re.findall(r"\[DISPATCH\] " + policy + r" task=(\d+)", out)


history = Path("task_manager.log")
report = Path("execution_report.txt")
demo = run("", "--demo")
assert order(demo, "FCFS") == ["1", "2", "3"]
assert order(demo, "SJF") == ["5", "6", "4"]
passed("FCFS and SJF use different queue orders for the same file")

rr = order(demo, "RR")
assert rr[:4] == ["7", "8", "7", "8"], rr
log = history.read_text()
for task, label in [(7, "A"), (8, "B")]:
    lines = [s for s in log.splitlines() if f"Task #{task} " in s]
    assert sum("child launched" in s for s in lines) == 1
    assert any("SIGSTOP" in s for s in lines) and any("SIGCONT" in s for s in lines)
    assert len(set(re.findall(r"PID=([1-9]\d*)", "\n".join(lines)))) == 1
    assert demo.count(f"start {label}\ndone {label}") == 1
passed("RR rotates real children, preserving each PID and pipe")

assert "FIFO=10 LRU=9 faults" in demo
assert "allocations=16 frees=16 live=0" in demo
assert "Completed 8/8" in report.read_text()
rows = [line.split() for line in report.read_text().splitlines() if line[:2].strip().isdigit()]
assert len(rows) == 8
for row in rows:
    wait, tat, response = map(float, row[6:9])
    assert 0 <= response <= wait + 0.01 and wait <= tat
passed("Default page totals, heap balance and per-task report times")

Path("ties.txt").write_bytes(b"# comment\r\n3|3|echo a\r\n1|2|echo b\r\n1|5|echo c")
o = run("12\n2\nties.txt\n11\n8\n2\n5\n")
assert order(o, "SJF") == ["2", "3", "1"] and "\nb\n" in o
assert history.read_text().startswith(log) and len(history.read_text()) > len(log)
passed("Stable SJF ties, CRLF input, output lookup and append-only history")

for bad in ["-1|8|true", "1|0|true", "invalid", "1|16|echo 'oops", "1|2|"+"a"*520]:
    Path("bad.txt").write_text("1|4|echo first\n" + bad)
    o = run("12\n1\nbad.txt\n14\n5\n")
    assert "[Error]" in o and "[DISPATCH]" not in o and "allocations=0" in o
passed("Reject malformed batches without partial execution")

o = run("13\n1\n1 1 2 2 1\n13\n3\n1 2 3 1 4 1\n13\n2\n1 x\n5\n")
assert "FIFO=3 LRU=3 faults" in o and "FIFO=5 LRU=4 faults" in o
with open("page_results.csv") as f:
    rows = list(csv.reader(f))
assert len(rows)==3 and rows[-1]==["3","6","5","4","1 2 3 1 4 1"]
passed("Single-frame, policy difference, invalid input and CSV persistence")

Path("full.txt").write_text("1|1|true\n"*50)
o = run("10\n8\n11\n12\n1\nfull.txt\n5\n")
assert "enough free task IDs" in o and "[DISPATCH]" not in o
passed("Capacity check leaves existing tasks intact")

Path("long.txt").write_text("1|1|sleep 10\n"*2)
p = subprocess.Popen(["./minios_tm"], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                     stderr=subprocess.STDOUT, text=True)
p.stdin.write("12\n3\n100\nlong.txt\n")
p.stdin.flush()
deadline = time.monotonic()+5
while "SIGSTOP" not in Path("runtime_events.log").read_text():
    if time.monotonic() > deadline:
        p.communicate("5\n",timeout=3)
        raise AssertionError("RR child never stopped")
    time.sleep(.01)
o, _ = p.communicate("4\n1\n4\n2\n11\n15\n5\n", timeout=5)
assert p.returncode==0 and "live=0 bytes" in o and "Completed 0/2" in report.read_text()
assert report.read_text().count("TERMINATED")==2
passed("Cancel a paused and a running RR task, then reap and release both")

Path("failure.txt").write_text("1|1|false\n2|64|echo survivor\n")
o = run("12\n1\nfailure.txt\n11\n15\n8\n2\n5\n")
assert "completed=1/2" in o and "\nsurvivor\n" in o and "TERMINATED" in report.read_text()
passed("A failed task does not block the next job")
print("[PASS] All 9 Phase 3 integration tests passed on Linux.")
