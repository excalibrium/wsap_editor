#define _POSIX_C_SOURCE 200809L

#include "app/app.h"

#include "ui/debug.h"
#include "util/json.h"
#include "util/png.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

struct debug_client {
    struct app *app;
    int fd;
    int watch;
};

static int write_all(int fd, const char *data, size_t length)
{
    while (length > 0) {
        ssize_t n = send(fd, data, length, 0);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return -1;
        data += n;
        length -= (size_t)n;
    }
    return 0;
}

static void reply(struct debug_client *client, struct json_writer *j, bool ok,
                  const char *error)
{
    struct json_writer out = {0};
    json_obj_begin(&out);
    json_key(&out, "ok");
    json_bool(&out, ok);
    json_key(&out, ok ? "result" : "error");
    if (ok)
        json_append(&out, j);
    else
        json_str(&out, error ? error : "unknown error");
    json_obj_end(&out);
    size_t length = 0;
    char *line = json_take(&out, &length);
    if (line) {
        write_all(client->fd, line, length);
        write_all(client->fd, "\n", 1);
        free(line);
    }
    json_reset(j);
}

static void finish(struct debug_client *client)
{
    if (client->watch > 0)
        yasl_loop_del_fd(client->app->loop, client->watch);
    close(client->fd);
    free(client);
}

static char *trim(char *text)
{
    while (*text == ' ' || *text == '\t')
        text++;
    char *end = text + strlen(text);
    while (end > text && (end[-1] == '\n' || end[-1] == '\r' ||
                          end[-1] == ' ' || end[-1] == '\t'))
        *--end = '\0';
    size_t length = strlen(text);
    if (length >= 2 && text[0] == '"' && text[length - 1] == '"') {
        text[length - 1] = '\0';
        text++;
    }
    return text;
}

static void handle(struct debug_client *client, char *line)
{
    struct app *a = client->app;
    struct json_writer j = {0};
    char *command = trim(line);
    if (!strcmp(command, "tree")) {
        struct ui_debug_view view = {
            .name = "wsap_editor",
            .root = ui_surface_root(&a->ui),
            .surface = &a->ui,
            .scene = &a->scene,
        };
        json_obj_begin(&j);
        json_key(&j, "root");
        ui_debug_write_tree(&j, &view, NULL, -1);
        json_obj_end(&j);
        reply(client, &j, true, NULL);
    } else if (!strncmp(command, "screenshot", 10) &&
               (command[10] == ' ' || command[10] == '\t')) {
        char *path = trim(command + 10);
        if (!a->frame || a->frame_width <= 0) {
            reply(client, &j, false, "no frame to capture");
        } else if (!png_write_xrgb(path, a->frame,
                                   (struct vector2i){.x = a->frame_width, .y = a->frame_height},
                                   a->frame_width)) {
            char message[256];
            snprintf(message, sizeof(message), "cannot write %s: %s", path,
                     strerror(errno));
            reply(client, &j, false, message);
        } else {
            json_obj_begin(&j);
            json_key(&j, "path");
            json_str(&j, path);
            json_key(&j, "size");
            json_vec(&j, (struct vector2i){.x = a->frame_width, .y = a->frame_height});
            json_obj_end(&j);
            reply(client, &j, true, NULL);
        }
    } else if (!strncmp(command, "scroll", 6) &&
               (command[6] == ' ' || command[6] == '\t')) {
        int lines = atoi(trim(command + 6));
        app_scroll(a, lines);
        json_obj_begin(&j);
        json_key(&j, "first_line");
        json_uint(&j, ui_editor_view_first_line(&a->view));
        json_obj_end(&j);
        reply(client, &j, true, NULL);
    } else {
        reply(client, &j, false, "unknown command");
    }
}

static void client_ready(void *userdata, int fd, short revents)
{
    (void)fd;
    struct debug_client *client = userdata;
    if (!(revents & POLLIN)) {
        finish(client);
        return;
    }
    char buffer[1024];
    ssize_t n = read(client->fd, buffer, sizeof(buffer) - 1);
    if (n <= 0) {
        finish(client);
        return;
    }
    buffer[n] = '\0';
    handle(client, buffer);
    finish(client);
}

static void listen_ready(void *userdata, int fd, short revents)
{
    (void)revents;
    struct app *a = userdata;
    int cfd = accept(fd, NULL, NULL);
    if (cfd < 0)
        return;
    struct debug_client *client = calloc(1, sizeof(*client));
    if (!client) {
        close(cfd);
        return;
    }
    client->app = a;
    client->fd = cfd;
    client->watch = yasl_loop_add_fd(a->loop, cfd, POLLIN, client_ready, client);
    if (client->watch <= 0) {
        close(cfd);
        free(client);
    }
}

bool app_debug_start(struct app *a)
{
    if (!a || !a->debug_path || !a->loop)
        return false;
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    if (strlen(a->debug_path) >= sizeof(addr.sun_path))
        return false;
    strcpy(addr.sun_path, a->debug_path);
    unlink(a->debug_path);
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return false;
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
        listen(fd, 8) != 0) {
        close(fd);
        return false;
    }
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0)
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    a->debug_fd = fd;
    a->debug_watch = yasl_loop_add_fd(a->loop, fd, POLLIN, listen_ready, a);
    if (a->debug_watch <= 0) {
        close(fd);
        a->debug_fd = -1;
        return false;
    }
    return true;
}

void app_debug_stop(struct app *a)
{
    if (!a)
        return;
    if (a->debug_watch > 0) {
        yasl_loop_del_fd(a->loop, a->debug_watch);
        a->debug_watch = -1;
    }
    if (a->debug_fd >= 0) {
        close(a->debug_fd);
        a->debug_fd = -1;
    }
    if (a->debug_path)
        unlink(a->debug_path);
}
