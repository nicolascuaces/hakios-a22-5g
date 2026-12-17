/*
 * Bring-up aid: with boot-arg systrace set, describe every fatal-looking
 * exception a user thread takes, before it is delivered. There is no crash
 * reporter in this system, so this is the only place a crash is recorded.
 *
 * Besides the registers it prints the shared cache slide (most crashes are
 * inside system libraries: subtract the slide and look the address up in
 * the cache with "ipsw dyld a2s"), any text a register points at (the
 * library crash helpers leave their message in one) and the return
 * addresses found by walking the frame pointers.
 */

#include <arm/thread.h>
#include <kern/debug.h>
#include <kern/misc_protos.h>
#include <kern/startup.h>
#include <kern/processor.h>
#include <kern/sched_prim.h>
#include <kern/task.h>
#include <kern/thread.h>
#include <mach/exception_types.h>
#include <mach/machine/thread_status.h>
#include <string.h>
#include <vm/vm_map.h>
#include <vm/vm_shared_region.h>

extern char *proc_name_address(struct proc *p);

void user_exception_trace(exception_type_t exception, mach_exception_data_t code, mach_msg_type_number_t count, thread_t thread);

static TUNABLE(uint32_t, user_exception_trace_enabled, "systrace", 0);

static bool
plausible_user_address(uint64_t address)
{
	return address >= 0x100000000ULL && address < MACH_VM_MAX_ADDRESS;
}

void
user_exception_trace(exception_type_t exception, mach_exception_data_t code, mach_msg_type_number_t count, thread_t thread)
{
	static const unsigned message_registers[] = { 0, 1, 2, 3, 8, 16 };
	const arm_saved_state_t *state;
	vm_shared_region_t region;
	uint64_t frame[2], fp;
	uint32_t slide = 0;
	task_t task;
	struct proc *proc;

	if (!user_exception_trace_enabled || thread != current_thread()) {
		return;
	}
	if (exception != EXC_BAD_ACCESS && exception != EXC_BAD_INSTRUCTION && exception != EXC_ARITHMETIC &&
	    exception != EXC_BREAKPOINT) {
		return;
	}
	task = get_threadtask(thread);
	state = get_user_regs(thread);
	if (task == kernel_task || state == NULL || !is_saved_state64(state)) {
		return;
	}
	region = vm_shared_region_get(task);
	if (region != NULL) {
		slide = region->sr_slide;
		vm_shared_region_deallocate(region);
	}
	proc = get_bsdtask_info(task);

	printf("usertrap: %s[%d] exception %d code 0x%llx 0x%llx: pc 0x%llx lr 0x%llx sp 0x%llx, shared cache slide 0x%x\n",
	    proc ? proc_name_address(proc) : "?", proc ? proc_pid(proc) : -1, exception,
	    count > 0 ? (unsigned long long)code[0] : 0, count > 1 ? (unsigned long long)code[1] : 0,
	    (unsigned long long)get_saved_state_pc(state), (unsigned long long)get_saved_state_lr(state),
	    (unsigned long long)get_saved_state_sp(state), slide);

	for (unsigned i = 0; i < sizeof(message_registers) / sizeof(message_registers[0]); i++) {
		uint64_t value = (uint64_t)get_saved_state_reg(state, message_registers[i]);
		char text[128];
		vm_size_t length = 0;
		bool printable = true;

		if (!plausible_user_address(value)) {
			continue;
		}
		bzero(text, sizeof(text));
		(void)copyinstr((user_addr_t)value, text, sizeof(text) - 1, &length);
		for (unsigned c = 0; c < 6; c++) {
			printable = printable && text[c] >= 0x20 && text[c] < 0x7f;
		}
		if (printable) {
			printf("usertrap:   x%u -> \"%s\"\n", message_registers[i], text);
		}
	}

	fp = (uint64_t)get_saved_state_fp(state);
	for (int depth = 0; depth < 10 && plausible_user_address(fp) && (fp & 7) == 0; depth++) {
		if (copyin((user_addr_t)fp, frame, sizeof(frame)) != 0) {
			break;
		}
		printf("usertrap:   called from 0x%llx\n", (unsigned long long)frame[1]);
		if (frame[0] <= fp) {
			break;
		}
		fp = frame[0];
	}
}

/*
 * A program calls abort(): say which, and from where. The reason is usually an exception nobody
 * caught, or an assertion; the text of it goes to the program's standard error (boot-arg applog=1
 * puts that on the console), the stack is here.
 */
void user_abort_trace(void);

void
user_abort_trace(void)
{
	thread_t thread = current_thread();
	task_t task = get_threadtask(thread);
	const arm_saved_state_t *state = get_user_regs(thread);
	struct proc *proc = get_bsdtask_info(task);
	vm_shared_region_t region;
	uint64_t frame[2], fp;
	uint32_t slide = 0;

	if (task == kernel_task || state == NULL || !is_saved_state64(state)) {
		return;
	}
	region = vm_shared_region_get(task);
	if (region != NULL) {
		slide = region->sr_slide;
		vm_shared_region_deallocate(region);
	}
	printf("userabort: %s[%d] aborts, shared cache slide 0x%x; called from:", proc ? proc_name_address(proc) : "?",
	    proc ? proc_pid(proc) : -1, slide);
	fp = (uint64_t)get_saved_state_fp(state);
	for (int depth = 0; depth < 24 && plausible_user_address(fp) && (fp & 7) == 0; depth++) {
		if (copyin((user_addr_t)fp, frame, sizeof(frame)) != 0) {
			break;
		}
		printf(" 0x%llx", (unsigned long long)frame[1]);
		if (frame[0] <= fp) {
			break;
		}
		fp = frame[0];
	}
	printf("\n");
}

/*
 * Boot-args ustacks=NAME ustacks_at=SECONDS [ustacks_ms=MILLISECONDS]: that long after boot
 * (and then periodically) print where every thread of every process called NAME is -- pc, lr
 * and the return addresses up the stack. Shows what a daemon that "does nothing" waits for.
 * ustacks_now(NAME) does it at once: under QEMU, "qemu/touch.py stacks NAME" on the host.
 * The addresses are symbolized on the host (qemu/symstack.py).
 * The name "top" asks for something else: who has had the processor (see ustacks_top()).
 */
#include <kern/recount.h>
#include <kern/thread_call.h>
#include <kern/clock.h>
#include <kern/queue.h>
#include <pexpert/pexpert.h>

extern queue_head_t tasks;
extern lck_mtx_t tasks_threads_lock;

#define USTACKS_MAX_THREADS 96
#define USTACKS_MAX_FRAMES  14

static char ustacks_name[32];
static uint32_t ustacks_every;
static uint32_t ustacks_threads = USTACKS_MAX_THREADS;  /* boot-arg ustacks_threads=N: only the first N (1: the main thread) */
/*
 * Boot-arg ustacks_tname=TEXT: only the threads whose name has TEXT in it (ustacks_tname=coreanimation:
 * the window server's render-server and its other threads), each line with the thread's name and, in
 * the first, the time in microseconds of mach_absolute_time (as the "tl:" lines of tools/latency.py);
 * the lines are few enough then to go to the loader's log as well, where all of a long run is kept.
 * ustacks_tname=* takes every thread, named or not, and sends them to the loader's log too.
 */
static char ustacks_tname[32];
static uint32_t ustacks_count;          /* boot-arg ustacks_count=N: so many times, then no more (0: for ever) */
static thread_call_t ustacks_call;

extern void bsd_getthreadname(void *uth, char *buffer);

extern void loader_log_line(const char *line);

static void
ustacks_say(const char *line)
{
	printf("%s", line);
	if (ustacks_tname[0] != 0) {
		loader_log_line(line);
	}
}

static void
ustacks_task(task_t task, struct proc *proc)
{
	static struct {
		uint64_t tid, pc, lr, fp;
		int state;
		char name[64];          /* (bsd_getthreadname() copies MAXTHREADNAMESIZE, 64) */
	} snap[USTACKS_MAX_THREADS];
	char line[512];
	int at;
	vm_shared_region_t region;
	vm_map_t map, old_map;
	thread_t thread;
	uint32_t slide = 0;
	unsigned count = 0;

	task_lock(task);
	queue_iterate(&task->threads, thread, thread_t, task_threads) {
		const arm_saved_state_t *state = get_user_regs(thread);

		if (count == USTACKS_MAX_THREADS || count >= ustacks_threads || state == NULL || !is_saved_state64(state)) {
			continue;
		}
		snap[count].name[0] = 0;
		if (get_bsdthread_info(thread) != NULL) {
			bsd_getthreadname(get_bsdthread_info(thread), snap[count].name);
			snap[count].name[63] = 0;
		}
		if (ustacks_tname[0] != 0 && strcmp(ustacks_tname, "*") != 0 &&
		    strnstr(snap[count].name, ustacks_tname, sizeof(snap[count].name)) == NULL) {
			continue;
		}
		snap[count].tid = thread_tid(thread);
		snap[count].state = thread->state;
		snap[count].pc = get_saved_state_pc(state);
		snap[count].lr = get_saved_state_lr(state);
		snap[count].fp = get_saved_state_fp(state);
		count++;
	}
	map = task->map;
	if (map != VM_MAP_NULL) {
		vm_map_reference(map);
	}
	task_unlock(task);
	if (map == VM_MAP_NULL) {
		return;
	}
	region = vm_shared_region_get(task);
	if (region != NULL) {
		slide = region->sr_slide;
		vm_shared_region_deallocate(region);
	}
	clock_sec_t secs;
	clock_usec_t usecs;

	uint64_t nanos;

	clock_get_system_microtime(&secs, &usecs);
	absolutetime_to_nanoseconds(mach_absolute_time(), &nanos);
	snprintf(line, sizeof(line), "ustacks: %s[%d] %u threads, shared cache slide 0x%x, uptime %lu.%03u, at %llu\n",
	    proc_name_address(proc), proc_pid(proc), count, slide, (unsigned long)secs, (unsigned)usecs / 1000, nanos / 1000);
	ustacks_say(line);

	old_map = vm_map_switch(map);
	for (unsigned i = 0; i < count; i++) {
		uint64_t frame[2], fp = snap[i].fp;

		/* (a thread that runs shows where it last came into the kernel, not where it is) */
		at = snprintf(line, sizeof(line), "ustacks:  thread 0x%llx%s%s%s%s: 0x%llx 0x%llx", (unsigned long long)snap[i].tid,
		    snap[i].name[0] ? " \"" : "", snap[i].name, snap[i].name[0] ? "\"" : "",
		    (snap[i].state & TH_RUN) ? " (running)" : "", (unsigned long long)snap[i].pc, (unsigned long long)snap[i].lr);
		for (int depth = 0; depth < USTACKS_MAX_FRAMES && plausible_user_address(fp) && (fp & 7) == 0; depth++) {
			if (copyin((user_addr_t)fp, frame, sizeof(frame)) != 0) {
				break;
			}
			if (at < (int)sizeof(line) - 24) {
				at += snprintf(line + at, sizeof(line) - at, " 0x%llx", (unsigned long long)frame[1]);
			}
			if (frame[0] <= fp) {
				break;
			}
			fp = frame[0];
		}
		snprintf(line + at, sizeof(line) - at, "\n");
		ustacks_say(line);
	}
	vm_map_switch(old_map);
	vm_map_deallocate(map);
}

/*
 * ustacks_now("top"): the processes that have had the processor since this was last asked (the
 * first time: since boot), each with its share of that time. A system that feels slow is either
 * busy -- this says with what -- or waiting for something, and the two look the same on the screen.
 */
#define USTACKS_TOP_TASKS 512
#define USTACKS_TOP_LINES 12

static void
ustacks_top(void)
{
	static struct {
		int pid;
		uint64_t total;                 /* user + system time so far, in Mach time units */
		uint64_t used;                  /* ... of it since the last time */
		char name[33];                  /* as long as a process name gets (2 * MAXCOMLEN + 1) */
	} now[USTACKS_TOP_TASKS];
	static struct {
		int pid;
		uint64_t total;
	} before[USTACKS_TOP_TASKS];
	static unsigned before_count;
	static uint64_t before_when;
	uint64_t when = mach_absolute_time(), elapsed = when - before_when, elapsed_ns, busy = 0;
	unsigned count = 0;
	task_t task;

	lck_mtx_lock(&tasks_threads_lock);
	queue_iterate(&tasks, task, task_t, tasks) {
		struct proc *proc = get_bsdtask_info(task);
		struct recount_times_mach times;

		if (count == USTACKS_TOP_TASKS || proc == NULL) {
			continue;
		}
		times = recount_task_times(task);
		now[count].pid = proc_pid(proc);
		now[count].total = times.rtm_user + times.rtm_system;
		strlcpy(now[count].name, proc_name_address(proc), sizeof(now[count].name));
		count++;
	}
	lck_mtx_unlock(&tasks_threads_lock);

	/* a process that was not there the last time has used all it has since */
	for (unsigned i = 0; i < count; i++) {
		uint64_t earlier = 0;

		for (unsigned j = 0; j < before_count; j++) {
			if (before[j].pid == now[i].pid) {
				earlier = before[j].total;
				break;
			}
		}
		now[i].used = now[i].total - MIN(earlier, now[i].total);
		busy += now[i].used;
	}
	absolutetime_to_nanoseconds(elapsed, &elapsed_ns);
	printf("top: in the last %llu ms the processor was busy %llu%% of the time\n", elapsed_ns / NSEC_PER_MSEC,
	    elapsed ? busy * 100 / elapsed : 0);
	for (unsigned i = 0; i < count; i++) {
		before[i].pid = now[i].pid;
		before[i].total = now[i].total;
	}
	before_count = count;
	before_when = when;
	for (unsigned line = 0; line < USTACKS_TOP_LINES && count != 0 && elapsed != 0; line++) {
		unsigned most = 0;

		for (unsigned i = 1; i < count; i++) {
			if (now[i].used > now[most].used) {
				most = i;
			}
		}
		if (now[most].used * 1000 / elapsed == 0) {
			break;
		}
		printf("top:  %3llu.%llu%%  %s[%d]\n", now[most].used * 100 / elapsed, now[most].used * 1000 / elapsed % 10,
		    now[most].name, now[most].pid);
		now[most].used = 0;
	}
}

static void
ustacks_fire(__unused thread_call_param_t p0, __unused thread_call_param_t p1)
{
	static task_t found[8];
	unsigned count = 0;
	task_t task;

	if (strcmp(ustacks_name, "top") == 0) {
		ustacks_top();
		goto again;
	}
	lck_mtx_lock(&tasks_threads_lock);
	queue_iterate(&tasks, task, task_t, tasks) {
		struct proc *proc = get_bsdtask_info(task);

		if (count < 8 && proc != NULL && strncmp(proc_name_address(proc), ustacks_name, sizeof(ustacks_name)) == 0) {
			task_reference(task);
			found[count++] = task;
		}
	}
	lck_mtx_unlock(&tasks_threads_lock);
	if (count == 0) {
		printf("ustacks: no process called %s\n", ustacks_name);
	}
	for (unsigned i = 0; i < count; i++) {
		struct proc *proc = get_bsdtask_info(found[i]);

		if (proc != NULL) {
			ustacks_task(found[i], proc);
		}
		task_deallocate(found[i]);
	}
again:
	if (ustacks_count != 0 && --ustacks_count == 0) {
		return;
	}
	if (ustacks_every != 0) {
		uint64_t deadline;

		clock_interval_to_deadline(ustacks_every, NSEC_PER_MSEC, &deadline);
		thread_call_enter_delayed(ustacks_call, deadline);
	}
}

/* The same at once, for whoever asks (a debugging key sequence, see bsd/dev/redwood_virtio_input.c). */
void ustacks_now(const char *name);

void
ustacks_now(const char *name)
{
	strlcpy(ustacks_name, name, sizeof(ustacks_name));
	if (ustacks_call == NULL) {
		ustacks_call = thread_call_allocate(ustacks_fire, NULL);
	}
	thread_call_enter(ustacks_call);
}

static void
ustacks_init(void)
{
	uint32_t at = 0;
	uint64_t deadline;

	if (!PE_parse_boot_argn("ustacks", ustacks_name, sizeof(ustacks_name)) ||
	    !PE_parse_boot_argn("ustacks_at", &at, sizeof(at)) || at == 0) {
		return;
	}
	PE_parse_boot_argn("ustacks_ms", &ustacks_every, sizeof(ustacks_every));
	PE_parse_boot_argn("ustacks_threads", &ustacks_threads, sizeof(ustacks_threads));
	PE_parse_boot_argn("ustacks_tname", ustacks_tname, sizeof(ustacks_tname));
	PE_parse_boot_argn("ustacks_count", &ustacks_count, sizeof(ustacks_count));
	ustacks_call = thread_call_allocate(ustacks_fire, NULL);
	clock_interval_to_deadline(at, NSEC_PER_SEC, &deadline);
	thread_call_enter_delayed(ustacks_call, deadline);
}
STARTUP(EARLY_BOOT, STARTUP_RANK_LAST, ustacks_init);


/*
 * ksamp (tools/a22-ksample.py): kernel PC sampler. Boot-args ksamp_at=SECONDS ksamp_dur=SECONDS.
 * Every interrupt records the PC and LR of the interrupted code in a small lock-free table; at the end the
 * top entries are printed (unslid kernel addresses). Diagnostic only: off unless ksamp_at is given.
 */
#define KSAMP_SLOTS 8192
#define KSAMP_TOP   80

volatile int ksamp_on;
static uint64_t ksamp_key[4][KSAMP_SLOTS];
static uint32_t ksamp_cnt[4][KSAMP_SLOTS];
/*
 * Per processor (A22: cpu 1 and 2 are the Cortex-A76s, mtkloader's core_order 7 and 6; 0 and 3-6 are A55s): how many
 * samples, how many in user space, how many in the idle thread; and table 3, "th": which thread was running on which
 * processor -- cpu << 56 | pid << 40 | thread id -- with the thread's name taken when its slot is first used.
 */
#define KSAMP_CPUS  16
static uint32_t ksamp_cpu_total[KSAMP_CPUS], ksamp_cpu_user[KSAMP_CPUS], ksamp_cpu_idle[KSAMP_CPUS];
static char ksamp_th_name[KSAMP_SLOTS][24];
extern uint32_t sched_bigfirst;
extern uint64_t sched_bigfirst_taken;
#include <kern/recount.h>
/* each processor's idle time (mach units) when sampling began, from its own accounting, not the interrupts */
static uint64_t ksamp_idle0[KSAMP_CPUS], ksamp_began;

static uint64_t
ksamp_idle_now(int c)
{
	struct recount_usage usage;
	uint64_t idle = 0;

	if (c >= MAX_SCHED_CPUS || processor_array[c] == PROCESSOR_NULL) {
		return 0;
	}
	recount_processor_usage(&processor_array[c]->pr_recount, &usage, &idle);
	return idle;
}
extern void bsd_getthreadname(void *uth, char *buffer);
static uint32_t ksamp_total, ksamp_user, ksamp_lost;
static uint32_t ksamp_dur = 60;
static int ksamp_phase;
static thread_call_t ksamp_call;

static uint32_t
ksamp_add(int t, uint64_t v)
{
	uint32_t i = (uint32_t)(((v >> 2) * 0x9E3779B97F4A7C15ULL) >> 51);

	for (int n = 0; n < 16; n++, i = (i + 1) & (KSAMP_SLOTS - 1)) {
		uint64_t k = __atomic_load_n(&ksamp_key[t][i], __ATOMIC_RELAXED);
		if (k == 0) {
			uint64_t zero = 0;
			if (__atomic_compare_exchange_n(&ksamp_key[t][i], &zero, v, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
				k = v;
			} else {
				k = zero;
			}
		}
		if (k == v) {
			return __atomic_fetch_add(&ksamp_cnt[t][i], 1, __ATOMIC_RELAXED) == 0 ? i + 1 : 0;
		}
	}
	__atomic_fetch_add(&ksamp_lost, 1, __ATOMIC_RELAXED);
	return 0;
}

void
ksamp_hit(uint64_t pc, uint64_t lr, int is_user)
{
	thread_t th = current_thread();
	int cpu = cpu_number() & (KSAMP_CPUS - 1);
	uint32_t fresh;

	__atomic_fetch_add(&ksamp_total, 1, __ATOMIC_RELAXED);
	__atomic_fetch_add(&ksamp_cpu_total[cpu], 1, __ATOMIC_RELAXED);
	if (th == current_processor()->idle_thread) {
		__atomic_fetch_add(&ksamp_cpu_idle[cpu], 1, __ATOMIC_RELAXED);
	} else {
		fresh = ksamp_add(3, (1ULL << 62) | ((uint64_t)cpu << 56) | ((uint64_t)((uint32_t)task_pid(get_threadtask(th)) & 0xffff) << 40) |
		    (thread_tid(th) & 0xffffffffffULL));
		if (fresh != 0) {
			char name[64];

			bsd_getthreadname(get_bsdthread_info(th), name);
			strlcpy(ksamp_th_name[fresh - 1], name, sizeof(ksamp_th_name[0]));
		}
	}
	if (is_user) {
		__atomic_fetch_add(&ksamp_cpu_user[cpu], 1, __ATOMIC_RELAXED);
		__atomic_fetch_add(&ksamp_user, 1, __ATOMIC_RELAXED);
		ksamp_add(2, (1ULL << 62) | ((uint64_t)(uint32_t)task_pid(current_task()) << 40) | (pc >> 12));
		return;
	}
	ksamp_add(0, pc);
	if (lr != 0) {
		ksamp_add(1, lr);
	}
}

static void
ksamp_print(void)
{
	static const char *const name[4] = { "pc", "lr", "up", "th" };

	printf("ksamp: total %u, user %u, kernel %u, lost %u\n", ksamp_total, ksamp_user, ksamp_total - ksamp_user, ksamp_lost);
	printf("ksamp: bigfirst %#x, %llu threads sent to an idle big core\n", sched_bigfirst, sched_bigfirst_taken);
	for (int c = 0; c < KSAMP_CPUS; c++) {
		if (ksamp_cpu_total[c] != 0) {
			uint64_t span = mach_absolute_time() - ksamp_began, idle = ksamp_idle_now(c) - ksamp_idle0[c];

			printf("ksamp: cpu %d total %u user %u idle %u, busy %llu%% of the time\n", c, ksamp_cpu_total[c], ksamp_cpu_user[c],
			    ksamp_cpu_idle[c], span != 0 && idle < span ? (unsigned long long)(100 * (span - idle) / span) : 0ULL);
		}
	}
	for (int t = 0; t < 4; t++) {
		for (int r = 0; r < KSAMP_TOP; r++) {
			uint32_t best = 0, bi = 0;
			for (uint32_t i = 0; i < KSAMP_SLOTS; i++) {
				if (ksamp_cnt[t][i] > best) {
					best = ksamp_cnt[t][i];
					bi = i;
				}
			}
			if (best == 0) {
				break;
			}
			if (t == 3) {
				uint64_t k = ksamp_key[t][bi];

				printf("ksamp: th %u cpu %u pid %u tid %llu %s\n", best, (unsigned)((k >> 56) & 0x3f), (unsigned)((k >> 40) & 0xffff),
				    (unsigned long long)(k & 0xffffffffffULL), ksamp_th_name[bi]);
			} else {
				printf("ksamp: %s %u 0x%llx\n", name[t], best, (unsigned long long)ksamp_key[t][bi]);
			}
			ksamp_cnt[t][bi] = 0;
		}
	}
	printf("ksamp: end\n");
}

static void
ksamp_fire(__unused thread_call_param_t p0, __unused thread_call_param_t p1)
{
	uint64_t deadline;

	if (ksamp_phase == 0) {
		ksamp_phase = 1;
		for (int c = 0; c < KSAMP_CPUS; c++) {
			ksamp_idle0[c] = ksamp_idle_now(c);
		}
		ksamp_began = mach_absolute_time();
		ksamp_on = 1;
		printf("ksamp: sampling for %u s\n", ksamp_dur);
		clock_interval_to_deadline(ksamp_dur, NSEC_PER_SEC, &deadline);
		thread_call_enter_delayed(ksamp_call, deadline);
	} else {
		ksamp_on = 0;
		ksamp_print();
	}
}

static void
ksamp_init(void)
{
	uint32_t at = 0;
	uint64_t deadline;

	if (!PE_parse_boot_argn("ksamp_at", &at, sizeof(at)) || at == 0) {
		return;
	}
	PE_parse_boot_argn("ksamp_dur", &ksamp_dur, sizeof(ksamp_dur));
	ksamp_call = thread_call_allocate(ksamp_fire, NULL);
	clock_interval_to_deadline(at, NSEC_PER_SEC, &deadline);
	thread_call_enter_delayed(ksamp_call, deadline);
}
STARTUP(EARLY_BOOT, STARTUP_RANK_LAST, ksamp_init);

/* The current thread on processor `cpu` from now on, for drivers under bsd/ (redwood_himax.c: himax_cpu=N); where it runs after */
int redwood_bind_to_cpu(uint32_t cpu);

int
redwood_bind_to_cpu(uint32_t cpu)
{
	if (cpu < MAX_SCHED_CPUS && processor_array[cpu] != PROCESSOR_NULL) {
		thread_bind(processor_array[cpu]);
		thread_block(THREAD_CONTINUE_NULL);
	}
	return cpu_number();
}
