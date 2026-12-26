// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * The box the reader locks itself into before it looks at an image.
 *
 * Image files come from anywhere, and image libraries have had holes. Whatever
 * a bad file manages to do in here: it can't open, change or delete a file,
 * can't use the network and can't start a program.
 *
 * Two locks. Without Landlock, the readers of SVG and ImageMagick could still
 * read (never write) other files; all the others can't open any:
 *   Landlock	which files can be opened (Linux 5.13 and later)
 *   seccomp	which system calls work at all
 *
 * A refused call gives an error instead of killing us, so a library that tries
 * something harmless we didn't think of can carry on without it.
 */
#define _GNU_SOURCE
#include <errno.h>	/* for the filter */
#include <fcntl.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "codec.h"

/* The same numbers everywhere; older headers don't have them. */
#ifndef __NR_landlock_create_ruleset
#define __NR_landlock_create_ruleset	444
#define __NR_landlock_add_rule		445
#define __NR_landlock_restrict_self	446
#endif
#ifndef __NR_close_range
#define __NR_close_range		436
#endif

#if defined(__x86_64__)
#define ARCH AUDIT_ARCH_X86_64
#elif defined(__aarch64__)
#define ARCH AUDIT_ARCH_AARCH64
#elif defined(__i386__)
#define ARCH AUDIT_ARCH_I386
#elif defined(__arm__)
#define ARCH AUDIT_ARCH_ARM
#elif defined(__riscv) && __riscv_xlen == 64
#define ARCH AUDIT_ARCH_RISCV64
#elif defined(__powerpc64__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#define ARCH AUDIT_ARCH_PPC64LE
#endif

void box_early(void)
{
	int fd;

	/* files of the window that were not meant for us */
	syscall(__NR_close_range, SOCKET_FD + 1, ~0U, 0);
	/* never outlive the window */
	prctl(PR_SET_PDEATHSIG, SIGKILL);
	prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
	setrlimit(RLIMIT_CORE, &(struct rlimit){ 0, 0 });
	/* if an image fills the memory, end this and not the browser */
	fd = open("/proc/self/oom_score_adj", O_WRONLY | O_CLOEXEC);
	if (fd >= 0) {
		if (write(fd, "1000", 4) < 0)
			perror("oom_score_adj");
		close(fd);
	}
}

/* --- Landlock --- */

#define FS_EXECUTE	(1u << 0)
#define FS_READ_FILE	(1u << 2)
#define FS_READ_DIR	(1u << 3)

static void allow(int rules, const char *path, uint64_t access)
{
	struct __attribute__((packed)) {
		uint64_t access;
		int32_t fd;
	} rule = { access, open(path, O_PATH | O_CLOEXEC) };

	if (rule.fd < 0)
		return;
	syscall(__NR_landlock_add_rule, rules, 1 /* a path */, &rule, 0);
	close(rule.fd);
}

static void allow_home(int rules, const char *variable, const char *otherwise, const char *folder,
		       uint64_t access)
{
	const char *base = getenv(variable), *home = getenv("HOME");
	char path[4096];
	int n;

	if (base && *base == '/')
		n = snprintf(path, sizeof(path), "%s%s", base, folder);
	else if (home && *home == '/')
		n = snprintf(path, sizeof(path), "%s%s%s", home, otherwise, folder);
	else
		return;
	if (n > 0 && n < (int)sizeof(path))
		allow(rules, path, access);
}

static void lock_files(enum box kind)
{
	static const char *const fonts[] = {
		"/usr/share", "/usr/local/share", "/etc/fonts", "/var/cache/fontconfig",
		"/nix/store", "/gnu/store", "/run/current-system/sw/share", "/run/host", "/app/share",
	};
	static const char *const programs[] = {
		"/usr", "/etc", "/lib", "/lib64", "/bin", "/nix/store", "/gnu/store",
		"/run/current-system", "/app",
	};
	struct {
		uint64_t files, net, scope;
	} handled = { 0 };
	long abi = syscall(__NR_landlock_create_ruleset, NULL, 0, 1 /* which version? */);
	int rules;

	if (abi < 1)
		return;
	handled.files = (1ull << (abi >= 5 ? 16 : abi >= 3 ? 15 : abi == 2 ? 14 : 13)) - 1;
	handled.net = abi >= 4 ? 3 : 0;		/* TCP: listen, connect */
	handled.scope = abi >= 6 ? 3 : 0;	/* other programs: sockets, signals */
	rules = syscall(__NR_landlock_create_ruleset, &handled, sizeof(handled), 0);
	if (rules < 0)
		return;

	if (kind == BOX_FONTS) {
		for (size_t i = 0; i < sizeof(fonts) / sizeof(*fonts); i++)
			allow(rules, fonts[i], FS_READ_FILE | FS_READ_DIR);
		allow_home(rules, "XDG_DATA_HOME", "/.local/share", "/fonts", FS_READ_FILE | FS_READ_DIR);
		allow_home(rules, "XDG_CONFIG_HOME", "/.config", "/fontconfig", FS_READ_FILE | FS_READ_DIR);
		allow_home(rules, "XDG_CACHE_HOME", "/.cache", "/fontconfig", FS_READ_FILE | FS_READ_DIR);
		allow_home(rules, "", "", "/.fonts", FS_READ_FILE | FS_READ_DIR);
	} else if (kind == BOX_PROGRAM) {
		for (size_t i = 0; i < sizeof(programs) / sizeof(*programs); i++)
			allow(rules, programs[i], FS_READ_FILE | FS_READ_DIR | FS_EXECUTE);
		allow(rules, "/dev/null", FS_READ_FILE);
		allow(rules, "/dev/urandom", FS_READ_FILE);
		allow(rules, "/proc/self/fd/0", FS_READ_FILE);	/* the image */
	}
	syscall(__NR_landlock_restrict_self, rules, 0);
	close(rules);
}

/* --- seccomp --- */

#ifdef ARCH

/* all a reader needs: its memory, its threads, and the two files it has */
static const int allowed[] = {
	__NR_read, __NR_write, __NR_readv, __NR_writev, __NR_pread64, __NR_pwrite64, __NR_close,
	__NR_dup, __NR_fstat, __NR_ftruncate, __NR_memfd_create,
	__NR_sendmsg, __NR_recvmsg, __NR_sendto, __NR_recvfrom,
	__NR_munmap, __NR_mremap, __NR_madvise, __NR_brk, __NR_msync, __NR_mincore,
	__NR_futex, __NR_set_robust_list, __NR_get_robust_list, __NR_set_tid_address,
	__NR_sched_yield, __NR_sched_getaffinity, __NR_sched_getparam,
	__NR_sched_getscheduler, __NR_sched_get_priority_max, __NR_sched_get_priority_min,
	__NR_getpid, __NR_gettid, __NR_getuid, __NR_geteuid, __NR_getgid, __NR_getegid,
	__NR_uname, __NR_sysinfo, __NR_getrusage, __NR_times, __NR_getrandom,
	__NR_clock_gettime, __NR_clock_getres, __NR_clock_nanosleep, __NR_nanosleep,
	__NR_gettimeofday, __NR_ppoll, __NR_eventfd2, __NR_pipe2,
	__NR_rt_sigaction, __NR_rt_sigprocmask, __NR_rt_sigreturn, __NR_sigaltstack,
	__NR_restart_syscall, __NR_exit, __NR_exit_group,
#ifdef __NR_rseq
	__NR_rseq,
#endif
#ifdef __NR_membarrier
	__NR_membarrier,
#endif
#ifdef __NR_getcpu
	__NR_getcpu,
#endif
#ifdef __NR_statx
	__NR_statx,
#endif
#ifdef __NR_newfstatat
	__NR_newfstatat,
#endif
#ifdef __NR_futex_time64
	__NR_futex_time64, __NR_clock_gettime64, __NR_clock_nanosleep_time64, __NR_ppoll_time64,
#endif
#ifdef __NR_mmap2
	__NR_fstat64, __NR_ftruncate64, __NR__llseek, __NR_ugetrlimit,
	__NR_getuid32, __NR_geteuid32, __NR_getgid32, __NR_getegid32,
#else
	__NR_lseek, __NR_getrlimit,
#endif
#ifdef __NR_poll
	__NR_poll,
#endif
#ifdef __NR_time
	__NR_time,
#endif
#ifdef __NR_arch_prctl
	__NR_arch_prctl,
#endif
};

/* of fcntl: not the ones that make the kernel send signals to other programs */
static const int allowed_fcntl[] = {
	F_DUPFD, F_DUPFD_CLOEXEC, F_GETFD, F_SETFD, F_GETFL, F_SETFL, F_ADD_SEALS, F_GET_SEALS,
};

/* and to find and read fonts; Landlock says which files */
static const int allowed_fonts[] = {
	__NR_getdents64, __NR_readlinkat, __NR_faccessat, __NR_getcwd, __NR_fstatfs, __NR_statfs,
#ifdef __NR_fadvise64
	__NR_fadvise64,
#endif
#ifdef __NR_faccessat2
	__NR_faccessat2,
#endif
#ifdef __NR_access
	__NR_access, __NR_readlink, __NR_stat, __NR_lstat,
#endif
};

/* what a helper program may not do, whatever Landlock says */
static const int refused[] = {
	__NR_socket, __NR_connect, __NR_bind, __NR_listen, __NR_accept4, __NR_kill, __NR_tkill,
	__NR_tgkill, __NR_rt_sigqueueinfo, __NR_rt_tgsigqueueinfo, __NR_sched_setaffinity,
	__NR_sched_setscheduler, __NR_sched_setparam, __NR_sched_setattr, __NR_setpriority,
	__NR_ioprio_set, __NR_kcmp, __NR_mq_open, __NR_mq_unlink,
	__NR_ptrace, __NR_process_vm_readv, __NR_process_vm_writev,
	__NR_unlinkat, __NR_renameat2, __NR_mkdirat, __NR_mknodat, __NR_linkat, __NR_symlinkat,
	__NR_fchmod, __NR_fchmodat, __NR_fchown, __NR_fchownat, __NR_truncate, __NR_utimensat,
	__NR_setxattr, __NR_lsetxattr, __NR_fsetxattr, __NR_removexattr, __NR_lremovexattr,
	__NR_fremovexattr, __NR_mount, __NR_umount2, __NR_pivot_root, __NR_chroot, __NR_unshare,
	__NR_setns, __NR_bpf, __NR_perf_event_open, __NR_userfaultfd, __NR_add_key,
	__NR_request_key, __NR_keyctl, __NR_init_module, __NR_finit_module, __NR_delete_module,
	__NR_kexec_load, __NR_reboot, __NR_swapon, __NR_swapoff, __NR_acct, __NR_quotactl,
	__NR_personality, __NR_sethostname, __NR_setdomainname, __NR_settimeofday,
	__NR_clock_settime, __NR_adjtimex, __NR_name_to_handle_at, __NR_open_by_handle_at,
#ifdef __NR_accept
	__NR_accept,
#endif
#ifdef __NR_shmget	/* where programs share pictures with X11 */
	__NR_shmget, __NR_shmat, __NR_shmctl, __NR_msgget, __NR_msgctl, __NR_semget, __NR_semctl,
	__NR_msgsnd, __NR_msgrcv,
#endif
#ifdef __NR_semop
	__NR_semop,
#endif
#ifdef __NR_semtimedop
	__NR_semtimedop,
#endif
#ifdef __NR_socketcall	/* 32 bits: more names for the same */
	__NR_socketcall,
#endif
#ifdef __NR_chown32
	__NR_chown32, __NR_lchown32, __NR_fchown32,
#endif
#ifdef __NR_truncate64
	__NR_truncate64,
#endif
#ifdef __NR_utimensat_time64
	__NR_utimensat_time64, __NR_clock_settime64, __NR_semtimedop_time64,
#endif
#ifdef __NR_move_pages
	__NR_move_pages, __NR_migrate_pages,
#endif
#ifdef __NR_ipc
	__NR_ipc,
#endif
#ifdef __NR_process_madvise
	__NR_process_madvise,
#endif
#ifdef __NR_renameat
	__NR_renameat,
#endif
#ifdef __NR_unlink
	__NR_unlink, __NR_rename, __NR_mkdir, __NR_rmdir, __NR_mknod, __NR_link, __NR_symlink,
	__NR_chmod, __NR_chown, __NR_lchown, __NR_creat, __NR_utimes, __NR_futimesat,
#endif
#ifdef __NR_utime
	__NR_utime,
#endif
#ifdef __NR_io_uring_setup
	__NR_io_uring_setup, __NR_io_uring_enter, __NR_io_uring_register,
#endif
#ifdef __NR_open_tree
	__NR_open_tree, __NR_move_mount, __NR_fsopen, __NR_fsconfig, __NR_fsmount, __NR_fspick,
#endif
#ifdef __NR_pidfd_getfd
	__NR_pidfd_getfd, __NR_pidfd_open, __NR_pidfd_send_signal,
#endif
#ifdef __NR_mount_setattr
	__NR_mount_setattr,
#endif
#ifdef __NR_fchmodat2
	__NR_fchmodat2,
#endif
#ifdef __NR_setxattrat
	__NR_setxattrat, __NR_removexattrat,
#endif
};

struct filter {
	struct sock_filter code[512];
	unsigned short n;
};

static void add(struct filter *f, unsigned code, unsigned k, unsigned yes, unsigned no)
{
	if (f->n == sizeof(f->code) / sizeof(*f->code))
		abort();
	f->code[f->n++] = (struct sock_filter){ code, yes, no, k };
}

#define ERROR(e) (SECCOMP_RET_ERRNO | (e))

static void when(struct filter *f, int call, unsigned action)
{
	add(f, BPF_JMP | BPF_JEQ | BPF_K, call, 0, 1);
	add(f, BPF_RET | BPF_K, action, 0, 0);
}

/* Look at an argument of the call; the half of it that counts. */
static void load(struct filter *f, unsigned argument)
{
	add(f, BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[argument]) +
	    (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__ ? 4 : 0), 0, 0);
}

/* For one call: `good` if none of these bits are in the argument, else `bad`. */
static void when_bits(struct filter *f, int call, unsigned argument, unsigned bits,
		      unsigned bad, unsigned good)
{
	add(f, BPF_JMP | BPF_JEQ | BPF_K, call, 0, 4);
	load(f, argument);
	add(f, BPF_JMP | BPF_JSET | BPF_K, bits, 0, 1);
	add(f, BPF_RET | BPF_K, bad, 0, 0);
	add(f, BPF_RET | BPF_K, good, 0, 0);
}

/* For fcntl under one of its numbers. */
static void when_fcntl(struct filter *f, int call)
{
	const unsigned n = sizeof(allowed_fcntl) / sizeof(*allowed_fcntl);

	add(f, BPF_JMP | BPF_JEQ | BPF_K, call, 0, n + 3);
	load(f, 1);
	for (unsigned i = 0; i < n; i++)
		add(f, BPF_JMP | BPF_JEQ | BPF_K, allowed_fcntl[i], n - i, 0);
	add(f, BPF_RET | BPF_K, ERROR(EPERM), 0, 0);
	add(f, BPF_RET | BPF_K, SECCOMP_RET_ALLOW, 0, 0);
}

#define WRITES (O_WRONLY | O_RDWR | O_CREAT | O_TRUNC | O_APPEND | (O_TMPFILE & ~O_DIRECTORY))

static bool lock_calls(enum box kind)
{
	struct filter f = { .n = 0 };
	struct sock_fprog program = { .filter = f.code };
	const unsigned ok = SECCOMP_RET_ALLOW;

	add(&f, BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch), 0, 0);
	add(&f, BPF_JMP | BPF_JEQ | BPF_K, ARCH, 1, 0);
	add(&f, BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS, 0, 0);
	add(&f, BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr), 0, 0);
#ifdef __x86_64__	/* x32: every call once more, under another number */
	add(&f, BPF_JMP | BPF_JGE | BPF_K, 0x40000000, 0, 1);
	add(&f, BPF_RET | BPF_K, ERROR(ENOSYS), 0, 0);
#endif

	/* our own limits, not those of other programs */
	when_bits(&f, __NR_prlimit64, 0, ~0u, ERROR(EPERM), ok);
	when(&f, __NR_ioctl, ERROR(ENOTTY));	/* could type into the terminal */
	when_fcntl(&f, __NR_fcntl);
#ifdef __NR_fcntl64
	when_fcntl(&f, __NR_fcntl64);
#endif
	if (kind == BOX_PROGRAM) {
		for (size_t i = 0; i < sizeof(refused) / sizeof(*refused); i++)
			when(&f, refused[i], ERROR(EPERM));
#ifdef __NR_openat2
		when(&f, __NR_openat2, ERROR(ENOSYS));	/* flags are out of sight */
#endif
#ifdef __NR_open
		when_bits(&f, __NR_open, 1, WRITES, ERROR(EACCES), ok);
#endif
		when_bits(&f, __NR_openat, 2, WRITES, ERROR(EACCES), ok);
		add(&f, BPF_RET | BPF_K, ok, 0, 0);
	} else {
		for (size_t i = 0; i < sizeof(allowed) / sizeof(*allowed); i++)
			when(&f, allowed[i], ok);
		/* new memory can never become code */
#ifdef __NR_mmap2
		when_bits(&f, __NR_mmap2, 2, PROT_EXEC, ERROR(EPERM), ok);
#else
		when_bits(&f, __NR_mmap, 2, PROT_EXEC, ERROR(EPERM), ok);
#endif
		when_bits(&f, __NR_mprotect, 2, PROT_EXEC, ERROR(EPERM), ok);
		/* threads yes, processes no; clone3 hides its flags, clone doesn't */
		add(&f, BPF_JMP | BPF_JEQ | BPF_K, __NR_clone, 0, 4);
		load(&f, 0);
		add(&f, BPF_JMP | BPF_JSET | BPF_K, CLONE_THREAD, 0, 1);
		add(&f, BPF_RET | BPF_K, ok, 0, 0);
		add(&f, BPF_RET | BPF_K, ERROR(EPERM), 0, 0);
#ifdef __NR_clone3
		when(&f, __NR_clone3, ERROR(ENOSYS));
#endif
		if (kind == BOX_FONTS) {
			for (size_t i = 0; i < sizeof(allowed_fonts) / sizeof(*allowed_fonts); i++)
				when(&f, allowed_fonts[i], ok);
			when_bits(&f, __NR_openat, 2, WRITES, ERROR(EACCES), ok);
#ifdef __NR_open
			when_bits(&f, __NR_open, 1, WRITES, ERROR(EACCES), ok);
#endif
		}
		add(&f, BPF_RET | BPF_K, ERROR(EPERM), 0, 0);
	}
	program.len = f.n;
	return !prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program);
}

#else

static bool lock_calls(enum box kind)
{
	(void)kind;
	return false;
}

#endif

void box_lock(enum box kind)
{
#ifdef NO_BOX	/* only for "make check": the sanitizers need more than we allow */
	(void)lock_files;
	(void)lock_calls;
	(void)kind;
#else
	lock_files(kind);
	lock_calls(kind);
#endif
}
