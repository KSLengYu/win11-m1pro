/* SPDX-License-Identifier: MIT */
#include "Authorization.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <util.h>

#define LOG_LIMIT (64 * 1024)
#ifndef AURORA_AUTH_TIMEOUT_SECONDS
#define AURORA_AUTH_TIMEOUT_SECONDS 300
#endif

enum {
    ERR_INVALID = -1,
    ERR_PTY = -2,
    ERR_TERM = -3,
    ERR_FORK = -4,
    ERR_TIMEOUT = -5,
    ERR_UNEXPECTED_CONFIRM = -6,
    ERR_REPEAT_CONFIRM = -7,
    ERR_REPEAT_PASSWORD = -8,
    ERR_REPEAT_USERNAME = -9,
    ERR_INPUT = -10,
    ERR_OUTPUT = -11,
    ERR_WAIT = -12,
    ERR_SIGNAL = -13
};

const char *aurora_j316s_auth_error(int result)
{
    switch (result) {
    case ERR_INVALID: return "无效的命令或凭据输入";
    case ERR_PTY: return "无法创建命令终端 (PTY)";
    case ERR_TERM: return "无法配置命令终端属性";
    case ERR_FORK: return "无法启动授权子进程";
    case ERR_TIMEOUT: return "命令等待输入或执行超时";
    case ERR_UNEXPECTED_CONFIRM: return "遇到非预期的确认提示";
    case ERR_REPEAT_CONFIRM: return "命令重复请求确认";
    case ERR_REPEAT_PASSWORD: return "密码被拒绝（命令再次要求输入密码）";
    case ERR_REPEAT_USERNAME: return "用户名被拒绝（命令再次要求输入用户名）";
    case ERR_INPUT: return "向命令终端写入响应失败";
    case ERR_OUTPUT: return "读取命令输出失败";
    case ERR_WAIT: return "回收子进程退出状态失败";
    case ERR_SIGNAL: return "命令被信号中断";
    default: return "命令执行失败";
    }
}

static int send_line(int fd, const char *line)
{
    size_t len = strlen(line);
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, line + off, len - off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        off += (size_t)n;
    }
    return write(fd, "\n", 1) == 1 ? 0 : -1;
}

static void emit_redacted(const char *raw, size_t len, const char *secret,
                          bool truncated, aurora_j316s_log_cb cb, void *ctx)
{
    if (!cb) return;
    static const char tag[] = "[已脱敏]";
    const size_t tag_len = sizeof(tag) - 1;
    const size_t secret_len = strlen(secret);
    char *clean = malloc(len * 4 + 128);
    if (!clean) return;
    size_t used = 0;
    for (size_t pos = 0; pos < len;) {
        size_t rem = len - pos;
        if (secret_len > 0 && secret_len <= rem && memcmp(raw + pos, secret, secret_len) == 0) {
            memcpy(clean + used, tag, tag_len);
            used += tag_len;
            pos += secret_len;
        } else if (secret_len > 0 && rem < secret_len && memcmp(raw + pos, secret, rem) == 0) {
            /* Hold back potential split secret prefix. */
            break;
        } else {
            clean[used++] = raw[pos++];
        }
    }
    if (truncated) {
        static const char note[] = "\n[命令输出已截断至 64 KiB]\n";
        memcpy(clean + used, note, sizeof(note) - 1);
        used += sizeof(note) - 1;
    }
    clean[used] = '\0';
    cb(clean, ctx);
    volatile char *wipe = clean;
    for (size_t i = 0; i < used; i++) wipe[i] = 0;
    free(clean);
}

static int run_pty_impl(const char *executable,
                        char *const arguments[],
                        const char *username,
                        const char *password,
                        bool confirm_boot_object,
                        aurora_j316s_log_cb cb,
                        void *ctx)
{
    if (!executable || !arguments || !arguments[0] || !username || !password ||
        !*username || !*password || strlen(password) > 4096 ||
        strpbrk(username, "\r\n") || strpbrk(password, "\r\n")) {
        return ERR_INVALID;
    }

    int master = -1, slave = -1;
    if (openpty(&master, &slave, NULL, NULL, NULL) != 0) return ERR_PTY;
    if (fcntl(master, F_SETFD, FD_CLOEXEC) < 0 || fcntl(slave, F_SETFD, FD_CLOEXEC) < 0) {
        close(master);
        close(slave);
        return ERR_PTY;
    }

    struct termios term;
    if (tcgetattr(slave, &term) != 0) {
        close(master);
        close(slave);
        return ERR_TERM;
    }
    term.c_lflag |= ECHO;
    term.c_lflag &= ~ECHONL;
    if (tcsetattr(slave, TCSANOW, &term) != 0) {
        close(master);
        close(slave);
        return ERR_TERM;
    }

    long open_max = sysconf(_SC_OPEN_MAX);
    int fd_limit = (open_max >= 64 && open_max <= 4096) ? (int)open_max : 4096;
    pid_t child = fork();
    if (child < 0) {
        close(master);
        close(slave);
        return ERR_FORK;
    }
    if (child == 0) {
        close(master);
        if (setsid() < 0) _exit(121);
        if (ioctl(slave, TIOCSCTTY, 0) < 0) _exit(122);
        for (int fd = 0; fd < 3; fd++) {
            if (dup2(slave, fd) < 0 || fcntl(fd, F_SETFD, 0) < 0) _exit(123);
        }
        for (int fd = 3; fd < fd_limit; fd++) close(fd);
        if (slave >= fd_limit) close(slave);
        execv(executable, arguments);
        _exit(127);
    }

    close(slave);
    int status = 0;
    int result = ERR_TIMEOUT;
    bool exited = false, truncated = false, password_waiting = false;
    unsigned user_sent = 0, password_sent = 0, confirm_sent = 0;
    char pending[4096];
    char line[4096];
    char raw[LOG_LIMIT];
    memset(pending, 0, sizeof(pending));
    memset(line, 0, sizeof(line));
    memset(raw, 0, sizeof(raw));
    size_t used = 0, raw_used = 0;
    time_t deadline = time(NULL) + AURORA_AUTH_TIMEOUT_SECONDS;

    for (;;) {
        if (!exited) {
            pid_t done = waitpid(child, &status, WNOHANG);
            if (done == child) {
                exited = true;
                result = WIFEXITED(status) ? WEXITSTATUS(status) : ERR_SIGNAL;
            } else if (done < 0) {
                if (errno == EINTR) continue;
                result = ERR_WAIT;
                break;
            }
        }
        if (time(NULL) >= deadline) {
            if (!exited) result = ERR_TIMEOUT;
            break;
        }
        /* Wait for getpass() to clear ECHO|ECHONL so TCSAFLUSH does not swallow the password. */
        if (password_waiting && !exited) {
            struct termios cur;
            if (tcgetattr(master, &cur) != 0) {
                result = ERR_TERM;
                break;
            }
            if (!(cur.c_lflag & (ECHO | ECHONL))) {
                if (send_line(master, password) != 0) {
                    result = ERR_INPUT;
                    break;
                }
                password_waiting = false;
            }
        }
        struct pollfd p = {.fd = master, .events = POLLIN};
        int pr = poll(&p, 1, exited ? 0 : (password_waiting ? 10 : 200));
        if (pr < 0) {
            if (errno == EINTR) continue;
            result = ERR_OUTPUT;
            break;
        }
        if (!(p.revents & POLLIN)) {
            if (exited) break;
            continue;
        }
        char buf[512];
        ssize_t n = read(master, buf, sizeof(buf));
        if (n <= 0) {
            if (n == 0 || errno == EIO) {
                if (exited) break;
                continue;
            }
            if (errno == EINTR) continue;
            result = ERR_OUTPUT;
            break;
        }
        size_t take = (size_t)n < (LOG_LIMIT - raw_used) ? (size_t)n : (LOG_LIMIT - raw_used);
        memcpy(raw + raw_used, buf, take);
        raw_used += take;
        if (take < (size_t)n) truncated = true;
        emit_redacted(raw, raw_used, password, truncated, cb, ctx);
        if (exited) continue;

        if (used + (size_t)n >= sizeof(pending)) {
            memmove(pending, pending + used / 2, used - used / 2);
            used -= used / 2;
        }
        for (ssize_t i = 0; i < n; i++) {
            pending[used++] = (char)tolower((unsigned char)buf[i]);
        }
        pending[used] = '\0';

        size_t end = used;
        while (end > 0 && isspace((unsigned char)pending[end - 1])) end--;
        size_t start = end;
        while (start > 0 && pending[start - 1] != '\n' && pending[start - 1] != '\r') start--;
        size_t llen = end - start;
        if (llen >= sizeof(line)) llen = sizeof(line) - 1;
        memcpy(line, pending + start, llen);
        line[llen] = '\0';

        const char *response = NULL;
        if (strstr(line, "[y/n]") || strstr(line, "(y/n)") || strstr(line, "(enter y or n)")) {
            if (!confirm_boot_object) {
                result = ERR_UNEXPECTED_CONFIRM;
                break;
            }
            if (confirm_sent++) {
                result = ERR_REPEAT_CONFIRM;
                break;
            }
            response = "y";
        } else if (strchr(line, ':') && strstr(line, "password")) {
            if (password_sent++) {
                result = ERR_REPEAT_PASSWORD;
                break;
            }
            password_waiting = true;
            used = 0;
            pending[0] = '\0';
        } else if (strchr(line, ':') &&
                   (strstr(line, "username") || strstr(line, "user name") ||
                    strstr(line, "authorized user"))) {
            if (user_sent++) {
                result = ERR_REPEAT_USERNAME;
                break;
            }
            response = username;
        }
        if (response) {
            if (send_line(master, response) != 0) {
                result = ERR_INPUT;
                break;
            }
            used = 0;
            pending[0] = '\0';
        }
    }

    kill(-child, SIGKILL);
    if (!exited) {
        kill(child, SIGKILL);
        while (waitpid(child, &status, 0) < 0 && errno == EINTR) {}
    }
    emit_redacted(raw, raw_used, password, truncated, cb, ctx);

    volatile char *wipe = pending;
    for (size_t i = 0; i < sizeof(pending); i++) wipe[i] = 0;
    wipe = line;
    for (size_t i = 0; i < sizeof(line); i++) wipe[i] = 0;
    wipe = raw;
    for (size_t i = 0; i < raw_used; i++) wipe[i] = 0;
    close(master);
    return result;
}

static bool is_allowed_exec(const char *exec)
{
    return exec && (strcmp(exec, "/usr/bin/bputil") == 0 ||
                    strcmp(exec, "/usr/bin/kmutil") == 0 ||
                    strcmp(exec, "/usr/sbin/bless") == 0);
}

int aurora_j316s_auth_run(const char *executable,
                          char *const arguments[],
                          const char *username,
                          const char *password,
                          aurora_j316s_log_cb output,
                          void *context)
{
    if (!is_allowed_exec(executable) || !arguments || !arguments[0]) {
        return ERR_INVALID;
    }
    bool confirm = (strcmp(executable, "/usr/bin/kmutil") == 0 &&
                    arguments[1] != NULL &&
                    strcmp(arguments[1], "configure-boot") == 0);
    return run_pty_impl(executable, arguments, username, password, confirm, output, context);
}

#ifdef AURORA_J316S_AUTH_TESTING
int aurora_j316s_auth_run_unrestricted(const char *executable,
                                       char *const arguments[],
                                       const char *username,
                                       const char *password,
                                       int confirm_boot_object,
                                       aurora_j316s_log_cb output,
                                       void *context)
{
    return run_pty_impl(executable, arguments, username, password,
                        confirm_boot_object != 0, output, context);
}
#endif
