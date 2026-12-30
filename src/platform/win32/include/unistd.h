#ifndef WSAP_WIN32_UNISTD_H
#define WSAP_WIN32_UNISTD_H

#include <direct.h>
#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <limits.h>
#include <process.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#ifndef _SSIZE_T_DEFINED
#define _SSIZE_T_DEFINED
typedef intptr_t ssize_t;
#endif
typedef int pid_t;
typedef int mode_t;

#ifndef ESTALE
#define ESTALE 1168
#endif
#define F_OK 0
#define X_OK 0
#define O_CLOEXEC _O_NOINHERIT
#define S_ISLNK(m) (((m) & _S_IFMT) == 0120000)
#define S_ISDIR(m) (((m) & _S_IFMT) == _S_IFDIR)
#define S_ISREG(m) (((m) & _S_IFMT) == _S_IFREG)

/* The CRT stat structure truncates file IDs and omits subsecond timestamps. */
struct wsap_stat {
    uint64_t st_dev, st_ino;
    int64_t st_size;
    uint32_t st_nlink;
    mode_t st_mode;
    struct timespec st_mtim, st_ctim;
};

/* Reports identity, timestamps, and type for the target of path. */
int wsap_stat(const char *path, struct wsap_stat *st);
/* Reports the link itself for name-surrogate reparse points. */
int lstat(const char *path, struct wsap_stat *st);
/* Reports the open file, including when its path has been replaced. */
int wsap_fstat(int fd, struct wsap_stat *st);
/* Opens a binary non-inheritable descriptor that permits rename while open. */
int wsap_open(const char *path, int flags, ...);
/* Replaces a file in the same volume and reports errors through errno. */
int wsap_rename(const char *from, const char *to);
/* Resolves an existing path into a PATH_MAX buffer, or allocates it if NULL. */
char *realpath(const char *path, char *out);
/* Creates a new exclusive file by replacing the last six Xs in path. */
int mkstemp(char *path);
/* Copies up to cap bytes of the symbolic link target without a trailing NUL. */
ssize_t readlink(const char *path, char *out, size_t cap);
/* Creates a symbolic link when the system permits it. */
int symlink(const char *target, const char *path);
/* Reads at an explicit file offset on an editor-owned descriptor. */
ssize_t pread(int fd, void *buf, size_t len, int64_t offset);
/* Writes at an explicit file offset on an editor-owned descriptor. */
ssize_t pwrite(int fd, const void *buf, size_t len, int64_t offset);

#undef stat
#undef fstat
#define stat wsap_stat
#define fstat wsap_fstat
#define open(...) wsap_open(__VA_ARGS__)
#define rename(from, to) wsap_rename(from, to)
/* Creates a directory from a UTF-8 path. */
int wsap_mkdir(const char *path);
/* Removes a file, or an empty directory when directory is nonzero. */
int wsap_remove(const char *path, int directory);
/* Checks access using a UTF-8 path, including long filenames. */
int wsap_access(const char *path, int mode);
/* Opens a UTF-8 filename with standard CRT mode flags. */
FILE *wsap_fopen(const char *path, const char *mode);
#define mkdir(path, mode) wsap_mkdir(path)
#define rmdir(path) wsap_remove(path, 1)
#define access(path, mode) wsap_access(path, mode)
#define unlink(path) wsap_remove(path, 0)
#define fopen(path, mode) wsap_fopen(path, mode)
#define fsync _commit
#define fdopen _fdopen
#define fileno _fileno
#define getpid _getpid
#define strtok_r strtok_s

/* The CRT takes an unsigned count and rejects counts over INT_MAX. */
static inline unsigned wsap_io_size(size_t length)
{
    return length > INT_MAX ? INT_MAX : (unsigned)length;
}

/* Truncates a binary file, retaining the full 64-bit offset. */
static inline int ftruncate(int fd, int64_t len)
{
    return _chsize_s(fd, len) ? -1 : 0;
}

#endif
