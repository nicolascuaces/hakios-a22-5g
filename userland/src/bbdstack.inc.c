/*
 * Boot-arg bbd_stack=1 (A22, works with GL as well as Metal): a sampling profiler of backboardd's own threads with
 * their CALL CHAINS. Every ~1.5 ms each thread not waiting in the kernel is stopped for a moment: its pc, lr and
 * then the frame-pointer chain (up to BBS_DEPTH frames). Identical chains are counted together; every ~30 s the
 * busiest ones go to the kernel's log as "bbdstk COUNT: I:OFF I:OFF ...", leaf first, I = an image of the
 * "bbdimg I NAME" lines, OFF = hex offset into that image (for the disassembly on the host).
 */
#include <mach/thread_act.h>

#define BBS_DEPTH 10
#define BBS_SLOTS 2048
static struct { uint64_t hash; uint32_t count, n; uintptr_t frame[BBS_DEPTH]; } bbs_slots[BBS_SLOTS];
static uint64_t bbs_samples, bbs_waiting, bbs_full;

static void
bbs_add(const uintptr_t *frame, unsigned n)
{
	uint64_t h = 1469598103934665603ull;

	for (unsigned i = 0; i < n; i++) {
		h = (h ^ frame[i]) * 1099511628211ull;
	}
	for (unsigned i = (unsigned)(h % BBS_SLOTS), k = 0; k < BBS_SLOTS; k++, i = (i + 1) % BBS_SLOTS) {
		if (bbs_slots[i].count == 0) {
			bbs_slots[i].hash = h;
			bbs_slots[i].n = n;
			memcpy(bbs_slots[i].frame, frame, n * sizeof(frame[0]));
		}
		if (bbs_slots[i].hash == h) {
			bbs_slots[i].count++;
			return;
		}
	}
	bbs_full++;
}

static void
bbs_report(void)
{
	static const char *images[48];
	static unsigned nimages, said_images;
	static bool picked[BBS_SLOTS];

	keep_line("bbdstk: %llu samples on the CPU, %llu waiting in the kernel, %llu not kept (table full)", bbs_samples,
	    bbs_waiting, bbs_full);
	memset(picked, 0, sizeof(picked));
	for (int top = 0; top < 14; top++) {
		unsigned best = BBS_SLOTS;
		char line[190];
		int len;

		for (unsigned i = 0; i < BBS_SLOTS; i++) {
			if (bbs_slots[i].count != 0 && !picked[i] && (best == BBS_SLOTS || bbs_slots[i].count > bbs_slots[best].count)) {
				best = i;
			}
		}
		if (best == BBS_SLOTS || bbs_slots[best].count < 20) {
			break;
		}
		picked[best] = true;
		len = snprintf(line, sizeof(line), "%u:", bbs_slots[best].count);
		for (unsigned f = 0; f < bbs_slots[best].n && len < (int)sizeof(line) - 16; f++) {
			Dl_info info;
			uintptr_t a = bbs_slots[best].frame[f];

			if (a != 0 && dladdr((void *)a, &info) && info.dli_fname != NULL) {
				unsigned k;
				for (k = 0; k < nimages && images[k] != info.dli_fname; k++) {
				}
				if (k == nimages && k < 48) {
					images[nimages++] = info.dli_fname;
				}
				len += snprintf(line + len, sizeof(line) - len, " %u:%lx", k, (unsigned long)(a - (uintptr_t)info.dli_fbase));
			} else {
				len += snprintf(line + len, sizeof(line) - len, " ?:%lx", (unsigned long)a);
			}
		}
		keep_line("bbdstk %s", line);
	}
	for (; said_images < nimages; said_images++) {
		const char *slash = strrchr(images[said_images], '/');
		keep_line("bbdimg %u %s", said_images, slash ? slash + 1 : images[said_images]);
	}
}

static void *
bbs_main(void *unused)
{
	thread_t self = mach_thread_self();

	(void)unused;
	sleep(20);                       /* the boot's own work is not what is being looked for */
	for (uint64_t round = 1;; round++) {
		thread_act_array_t threads;
		mach_msg_type_number_t count;

		usleep(1500);
		if (task_threads(mach_task_self(), &threads, &count) != KERN_SUCCESS) {
			continue;
		}
		for (unsigned i = 0; i < count; i++) {
			if (threads[i] != self && thread_suspend(threads[i]) == KERN_SUCCESS) {
				arm_thread_state64_t state;
				mach_msg_type_number_t n = ARM_THREAD_STATE64_COUNT;

				if (thread_get_state(threads[i], ARM_THREAD_STATE64, (thread_state_t)&state, &n) == KERN_SUCCESS) {
					uintptr_t pc = (uintptr_t)arm_thread_state64_get_pc(state), frame[BBS_DEPTH];
					uintptr_t sp = (uintptr_t)arm_thread_state64_get_sp(state);
					uintptr_t fp = (uintptr_t)arm_thread_state64_get_fp(state);
					uint32_t insn = 0;
					unsigned depth = 0;

					if (pc == 0 || (memcpy(&insn, (void *)(pc - 4), 4), insn == 0xd4001001)) {
						bbs_waiting++;                  /* just after an svc: waiting, not working */
					} else {
						bbs_samples++;
						frame[depth++] = pc;
						frame[depth++] = (uintptr_t)arm_thread_state64_get_lr(state);
						while (depth < BBS_DEPTH && fp >= sp && fp < sp + (1u << 20) && (fp & 7) == 0) {
							uintptr_t next = ((uintptr_t *)fp)[0], ret = ((uintptr_t *)fp)[1];

							if (ret == 0) {
								break;
							}
							frame[depth++] = ret;
							if (next <= fp) {
								break;
							}
							fp = next;
						}
						bbs_add(frame, depth);
					}
				}
				thread_resume(threads[i]);
			}
			mach_port_deallocate(mach_task_self(), threads[i]);
		}
		vm_deallocate(mach_task_self(), (vm_address_t)threads, count * sizeof(thread_t));
		if (round % 12000 == 0) {
			bbs_report();
		}
	}
	return NULL;
}
