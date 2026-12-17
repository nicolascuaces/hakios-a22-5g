/*
 * Darwin has no eventfd. Mesa 27's kbase backend (src/panfrost/lib/kmod/kbase_kmod.c) is built for PanVK, which
 * calls into it, but never chosen here: kbase is a Linux /dev/mali node. These are never reached.
 */
#ifndef REDWOOD_SYS_EVENTFD_H
#define REDWOOD_SYS_EVENTFD_H

#include <errno.h>
#include <stdint.h>

typedef uint64_t eventfd_t;

#define EFD_SEMAPHORE   00000001
#define EFD_CLOEXEC     02000000
#define EFD_NONBLOCK    00004000

static inline int
eventfd(unsigned int initval, int flags)
{
	(void)initval;
	(void)flags;
	errno = ENOSYS;
	return -1;
}

static inline int
eventfd_read(int fd, eventfd_t *value)
{
	(void)fd;
	(void)value;
	errno = ENOSYS;
	return -1;
}

static inline int
eventfd_write(int fd, eventfd_t value)
{
	(void)fd;
	(void)value;
	errno = ENOSYS;
	return -1;
}

#endif
