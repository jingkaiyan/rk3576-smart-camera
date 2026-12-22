#include <sys/wait.h>
#include <time.h>

static void deadline(time_t limit)
{
    struct timespec now;
    if (clock_gettime(CLOCK_BOOTTIME, &now) || now.tv_sec >= limit)
        errx(1, "outside confirmation window");
}

static void business_gate(void)
{
    deadline(83);
    pid_t pid = fork();
    if (pid < 0) err(1, "fork");
    if (!pid) {
        char *env[] = {"PATH=/usr/sbin:/usr/bin:/sbin:/bin", "LC_ALL=C", NULL};
        close(9);
        alarm(23);
        execle("/usr/sbin/k7-health", "k7-health", (char *)NULL, env);
        _exit(127);
    }
    int status;
    if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status))
        errx(1, "local health failed");
    deadline(108);
}
