/*
 * Darwin has no timerfd. Mesa 27's panfrost backend uses one only for its performance counter sessions, which are
 * not offered here: timerfd_create() fails, and the session with it.
 */
#ifndef REDWOOD_SYS_TIMERFD_H
#define REDWOOD_SYS_TIMERFD_H

#include <errno.h>
#include <time.h>

#define TFD_CLOEXEC     02000000
#define TFD_NONBLOCK    00004000

#include <sched.h>
#include <sys/types.h>

struct itimerspec {
	struct timespec it_interval;
	struct timespec it_value;
};

/* (Mesa 27's panfrost perf thread asks for real-time scheduling; Darwin has no sched_setscheduler) */
static inline int
sched_setscheduler(pid_t pid, int policy, const struct sched_param *param)
{
	(void)pid;
	(void)policy;
	(void)param;
	errno = ENOSYS;
	return -1;
}

static inline int
timerfd_create(int clockid, int flags)
{
	(void)clockid;
	(void)flags;
	errno = ENOSYS;
	return -1;
}

static inline int
timerfd_settime(int fd, int flags, const struct itimerspec *value, struct itimerspec *old)
{
	(void)fd;
	(void)flags;
	(void)value;
	(void)old;
	errno = ENOSYS;
	return -1;
}

#endif
