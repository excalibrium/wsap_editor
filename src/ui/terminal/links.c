#define _XOPEN_SOURCE 700

#include "ui/terminal/links.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include "platform/path.h"
#ifdef _WIN32
#include "platform/win32/shell.h"
#endif

#include "ide/lsp/lsp.h"

static bool regular_file(const char *root, const char *path, wsap_terminal_link *out)
{
    char joined[PATH_MAX];
    if (root) {
        size_t rlen = strlen(root);
        const char *sep = (rlen > 0 && wsap_is_path_sep(root[rlen - 1])) ? "" : "/";
        int n = snprintf(joined, sizeof(joined), "%s%s%s", root, sep, path);
        if (n <= 0 || (size_t)n >= sizeof(joined)) return false;
        path = joined;
    }
    struct stat st;
    if (stat(path, &st) || !S_ISREG(st.st_mode)) return false;
    char resolved[PATH_MAX];
    if (!realpath(path, resolved) || strlen(resolved) >= sizeof(out->target)) return false;
    strcpy(out->target, resolved);
    return true;
}

/* Where a relative path can start. All members can be NULL. */
struct origin {
    const struct wsap_term *term;
    const wsap_project *project;
    const char *directory;
};

/* An include path starts in some directory above the file that names it. */
static bool file_above(const struct origin *from, const char *path, wsap_terminal_link *out)
{
    char directory[PATH_MAX];
    if (!from->directory || strlen(from->directory) >= sizeof(directory)) return false;
    strcpy(directory, from->directory);
    const char *root = from->project ? wsap_project_root_for_path(from->project, directory) : NULL;
    size_t shortest = root ? strlen(root) : strlen(directory);
    for (;;) {
        if (regular_file(directory, path, out)) return true;
        const char *slash = wsap_last_path_sep(directory);
        if (!slash) return false;
        size_t index = (size_t)(slash - directory);
        if (index == 0u) {
            return shortest == 1u && root && wsap_is_path_sep(root[0]) && root[1] == '\0' &&
                   regular_file("/", path, out);
        }
        if (wsap_drive_path(directory) && index == 2u) {
            if (shortest > 3u || directory[3] == '\0') return false;
            directory[3] = '\0';
            return regular_file(directory, path, out);
        }
        if (index < shortest) return false;
        directory[index] = '\0';
    }
}

static bool resolve_file(const struct origin *from, const char *path, wsap_terminal_link *out)
{
    if (!*path) return false;
    if (wsap_path_absolute(path)) return regular_file(NULL, path, out);
    if (path[0] == '~' && wsap_is_path_sep(path[1])) {
        const char *home = getenv("HOME");
        return home && home[0] && regular_file(home, path + 2, out);
    }
    if (file_above(from, path, out)) return true;
    char *cwd = wsap_term_cwd(from->term);
    bool found = cwd && regular_file(cwd, path, out);
    free(cwd);
    if (found) return true;
    size_t roots = from->project ? wsap_project_root_count(from->project) : 0;
    for (size_t i = 0; i < roots; ++i) {
        const char *root = wsap_project_root_path(from->project, i);
        if (root && regular_file(root, path, out)) return true;
    }
    return false;
}

static bool number(const char **cursor, uint32_t *value)
{
    const char *p = *cursor;
    uint32_t n = 0;
    if (!isdigit((unsigned char)*p)) return false;
    do {
        uint32_t digit = (uint32_t)(*p++ - '0');
        if (n > (UINT32_MAX - digit) / 10u) return false;
        n = n * 10u + digit;
    } while (isdigit((unsigned char)*p));
    *value = n;
    *cursor = p;
    return true;
}

/* Compiler diagnostics use :line[:column]. Agent tools and source browsers
 * also emit #Lline, #LlineCcolumn and #Lfirst-Llast. */
static void split_location(char *path, wsap_terminal_link *out)
{
    char *start = strrchr(path, '#');
    bool fragment = start && (start[1] == 'L' || start[1] == 'l');
    if (!fragment) {
        char *base = path + wsap_is_path_sep(*path);
        start = strchr(wsap_drive_path(base) ? base + 2 : path, ':');
    }
    if (!start) return;
    const char *p = start + (fragment ? 2 : 1);
    uint32_t line = 0, col = 0;
    if (!number(&p, &line) || !line) return;
    if (*p == ':' || (fragment && (*p == 'C' || *p == 'c'))) {
        p++;
        if (!number(&p, &col)) return;
    } else if (fragment && *p == '-') {
        p++;
        if (*p == 'L' || *p == 'l') p++;
        uint32_t last;
        if (!number(&p, &last) || last < line) return;
    }
    if (*p) return;
    *start = '\0';
    out->line = line;
    out->col = col;
}

static bool local_file_uri(char *uri, wsap_terminal_link *out)
{
    const char *host = uri + 7;
    const char *slash = strchr(host, '/');
    if (!slash || strstr(slash, "%00")) return false;
    size_t len = (size_t)(slash - host);
    if (len && !(len == 9 && !strncasecmp(host, "localhost", len))) {
        char name[256] = { 0 };
#ifdef _WIN32
        int status = wsap_win_hostname(name, sizeof(name));
#else
        int status = gethostname(name, sizeof(name) - 1);
#endif
        if (status || strlen(name) != len ||
            strncasecmp(host, name, len)) return false;
    }
    memmove(uri + 7, slash, strlen(slash) + 1);
    memcpy(uri, "file://", 7);
    split_location(uri + 7, out);
    char *path = wsap_lsp_uri_to_path(uri);
    if (!path) return false;
    bool ok = !strpbrk(path, "\r\n") && regular_file(NULL, path, out);
    free(path);
    return ok;
}

static size_t scheme_length(const char *s)
{
    if (!strncasecmp(s, "https://", 8)) return 8;
    if (!strncasecmp(s, "http://", 7) || !strncasecmp(s, "file://", 7)) return 7;
    return 0;
}

static bool destination(const struct origin *from, const char *text, size_t start, size_t end, bool explicit_link,
                        wsap_terminal_link *out)
{
    if (end <= start || end - start >= sizeof(out->target)) return false;
    out->start = start;
    out->end = end;
    out->line = out->col = 0;
    out->is_url = false;
    char token[sizeof(out->target)];
    memcpy(token, text + start, end - start);
    token[end - start] = '\0';
    for (const unsigned char *s = (const unsigned char *)token; *s; ++s)
        if (*s < 0x20 || *s == 0x7f) return false;
    size_t scheme = scheme_length(token);
    if (scheme) {
        if (!strncasecmp(token, "file:", 5)) return local_file_uri(token, out);
        if (!token[scheme] || strchr("/?#", token[scheme]) || strchr(token, ' ')) return false;
        memcpy(token, scheme == 8 ? "https://" : "http://", scheme);
        strcpy(out->target, token);
        out->is_url = true;
        return true;
    }
    if (strstr(token, "://")) return false;
    split_location(token, out);
    /* Avoid looking up each ordinary word from terminal output on disk. */
#ifdef _WIN32
    const char *path_marks = "./\\";
#else
    const char *path_marks = "./";
#endif
    if (!explicit_link && !out->line && !strpbrk(token, path_marks) &&
        strcmp(token, "Makefile") && strcmp(token, "Dockerfile") &&
        strcmp(token, "LICENSE") && strcmp(token, "README")) return false;
    return resolve_file(from, token, out);
}

static bool delimiter(unsigned char c)
{
    return c <= 0x20 || c == 0x7f || strchr("<>\"'()[]{}`,;!?=|", c);
}

static size_t uri_end(const char *s, size_t i)
{
    unsigned parens = 0, brackets = 0;
    for (; s[i] && (unsigned char)s[i] > ' ' && !strchr("<>\"'`{}|", s[i]); i++) {
        if (s[i] == '(') ++parens;
        if (s[i] == '[') ++brackets;
        if (s[i] == ')') {
            if (!parens) break;
            parens--;
        }
        if (s[i] == ']') {
            if (!brackets) break;
            brackets--;
        }
    }
    while (i && strchr(".,;:!?", s[i - 1])) i--;
    return i;
}

static bool parse(const struct origin *from, const char *text, size_t pos, bool osc,
                  wsap_terminal_link *out)
{
    if (!text || !out) return false;
    size_t len = strlen(text);
    if (pos >= len) return false;
    if (osc) return destination(from, text, 0, len, true, out);
    for (size_t i = 0; i <= pos; i++) {
        if (text[i] != 'h' && text[i] != 'H' && text[i] != 'f' && text[i] != 'F') continue;
        size_t scheme = scheme_length(text + i);
        if (!scheme) continue;
        size_t end = uri_end(text, i + scheme);
        if (pos < end) return destination(from, text, i, end, true, out);
        i = end - 1;
    }
    /* Quoted references can contain spaces. */
    for (size_t i = 0; i <= pos; i++) {
        if (!strchr("'`\"", text[i])) continue;
        /* Do not pair an apostrophe in a contraction with a later opening quote. */
        if (text[i] == '\'' && i > 0 && isalnum((unsigned char)text[i - 1]) &&
            isalpha((unsigned char)text[i + 1])) continue;
        const char *close = strchr(text + i + 1, text[i]);
        if (!close) continue;
        size_t end = (size_t)(close - text);
        if (pos > i && pos < end && destination(from, text, i + 1, end, false, out))
            return true;
        i = end;
    }
    if (delimiter((unsigned char)text[pos])) return false;
    size_t start = pos, end = pos + 1;
    while (start && !delimiter((unsigned char)text[start - 1])) start--;
    while (end < len && !delimiter((unsigned char)text[end])) end++;
    while (end > start && strchr(".:", text[end - 1])) end--;
    return pos < end && destination(from, text, start, end, false, out);
}

bool wsap_terminal_link_parse(const struct wsap_term *term, const wsap_project *project,
                              const char *text, size_t pos, bool osc, wsap_terminal_link *out)
{
    return parse(&(struct origin){.term = term, .project = project}, text, pos, osc, out);
}

bool wsap_editor_link_parse(const wsap_project *project, const char *directory, const char *text,
                            size_t pos, wsap_terminal_link *out)
{
    return parse(&(struct origin){.project = project, .directory = directory}, text, pos, false, out);
}
