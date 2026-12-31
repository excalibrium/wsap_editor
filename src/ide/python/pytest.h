#ifndef WSAP_IDE_PYTEST_H
#define WSAP_IDE_PYTEST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* One outcome after setup, the test body, and teardown. */
enum wsap_test_status { WSAP_TEST_PASSED, WSAP_TEST_FAILED, WSAP_TEST_SKIPPED };

/* One owned pytest node ID and its one-based source line. Collection
 * failures refer to the file and require a fresh run of that file. */
struct wsap_test_result {
    char *id, *message;
    uint32_t line;
    enum wsap_test_status status;
    double ms;
    bool collection;
};

/* Results survive process exit. A non-NULL io means the worker is active. */
struct wsap_pytest {
    char *root, *path;
    struct wsap_test_result *items;
    size_t count, capacity, total, passed, failed, skipped;
    bool canceled;
    char message[512];
    struct wsap_pytest_io *io;
};

/* Starts pytest in a trusted project with the specified interpreter. A positive
 * line selects the enclosing test. Zero runs the file. Pass previous to rerun
 * its failed cases. Borrows all arguments and returns NULL on launch failure. */
struct wsap_pytest *wsap_pytest_start(const char *root, const char *path, const char *python,
                                      const char *venv, uint32_t line,
                                      const struct wsap_pytest *previous);

/* Returns the worker output descriptor or -1 when no stream is open. */
int wsap_pytest_fd(const struct wsap_pytest *run);

/* Returns true while input or exit still needs polling without a read event. */
bool wsap_pytest_needs_poll(const struct wsap_pytest *run);

/* Makes bounded progress without blocking and reports visible changes. */
bool wsap_pytest_poll(struct wsap_pytest *run);

/* Stops an active worker and retains its completed results. Accepts NULL. */
void wsap_pytest_cancel(struct wsap_pytest *run);

/* Cancels the worker and frees its results. Accepts NULL. */
void wsap_pytest_free(struct wsap_pytest *run);

#endif
