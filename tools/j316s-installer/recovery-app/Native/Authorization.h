/* SPDX-License-Identifier: MIT */
#ifndef AURORA_J316S_RECOVERY_AUTH_H
#define AURORA_J316S_RECOVERY_AUTH_H

typedef void (*aurora_j316s_log_cb)(const char *text, void *context);

int aurora_j316s_auth_run(const char *executable,
                          char *const arguments[],
                          const char *username,
                          const char *password,
                          aurora_j316s_log_cb output,
                          void *context);

#ifdef AURORA_J316S_AUTH_TESTING
int aurora_j316s_auth_run_unrestricted(const char *executable,
                                       char *const arguments[],
                                       const char *username,
                                       const char *password,
                                       int confirm_boot_object,
                                       aurora_j316s_log_cb output,
                                       void *context);
#endif

const char *aurora_j316s_auth_error(int result);

#endif
