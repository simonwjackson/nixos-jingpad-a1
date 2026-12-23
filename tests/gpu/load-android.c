/* Load Android libraries with libhybris, each in a process of its own.
 *
 *   load-android LIBRARY...
 *
 * Android's linker resolves every symbol at once, so a library that loads
 * has all that it needs, and its constructors have run.
 */
#include <hybris/common/dlfcn.h>
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	int failures = 0;

	for (int i = 1; i < argc; i++) {
		int status = 0;
		pid_t child;

		fflush(stdout);
		child = fork();
		if (!child) {
			if (hybris_dlopen(argv[i], RTLD_NOW))
				_exit(0);
			printf("%s\n", hybris_dlerror());
			fflush(stdout);
			_exit(1);
		}
		if (child < 0 || waitpid(child, &status, 0) != child || status) {
			failures++;
			printf("FAIL    %s: %s %d\n", argv[i], WIFSIGNALED(status) ? "signal" : "exit",
			       WIFSIGNALED(status) ? WTERMSIG(status) : WEXITSTATUS(status));
		}
	}
	printf("%s    %d of %d libraries load\n", failures ? "FAIL" : "ok  ", argc - 1 - failures, argc - 1);
	return failures ? 1 : 0;
}
