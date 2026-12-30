#ifndef WSAP_WIN32_DIRENT_H
#define WSAP_WIN32_DIRENT_H

/* Names are valid UTF-8 and remain available until readdir or closedir. */
struct dirent { char d_name[1024]; };
/* Owns the native enumeration handle and entry buffer. */
typedef struct wsap_dir DIR;

/* Starts enumerating a directory, or returns NULL with errno set. */
DIR *opendir(const char *path);
/* Returns a borrowed entry or NULL at end of directory or on error. */
struct dirent *readdir(DIR *dir);
/* Releases all resources held by the iterator. */
int closedir(DIR *dir);

#endif
