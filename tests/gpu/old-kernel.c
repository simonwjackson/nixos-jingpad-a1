/* Run a program with the system calls of the JingPad's vendor kernel.
 *
 *   old-kernel PROGRAM [ARGUMENT...]
 *
 * That kernel is Linux 4.14 with a few later calls. Each other call that is
 * newer gives ENOSYS here, as it does there. This says nothing about ioctls,
 * flags and files that are newer.
 */
#include <errno.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <stddef.h>
#include <stdio.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

/* From 424 on, the numbers are the same on every architecture. */
#define FIRST_SHARED 424
#define ALLOW BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW)
#define MISSING BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | ENOSYS)
#define WHEN(number, then) BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, number, 0, 1), then

int main(int argc, char **argv)
{
	struct sock_filter filter[] = {
		BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
		WHEN(SYS_io_pgetevents, MISSING),
		WHEN(SYS_rseq, MISSING),
		BPF_JUMP(BPF_JMP | BPF_JGE | BPF_K, FIRST_SHARED, 1, 0),
		ALLOW,
		WHEN(SYS_pidfd_send_signal, ALLOW),
		WHEN(SYS_pidfd_open, ALLOW),
		WHEN(SYS_close_range, ALLOW),
		WHEN(SYS_openat2, ALLOW),
		WHEN(SYS_faccessat2, ALLOW),
		MISSING,
	};
	struct sock_fprog program = { sizeof(filter) / sizeof(filter[0]), filter };

	if (argc < 2) {
		fprintf(stderr, "usage: old-kernel PROGRAM [ARGUMENT...]\n");
		return 2;
	}
	if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) || prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program)) {
		perror("old-kernel");
		return 1;
	}
	execvp(argv[1], argv + 1);
	perror(argv[1]);
	return 1;
}
