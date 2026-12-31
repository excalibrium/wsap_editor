#ifndef WSAP_IDE_JS_DEBUG_H
#define WSAP_IDE_JS_DEBUG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The programs behind the debugger for JavaScript and TypeScript: Node.js, which the user
 * installs, and js-debug from Microsoft, which the editor downloads. */

/* Finds Node.js in PATH and then where version managers and installers put it. Returns an owned
 * path, or NULL. */
char *wsap_node_program(void);

/* Returns an owned "PATH=..." entry that starts with the folder of program, so that its scripts
 * find the same Node.js. Returns NULL if PATH contains the folder already. */
char *wsap_node_environment(const char *program);

/* The inspector is the port that Node.js opens for a debugger. */
struct wsap_node_inspector {
    int pid;
    /* Ports of the process before the request. */
    uint16_t ports[32];
    size_t count;
};

/* Reports whether the running process pid is Node.js. */
bool wsap_node_process(int pid);

/* Asks a running process to open its inspector. Returns false if it is not Node.js or if the
 * request fails. Other programs receive nothing, because the signal would end them. */
bool wsap_node_open_inspector(struct wsap_node_inspector *inspector, int pid);

/* Returns the port of the inspector, or 0 while it is closed. */
int wsap_node_inspector_port(const struct wsap_node_inspector *inspector);

/* Returns the owned path of the installed debug server, or NULL. */
char *wsap_js_debug_server(void);

/* Returns the owned path of the folder in which a browser keeps its profile for one project, so
 * that pages keep their logins between launches. type is the js-debug name of the browser.
 * Returns NULL if there is no data folder. */
char *wsap_js_debug_profile(const char *project, const char *type);

enum wsap_install_state { WSAP_INSTALL_RUNNING, WSAP_INSTALL_DONE, WSAP_INSTALL_FAILED };

/* A running download. */
struct wsap_install;

/* Starts to download and unpack js-debug. Returns NULL if the download cannot start. */
struct wsap_install *wsap_js_debug_install(void);

/* Starts to install one folder of a gzip-compressed tar archive as target. sha256 is the expected
 * checksum in lowercase hexadecimal. Strings are copied. Returns NULL if curl cannot start. */
struct wsap_install *wsap_install_start(const char *url, const char *sha256, const char *folder, const char *target);

/* Continues an installation without blocking. After a failure, *error is a borrowed message. */
enum wsap_install_state wsap_install_poll(struct wsap_install *install, const char **error);

/* Stops an unfinished installation, removes its temporary files, and releases it. Safe to call
 * with NULL. */
void wsap_install_free(struct wsap_install *install);

/* Writes the SHA-256 checksum of data in lowercase hexadecimal. */
void wsap_sha256(const void *data, size_t size, char out[65]);

#endif
