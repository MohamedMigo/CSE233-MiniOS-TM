# تشغيل MiniOS-TM على Ubuntu أو WSL2

من المجلد اللي فيه Makefile شغّل الأوامر دي. الاختبارات بتشتغل في مجلدات مؤقتة، والديمو بيكتب تقرير جديد في مجلد التشغيل.

```bash
make
make test
make demo
./minios_tm
```

## تجربة الجدولة من القائمة

1. اختار 12، ثم 1 لتجربة FCFS. اضغط Enter عند مسار الملف لاستخدام المثال، ثم اختار 11 لانتظار انتهاء الدفعة.
2. كرر الخطوات مع 2 لتجربة SJF. بص على سطور DISPATCH. ترتيب التشغيل بيتغير من A B C إلى B C A. جدول المهام في اختيار 3 بيعرض الصفوف بترتيب رقم المهمة.
3. جرب 12 ثم 3 لتشغيل Round Robin. اكتب 100 ملّي ثانية، واقبل الملف الافتراضي، ثم اختار 11 وبعدها 9. دور على SIGSTOP وSIGCONT لنفس رقم العملية.
4. اختار 13، ثم 3 فريمات، واضغط Enter عند طلب الصفحات. في المثال ده FIFO سجلت 10 أخطاء صفحات وLRU سجلت 9.
5. اختار 14 لمراجعة الذاكرة، ثم 15 لتصدير التقرير، ثم 5 للخروج وتحرير سجلات النتائج.

## قراءة النتائج

```bash
cat execution_report.txt
grep 'child launched' runtime_events.log
grep -E 'SIGSTOP|SIGCONT' runtime_events.log
```

الملف runtime_events.log بيتكتب من جديد مع كل تشغيل. الملف task_manager.log بيحتفظ بسجل الأحداث عبر الجلسات. شغّل ملفات مهام موثوق فيها بس لأن الأوامر بتشتغل بصلاحياتك.

## تتبع الكود

- [main.c](src/main.c) بيبدأ البرنامج ويختار الإجراء حسب رقم القائمة.
- [storage.c](src/storage.c) بيقرأ المدخلات ويتحقق من صيغة كل سطر.
- [scheduler.c](src/scheduler.c) بيحدد مكان كل مهمة في طابور الانتظار.
- [process_mgr.c](src/process_mgr.c) فيه تشغيل العمليات والتزامن والتسجيل وحساب الأوقات.
- [memory.c](src/memory.c) بيقارن سياسات استبدال الصفحات.
- [ui.c](src/ui.c) مسؤول عن عرض القائمة والألوان.

<details>
<summary>دليل المرحلة الأولى للإصدار القديم v2.0</summary>

# دليل التسليم والمناقشة - MiniOS-TM v2 (Modern C11)

## قبل التسليم

1. افتح Ubuntu أو Ubuntu على WSL2 (مش Windows CMD / PowerShell لوحده).
2. فك ملف ZIP ثم افتح Terminal داخل المجلد.
3. نفّذ `make` ثم `make test` ثم `./minios_tm`.
4. خذ Screenshots حقيقية من Terminal بتاعك، خصوصًا الأربع حالات في مجلد `evidence`.
5. ارفع ZIP واحد فقط من حساب Team Leader على Canvas قبل الموعد المحدد.

## العرض العملي السريع

**Demo 1 - Foreground**

- اختار `1`، ثم اكتب `echo MiniOS_OK`، ثم `1` للـ Burst، ثم `64` للـ Memory.
- اختار `3` علشان تعرض الـ Task Table.
- اشرح: `fork()` بيعمل Child، و`getpid()/getppid()` بيعرضوا العلاقة، و`execvp()` بيشغّل `echo`، و`waitpid()` بيخلي الـ Parent يستنى النتيجة.

**Demo 2 - Background**

- اختار `2`، ثم `sleep 30`، ثم `30`، ثم `256`.
- اختار `3`: العملية RUNNING والـ Parent لسه قادر يستقبل أوامر.
- اشرح: `waitpid(..., WNOHANG)` بيراجع الحالة من غير ما يوقف الـ Parent.

**Demo 3 - Termination**

- اختار `4` وأدخل Task ID الظاهر للـ `sleep 30`.
- اختار `3`: هتلاقي حالة العملية TERMINATED و `SIG15`.
- اشرح: `kill(pid, SIGTERM)` بيبعت إشارة، وبعدها `waitpid()` بيجمع حالة خروج الـ Child علشان ما يفضلش Zombie.

**Demo 4 - Background completes by itself**

- اختار `2`، واكتب `sleep 2`، ثم `2` و `128`.
- بعد حوالي 3 ثواني اختار `3`، وهتلاقي COMPLETED.
- اختار `5` للخروج وتنظيف أي Process لسه شغال.

## أسئلة مهمة جدًا للدكتور

**Q1: What is the difference between fork() and execvp()?**  
`fork()` creates a new child process. `execvp()` replaces the program running in that child with a Linux command.

**Q2: What are getpid() and getppid()?**  
`getpid()` returns the current process ID. `getppid()` returns its parent process ID.

**Q3: What is the difference between foreground and background tasks?**  
Foreground waits until completion. Background allows the parent to continue accepting commands.

**Q4: Why use waitpid() instead of sleep()?**  
`waitpid()` waits for a *specific child* and collects its real exit status. `sleep()` only pauses for a time.

**Q5: What does WNOHANG mean?**  
It makes `waitpid()` return immediately if the child is still running instead of blocking the parent.

**Q6: What is a zombie process?**  
A child that has finished but whose parent has not yet collected the exit status. We call `waitpid()` to reap completed children.

**Q7: What does kill(pid, SIGTERM) do?**  
It requests graceful termination of the selected process. Then the parent calls `waitpid()` and records the final status.

**Q8: Why is this part of the approved project?**  
Our MiniOS-TM manages real Linux tasks through a CLI and TaskPCB. The process management module is the base for IPC, threads, scheduling and memory in future phases.

**Q9: Does the Burst Time change actual CPU scheduling now?**  
No. In Phase 1 it is task metadata. Actual scheduling will be developed in later phases.

**Q10: Does Phase 1 support real-time continuous process monitoring?**  
It checks background task completion on each menu refresh or new action, plus cleanup. A completed child may temporarily wait for the next check; full asynchronous reaping is not implemented here.

## إضافات Modern C11
- اختيار 6: Live Monitor يراجع حالات العمليات 1-15 مرة باستخدام waitpid(WNOHANG).
- اختيار 7: System-call Inspector يشرح Linux process calls.
- الألوان بتظهر في Interactive Terminal؛ ويمكن إيقافها بـ NO_COLOR=1 ./minios_tm.
- واجهة المستخدم في src/ui.c منفصلة عن إدارة العمليات في src/process_mgr.c.
- الاختبارات السبعة: make test.
- الـLive Monitor مش Thread ولا asynchronous reaper (الميزات دي لمراحل قادمة).

</details>
