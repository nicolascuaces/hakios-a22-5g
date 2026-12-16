/*
 * tolog [NAME=VALUE...] PROGRAM [ARGUMENT...]: run a program (with those in its environment) and hand every line it prints (standard output and
 * error together) to the kernel as a line to keep (kern.redwood.say, "!" first), which the kernel
 * says again every minute: a job's own output is kept nowhere, and what it printed early in a run
 * would otherwise be in the middle of the log, which is not kept. The lines are said as they come;
 * the last one says how the program ended.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <sys/stat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/sysctl.h>
#include <sys/wait.h>

extern char **environ;

static int plain;       /* TOLOG_PLAIN=1: into the log once, not kept (for output too long to keep) */

static void
keep(const char *text)
{
	char line[200];

	snprintf(line, sizeof(line), "%s%s", plain ? "" : "!", text);
	sysctlbyname("kern.redwood.say", NULL, NULL, line, strlen(line));
}

/* tolog DIRECTORY: say once (not kept) every crash report (.ips) in it, line by line, long lines cut in pieces */
static int
dump_dir(const char *dir)
{
	DIR *d = opendir(dir);
	struct dirent *e;
	char path[1024], buffer[8192], piece[180], said[600];
	int files = 0;

	plain = 1;
	if (d == NULL) {
		snprintf(said, sizeof(said), "tolog: %s: %s", dir, strerror(errno));
		keep(said);
		return 1;
	}
	while ((e = readdir(d)) != NULL) {
		size_t n = strlen(e->d_name), used = 0;
		ssize_t got;
		int fd;

		if (n < 4 || strcmp(e->d_name + n - 4, ".ips") != 0) {
			continue;
		}
		snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
		if ((fd = open(path, O_RDONLY)) < 0) {
			continue;
		}
		files++;
		snprintf(said, sizeof(said), "crash: ==== %s", path);
		keep(said);
		while ((got = read(fd, buffer, sizeof(buffer))) > 0) {
			for (ssize_t i = 0; i < got; i++) {
				if (buffer[i] == '\n' || used == sizeof(piece) - 1) {
					piece[used] = 0;
					if (used != 0) {
						snprintf(said, sizeof(said), "crash: %s", piece);
						keep(said);
					}
					used = 0;
					if (buffer[i] == '\n') {
						continue;
					}
				}
				piece[used++] = buffer[i];
			}
		}
		if (used != 0) {
			piece[used] = 0;
			snprintf(said, sizeof(said), "crash: %s", piece);
			keep(said);
		}
		close(fd);
	}
	closedir(d);
	snprintf(said, sizeof(said), "tolog: %d crash reports in %s", files, dir);
	keep(said);
	return 0;
}

int
main(int argc, char **argv)
{
	posix_spawn_file_actions_t actions;
	int pipes[2], status = 0;
	char buffer[4096], line[512], said[600];
	size_t used = 0;
	ssize_t got;
	pid_t pid;

	while (argc > 1 && strchr(argv[1], '=') != NULL && argv[1][0] != '/') {
		putenv(argv[1]);
		argv++;
		argc--;
	}
	plain = getenv("TOLOG_PLAIN") != NULL;
	/* TOLOG_UID=501: run the program as that user (mobile), as SpringBoard would */
	if (getenv("TOLOG_UID") != NULL) {
		int uid = atoi(getenv("TOLOG_UID"));

		if (setgid(uid) != 0 || setuid(uid) != 0) {
			snprintf(said, sizeof(said), "tolog: cannot become uid %d: %s", uid, strerror(errno));
			keep(said);
			return 1;
		}
	}
	if (argc == 2) {
		struct stat sd;

		if (stat(argv[1], &sd) == 0 && S_ISDIR(sd.st_mode)) {
			return dump_dir(argv[1]);
		}
	}
	if (argc < 2 || pipe(pipes) != 0) {
		return 1;
	}
	posix_spawn_file_actions_init(&actions);
	posix_spawn_file_actions_adddup2(&actions, pipes[1], 1);
	posix_spawn_file_actions_adddup2(&actions, pipes[1], 2);
	posix_spawn_file_actions_addclose(&actions, pipes[0]);
	int spawned = posix_spawn(&pid, argv[1], &actions, NULL, argv + 1, environ);

	if (spawned != 0) {
		struct stat st;
		char mode[96] = "no stat";

		if (stat(argv[1], &st) == 0) {
			snprintf(mode, sizeof(mode), "mode %o size %lld uid %d", (unsigned)st.st_mode, (long long)st.st_size, (int)st.st_uid);
		} else {
			snprintf(mode, sizeof(mode), "stat: %s", strerror(errno));
		}
		snprintf(said, sizeof(said), "tolog: %s does not start: %s (%d); %s", argv[1], strerror(spawned), spawned, mode);
		keep(said);
		return 1;
	}
	close(pipes[1]);
	while ((got = read(pipes[0], buffer, sizeof(buffer))) > 0) {
		for (ssize_t i = 0; i < got; i++) {
			if (buffer[i] == '\n' || used == sizeof(line) - 1) {
				line[used] = 0;
				if (used != 0) {
					keep(line);
				}
				used = 0;
			} else {
				line[used++] = buffer[i];
			}
		}
	}
	if (used != 0) {
		line[used] = 0;
		keep(line);
	}
	waitpid(pid, &status, 0);
	snprintf(said, sizeof(said), "tolog: %s ended: %s %d", argv[1], WIFSIGNALED(status) ? "signal" : "exit",
	    WIFSIGNALED(status) ? WTERMSIG(status) : WEXITSTATUS(status));
	keep(said);
	return 0;
}
