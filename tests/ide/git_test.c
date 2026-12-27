#define _POSIX_C_SOURCE 200809L
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "ide/git.h"

#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#ifdef WSAP_HAS_LIBGIT2
static void ensure_dir(const char *path)
{
    if (mkdir(path, 0755) != 0 && errno != EEXIST) {
        perror("mkdir");
        abort();
    }
}

static void remove_rf(const char *path)
{
    struct stat st;
    if (lstat(path, &st) != 0)
        return;
    if (!S_ISDIR(st.st_mode)) {
        unlink(path);
        return;
    }
    DIR *d = opendir(path);
    if (!d)
        return;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
            continue;
        char child[PATH_MAX];
        snprintf(child, sizeof(child), "%s/%s", path, ent->d_name);
        remove_rf(child);
    }
    closedir(d);
    rmdir(path);
}

static void write_file(const char *path, const char *content)
{
    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    size_t len = strlen(content);
    assert(fwrite(content, 1, len, fp) == len);
    assert(fclose(fp) == 0);
}

static char *read_file(const char *path)
{
    FILE *fp = fopen(path, "rb");
    assert(fp != NULL);
    assert(fseek(fp, 0, SEEK_END) == 0);
    long sz = ftell(fp);
    assert(sz >= 0 && fseek(fp, 0, SEEK_SET) == 0);
    char *buf = malloc((size_t)sz + 1);
    assert(buf != NULL);
    size_t n = sz > 0 ? fread(buf, 1, (size_t)sz, fp) : 0;
    assert(n == (size_t)sz);
    buf[n] = '\0';
    fclose(fp);
    return buf;
}

static void run_git(const char *cwd, const char *const *argv)
{
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        if (cwd)
            assert(chdir(cwd) == 0);
        execvp("git", (char *const *)argv);
        _exit(127);
    }
    int status = 0;
    assert(waitpid(pid, &status, 0) == pid);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

static bool has_status_path(const wsap_git_status_entry *entries, size_t count,
                            const char *path, uint32_t must_have_flags)
{
    for (size_t i = 0; i < count; i++) {
        if (strcmp(entries[i].path, path) == 0 &&
            (entries[i].status_flags & must_have_flags) == must_have_flags) {
            return true;
        }
    }
    return false;
}

#endif

int main(void)
{
#ifndef WSAP_HAS_LIBGIT2
    assert(wsap_git_init() == WSAP_GIT_ERR_UNSUPPORTED);
    printf("PASS: git stub test (libgit2 disabled)\n");
    return 0;
#else
    const char *base_root = "/mnt/HDD/GitHub/guistuff/.scratch";
    const char *scratch = "/mnt/HDD/GitHub/guistuff/.scratch/wsap-editor-tests";
    ensure_dir(base_root);
    ensure_dir(scratch);

    char workdir[PATH_MAX];
    snprintf(workdir, sizeof(workdir), "%s/git-repo-XXXXXX", scratch);
    assert(mkdtemp(workdir) != NULL);

    char bare_dir[PATH_MAX];
    snprintf(bare_dir, sizeof(bare_dir), "%s/git-bare-XXXXXX", scratch);
    assert(mkdtemp(bare_dir) != NULL);

    char wt_dir[PATH_MAX];
    snprintf(wt_dir, sizeof(wt_dir), "%s/git-wt-XXXXXX", scratch);
    assert(mkdtemp(wt_dir) != NULL);
    rmdir(wt_dir);

    assert(wsap_git_init() == WSAP_GIT_OK);

    const char *init_argv[] = { "git", "init", "-b", "main", NULL };
    run_git(workdir, init_argv);
    const char *cfg_name[] = { "git", "config", "user.name", "Test User", NULL };
    const char *cfg_mail[] = { "git", "config", "user.email", "test@example.com", NULL };
    run_git(workdir, cfg_name);
    run_git(workdir, cfg_mail);

    const char *bare_init[] = { "git", "init", "--bare", "-b", "main", NULL };
    run_git(bare_dir, bare_init);

    char sub_dir[PATH_MAX + 32];
    snprintf(sub_dir, sizeof(sub_dir), "%s/sub", workdir);
    ensure_dir(sub_dir);

    /* Open from a nested directory inside the worktree. */
    wsap_git *repo = NULL;
    assert(wsap_git_open(sub_dir, &repo) == WSAP_GIT_OK);
    assert(repo != NULL);
    assert(wsap_git_workdir(repo) != NULL);
    assert(strcmp(wsap_git_workdir(repo), workdir) == 0);

    char f1[PATH_MAX + 32];
    char f2[PATH_MAX + 32];
    snprintf(f1, sizeof(f1), "%s/hello.txt", workdir);
    snprintf(f2, sizeof(f2), "%s/scratch.tmp", workdir);
    write_file(f1, "line1\nline2\nline3\n");

    wsap_git_status_entry *entries = NULL;
    size_t scount = 0;
    assert(wsap_git_status(repo, &entries, &scount) == WSAP_GIT_OK);
    assert(has_status_path(entries, scount, "hello.txt", WSAP_GIT_STATUS_UNTRACKED));
    wsap_git_status_free(entries, scount);

    assert(wsap_git_stage_file(repo, "hello.txt") == WSAP_GIT_OK);
    assert(wsap_git_status(repo, &entries, &scount) == WSAP_GIT_OK);
    assert(has_status_path(entries, scount, "hello.txt", WSAP_GIT_STATUS_STAGED | WSAP_GIT_STATUS_NEW));
    wsap_git_status_free(entries, scount);

    char h1[41] = { 0 };
    assert(wsap_git_commit(repo, "Initial commit", false, h1) == WSAP_GIT_OK);
    assert(strlen(h1) == 40);

    /* Modify and inspect diff + hunks. */
    write_file(f1, "line1\nline2_mod\nline3\nline4_add\n");
    wsap_git_diff diff = { 0 };
    assert(wsap_git_diff_file(repo, "hello.txt", false, &diff) == WSAP_GIT_OK);
    assert(diff.patch && strstr(diff.patch, "+line2_mod") != NULL);
    assert(diff.hunk_count >= 1);
    wsap_git_diff_free(&diff);

    /* Stage only line 2 (not line 4). */
    assert(wsap_git_stage_range(repo, "hello.txt", 2, 2) == WSAP_GIT_OK);
    assert(wsap_git_diff_file(repo, "hello.txt", true, &diff) == WSAP_GIT_OK);
    assert(strstr(diff.patch, "+line2_mod") != NULL);
    assert(strstr(diff.patch, "+line4_add") == NULL);
    wsap_git_diff_free(&diff);

    assert(wsap_git_diff_file(repo, "hello.txt", false, &diff) == WSAP_GIT_OK);
    assert(strstr(diff.patch, "+line4_add") != NULL);
    assert(strstr(diff.patch, "+line2_mod") == NULL);
    wsap_git_diff_free(&diff);

    /* Unstage, stage_all, unstage_all, restore, trash_untracked. */
    assert(wsap_git_unstage_file(repo, "hello.txt") == WSAP_GIT_OK);
    write_file(f2, "temp\n");
    assert(wsap_git_stage_all(repo) == WSAP_GIT_OK);
    assert(wsap_git_unstage_all(repo) == WSAP_GIT_OK);
    assert(wsap_git_restore_file(repo, "hello.txt") == WSAP_GIT_OK);
    char *restored = read_file(f1);
    assert(strcmp(restored, "line1\nline2\nline3\n") == 0);
    free(restored);
    assert(wsap_git_trash_untracked(repo) == WSAP_GIT_OK);
    assert(access(f2, F_OK) != 0);

    /* Second commit + amend + blame + log. */
    write_file(f1, "line1\nline2_v2\nline3\n");
    assert(wsap_git_stage_file(repo, "hello.txt") == WSAP_GIT_OK);
    char h2[41] = { 0 };
    assert(wsap_git_commit(repo, "Second draft", false, h2) == WSAP_GIT_OK);
    char h2_amend[41] = { 0 };
    assert(wsap_git_commit(repo, "Second commit", true, h2_amend) == WSAP_GIT_OK);
    assert(strcmp(h2, h2_amend) != 0);

    wsap_git_commit_info *commits = NULL;
    size_t ccount = 0;
    assert(wsap_git_list_commits(repo, 10, &commits, &ccount) == WSAP_GIT_OK);
    assert(ccount == 2);
    assert(strcmp(commits[0].summary, "Second commit") == 0);
    assert(commits[0].parent_count == 1);
    assert(strcmp(commits[0].parent_hashes[0], h1) == 0);
    assert(strcmp(commits[1].summary, "Initial commit") == 0);
    assert(commits[1].parent_count == 0);
    wsap_git_commits_free(commits, ccount);

    wsap_git_blame blame = { 0 };
    assert(wsap_git_blame_file(repo, "hello.txt", 2, &blame) == WSAP_GIT_OK);
    assert(strcmp(blame.hash, h2_amend) == 0);
    assert(strcmp(blame.author, "Test User") == 0);
    assert(strcmp(blame.summary, "Second commit") == 0);
    wsap_git_blame_free(&blame);

    /* Branches. */
    char cur[128] = { 0 };
    assert(wsap_git_current_branch(repo, cur, sizeof(cur)) == WSAP_GIT_OK);
    assert(strcmp(cur, "main") == 0);
    assert(wsap_git_create_branch(repo, "feature", true) == WSAP_GIT_OK);
    assert(wsap_git_current_branch(repo, cur, sizeof(cur)) == WSAP_GIT_OK);
    assert(strcmp(cur, "feature") == 0);
    write_file(f1, "line1\nfeature_change\nline3\n");
    assert(wsap_git_stage_file(repo, "hello.txt") == WSAP_GIT_OK);
    assert(wsap_git_commit(repo, "Feature work", false, NULL) == WSAP_GIT_OK);

    wsap_git_branch *branches = NULL;
    size_t bcount = 0;
    assert(wsap_git_list_branches(repo, &branches, &bcount) == WSAP_GIT_OK);
    assert(bcount >= 2);
    wsap_git_branches_free(branches, bcount);

    assert(wsap_git_checkout_branch(repo, "main") == WSAP_GIT_OK);
    assert(wsap_git_delete_branch(repo, "feature", false) != WSAP_GIT_OK);
    assert(wsap_git_delete_branch(repo, "feature", true) == WSAP_GIT_OK);

    /* Stashes. */
    write_file(f1, "line1\nstashed\nline3\n");
    assert(wsap_git_stash_save(repo, "wip", false) == WSAP_GIT_OK);
    char *after_stash = read_file(f1);
    assert(strcmp(after_stash, "line1\nline2_v2\nline3\n") == 0);
    free(after_stash);

    wsap_git_stash *stashes = NULL;
    size_t stcount = 0;
    assert(wsap_git_list_stashes(repo, &stashes, &stcount) == WSAP_GIT_OK);
    assert(stcount == 1);
    assert(strstr(stashes[0].message, "wip") != NULL);
    wsap_git_stashes_free(stashes, stcount);

    assert(wsap_git_stash_pop(repo, 0) == WSAP_GIT_OK);
    char *after_pop = read_file(f1);
    assert(strcmp(after_pop, "line1\nstashed\nline3\n") == 0);
    free(after_pop);
    assert(wsap_git_restore_tracked(repo) == WSAP_GIT_OK);

    /* Worktrees. */
    assert(wsap_git_add_worktree(repo, "wt1", wt_dir, NULL) == WSAP_GIT_OK);
    wsap_git_worktree *wts = NULL;
    size_t wcount = 0;
    assert(wsap_git_list_worktrees(repo, &wts, &wcount) == WSAP_GIT_OK);
    assert(wcount == 1 && strcmp(wts[0].name, "wt1") == 0);
    wsap_git_worktrees_free(wts, wcount);
    assert(wsap_git_remove_worktree(repo, "wt1", true) == WSAP_GIT_OK);

    /* Remote sync via safe git CLI subprocess against local bare remote. */
    const char *add_remote[] = { "git", "remote", "add", "origin", bare_dir, NULL };
    run_git(workdir, add_remote);
    wsap_git_sync_result sres = { 0 };
    assert(wsap_git_push(repo, "origin", "main", &sres) == WSAP_GIT_OK);
    assert(sres.exit_code == 0);
    wsap_git_sync_result_free(&sres);
    assert(wsap_git_fetch(repo, "origin", &sres) == WSAP_GIT_OK);
    wsap_git_sync_result_free(&sres);
    assert(wsap_git_pull(repo, "origin", "main", &sres) == WSAP_GIT_OK);
    wsap_git_sync_result_free(&sres);
    assert(wsap_git_pull_rebase(repo, "origin", "main", &sres) == WSAP_GIT_OK);
    wsap_git_sync_result_free(&sres);
    assert(wsap_git_force_push(repo, "origin", "main", &sres) == WSAP_GIT_OK);
    wsap_git_sync_result_free(&sres);

    wsap_git_close(repo);
    wsap_git_shutdown();

    remove_rf(wt_dir);
    remove_rf(bare_dir);
    remove_rf(workdir);
    printf("PASS: git tests\n");
    return 0;
#endif
}
