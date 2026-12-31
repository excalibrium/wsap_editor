#ifndef WSAP_IDE_LOGIN_ENV_H
#define WSAP_IDE_LOGIN_ENV_H

#include <stdbool.h>

/* Sets PATH to the value that shell has after its login and interactive startup files. Returns
 * false and keeps PATH if the shell fails or takes longer than timeout_ms. Call it before any
 * thread starts. */
bool wsap_login_env_read_path(const char *shell, int timeout_ms);

#endif
