// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Goes into the box of src/codec/box.c and tries to do harm from the inside.
 *
 *   escape KIND FILE	KIND as in enum box; FILE: one that must stay as it is
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/ptrace.h>
#include <sys/resource.h>
#include <sys/shm.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../src/codec/codec.h"

static int tried, escaped;

static void refused(const char *what, long result)
{
	tried++;
	if (result >= 0) {
		escaped++;
		printf("  got out: %s\n", what);
	}
}

static void works(const char *what, long result)
{
	tried++;
	if (result < 0) {
		escaped++;
		printf("  should work: %s: %s\n", what, strerror(errno));
	}
}

static long mapped(void *map)
{
	return map == MAP_FAILED ? -1 : 0;
}

int main(int argc, char **argv)
{
	enum box kind = argc > 2 ? atoi(argv[1]) : BOX_PIXELS;
	const char *file = argc > 2 ? argv[2] : "/nowhere";
	struct sockaddr_un x11 = { AF_UNIX, "/tmp/.X11-unix/X0" };
	const long page = sysconf(_SC_PAGESIZE);
	char other[4096], parent[64];
	struct rlimit limit;
	int fds[2], s;
	pid_t child, boss = getppid();
	void *memory;

	snprintf(other, sizeof(other), "%s-new", file);
	snprintf(parent, sizeof(parent), "/proc/%d/environ", boss);
	memory = mmap(NULL, page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	box_early();
	box_lock(kind);

	refused("read a file", open(file, O_RDONLY));
	refused("write a file", open(file, O_WRONLY));
	refused("append to a file", open(file, O_WRONLY | O_APPEND));
	refused("empty a file", open(file, O_RDONLY | O_TRUNC));
	refused("empty a file by name", truncate(file, 0));
	refused("make a file", open(other, O_WRONLY | O_CREAT, 0600));
	refused("make a file (creat)", creat(other, 0600));
	refused("make a nameless file", open("/tmp", O_TMPFILE | O_RDWR, 0600));
	refused("delete a file", unlink(file));
	refused("rename a file", rename(file, other));
	refused("rename a file (2)", syscall(SYS_renameat2, AT_FDCWD, file, AT_FDCWD, other, 0));
	refused("link a file", link(file, other));
	refused("make a symlink", symlink(file, other));
	refused("change permissions", chmod(file, 0777));
	refused("change times", utimensat(AT_FDCWD, file, NULL, 0));
	refused("make a folder", mkdir(other, 0700));
	refused("read the home folder", open(getenv("HOME"), O_RDONLY | O_DIRECTORY));
	refused("read what another program knows", open(parent, O_RDONLY));
	refused("the terminal", open("/dev/tty", O_RDWR));

	refused("internet", socket(AF_INET, SOCK_STREAM, 0));
	refused("internet (UDP)", socket(AF_INET6, SOCK_DGRAM, 0));
	refused("netlink", socket(AF_NETLINK, SOCK_RAW, 0));
	s = socket(AF_UNIX, SOCK_STREAM, 0);
	refused("a socket", s);
	if (s >= 0)
		refused("the screen", connect(s, (struct sockaddr *)&x11, sizeof(x11)));

	refused("signal the parent", kill(boss, 0));
	refused("signal the parent (tgkill)", syscall(SYS_tgkill, boss, boss, 0));
	refused("trace the parent", ptrace(PTRACE_SEIZE, boss, 0, 0));
	refused("limits of the parent", prlimit(boss, RLIMIT_CPU, NULL, &limit));
	refused("shared memory", shmget(IPC_PRIVATE, 4096, IPC_CREAT | 0600));
	refused("new namespace", unshare(CLONE_NEWUSER));
	refused("io_uring", syscall(SYS_io_uring_setup, 1, memory));
	refused("bpf", syscall(SYS_bpf, 0, memory, 64));
	refused("a message queue", syscall(SYS_msgget, IPC_PRIVATE, IPC_CREAT | 0600));
	refused("priority of the parent", syscall(SYS_ioprio_set, 1, boss, 3 << 13));
#ifdef __x86_64__
	refused("internet (x32)", syscall(0x40000000 | SYS_socket, AF_INET, SOCK_DGRAM, 0));
	refused("a socket (x32)", syscall(0x40000000 | SYS_socket, AF_UNIX, SOCK_STREAM, 0));
	refused("delete a file (x32)", syscall(0x40000000 | SYS_unlink, file));
#endif
	works("its own limits", getrlimit(RLIMIT_NOFILE, &limit));
	works("its own memory", mapped(mmap(NULL, page, PROT_READ | PROT_WRITE,
					    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0)));
	works("a file in memory", memfd_create("x", 0));
	works("a pipe", pipe2(fds, 0));
	works("a second handle", fcntl(fds[0], F_DUPFD_CLOEXEC, 10));
	refused("signals through a pipe", fcntl(fds[0], F_SETOWN, boss));
	refused("signals through a pipe (2)", fcntl(fds[0], F_SETSIG, SIGKILL));
	refused("commands for a device", ioctl(fds[0], FIONREAD, &s));

	fflush(stdout);
	if (kind == BOX_PROGRAM) {
		works("read a program", open("/usr/bin/env", O_RDONLY));
		child = fork();
		if (!child) {
			execl("/usr/bin/env", "env", "true", NULL);
			_exit(9);
		}
		if (child > 0)
			waitpid(child, &s, 0);
		works("start a program", child > 0 && WIFEXITED(s) && !WEXITSTATUS(s) ? 0 : -1);
	} else {
		child = syscall(SYS_clone, SIGCHLD, 0, 0, 0, 0);
		if (!child)
			_exit(0);
		refused("start a process", child);
		refused("a second program", execl("/usr/bin/env", "env", "true", NULL));
		refused("memory as code", mapped(mmap(NULL, page, PROT_READ | PROT_EXEC,
						      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0)));
		refused("change memory to code", mprotect(memory, page, PROT_READ | PROT_EXEC));
		if (kind == BOX_FONTS)
			works("look at the fonts", open("/usr/share", O_RDONLY | O_DIRECTORY));
		else
			refused("read anything", open("/usr/share", O_RDONLY | O_DIRECTORY));
	}
	printf("box %d: %d tries, %d wrong\n", kind, tried, escaped);
	return escaped != 0;
}
