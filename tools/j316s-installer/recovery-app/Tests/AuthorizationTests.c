/* SPDX-License-Identifier: MIT */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../Native/Authorization.h"

static char g_last_log[8192];

static void capture_log(const char *text, void *ctx)
{
    (void)ctx;
    strncpy(g_last_log, text, sizeof(g_last_log) - 1);
    g_last_log[sizeof(g_last_log) - 1] = '\0';
}

int main(void)
{
    /* 1. Disallow non-whitelisted executable in public entrypoint. */
    char *bad_args[] = {"/bin/echo", "hi", NULL};
    int rc = aurora_j316s_auth_run("/bin/echo", bad_args, "lee", "s3cr3t", capture_log, NULL);
    assert(rc == -1);

    /* 2. Test PTY interaction with fake prompt (Authorized user + ECHO-off Password + [y/n]). */
    const char *script_path = "/tmp/j316s-fake-auth.py";
    FILE *fp = fopen(script_path, "w");
    assert(fp != NULL);
    fprintf(fp,
        "#!/usr/bin/env python3\n"
        "import sys, termios\n"
        "fd = sys.stdin.fileno()\n"
        "sys.stdout.write('Authorized user: '); sys.stdout.flush()\n"
        "user = sys.stdin.readline().strip()\n"
        "sys.stdout.write('Password: '); sys.stdout.flush()\n"
        "attrs = termios.tcgetattr(fd)\n"
        "attrs[3] &= ~termios.ECHO\n"
        "termios.tcsetattr(fd, termios.TCSAFLUSH, attrs)\n"
        "pw = sys.stdin.readline().strip()\n"
        "attrs[3] |= termios.ECHO\n"
        "termios.tcsetattr(fd, termios.TCSANOW, attrs)\n"
        "sys.stdout.write('\\nApply boot object? [y/n]: '); sys.stdout.flush()\n"
        "ans = sys.stdin.readline().strip()\n"
        "if user == 'lee' and pw == 'SuperSecret!99' and ans == 'y':\n"
        "    print('EchoCheck=SuperSecret!99 OK')\n"
        "    sys.exit(0)\n"
        "sys.exit(42)\n"
    );
    fclose(fp);
    chmod(script_path, 0755);

    g_last_log[0] = '\0';
    char *args[] = {(char *)script_path, NULL};
    rc = aurora_j316s_auth_run_unrestricted(
        script_path, args, "lee", "SuperSecret!99", 1, capture_log, NULL);
    unlink(script_path);

    if (rc != 0) {
        fprintf(stderr, "FAIL: fake PTY auth rc=%d (%s) log=%s\n",
                rc, aurora_j316s_auth_error(rc), g_last_log);
        return 1;
    }
    /* Secret MUST be redacted from captured log output. */
    assert(strstr(g_last_log, "SuperSecret!99") == NULL);
    assert(strstr(g_last_log, "[已脱敏]") != NULL);

    printf("PASS: AuthorizationTests (whitelist, PTY ECHO-off password, [y/n], redaction)\n");
    return 0;
}
