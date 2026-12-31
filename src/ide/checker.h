#ifndef WSAP_IDE_CHECKER_H
#define WSAP_IDE_CHECKER_H

#include "ide/problems.h"
#include "ide/task/tasks.h"

/* One explicitly launched task and its bounded diagnostic output. */
struct wsap_checker;

/* Starts a task without a shell. Resolves relative paths against root.
 * Returns NULL on launch failure. Does not retain references to the task. */
struct wsap_checker *wsap_checker_start(const wsap_task *task, const char *root);

/* Returns the child output descriptor or -1 when there is no stream. */
int wsap_checker_fd(const struct wsap_checker *check);

/* Drains a bounded amount of output. Returns zero while running, one on
 * completion and -1 on failure. Call until the first nonzero return. */
int wsap_checker_poll(struct wsap_checker *check);

/* Returns the task label or an error description after a failed poll. */
const char *wsap_checker_message(const struct wsap_checker *check);

/* Visits reports for existing files after a successful poll. The callback
 * borrows a canonical path and diagnostics until it returns. */
void wsap_checker_visit(struct wsap_checker *check, wsap_problem_visitor visit, void *data);

/* Stops a running task and releases all reports. Accepts NULL. */
void wsap_checker_free(struct wsap_checker *check);

#endif
