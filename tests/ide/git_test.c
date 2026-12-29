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

#include "../test_support.h"

#ifdef WSAP_HAS_LIBGIT2
static void check_blame_buffer(const wsap_git_blame_source *source, const char *text,
                               const char *expected, const char *first, const char *second)
{
    /* Each character denotes the expected commit, or '-' for no attribution. */
    for (size_t i = 0; expected[i]; ++i) {
        wsap_git_blame bl;
        wsap_git_err err = wsap_git_blame_buffer(source, text, strlen(text), i + 1, &bl);
        if (expected[i] == '-') {
            assert(err == WSAP_GIT_ERR_NOT_FOUND);
            assert(!bl.hash[0] && !bl.author && !bl.summary);
        } else {
            assert(err == WSAP_GIT_OK && bl.line == i + 1);
            assert(!strcmp(bl.hash, expected[i] == '1' ? first : second));
            assert(!strncmp(bl.short_hash, bl.hash, 7));
            assert(!strcmp(bl.author, "Test User") && !strcmp(bl.email, "test@example.com"));
            assert(!strcmp(bl.summary, expected[i] == '1' ? "Initial commit" : "Second commit"));
            wsap_git_blame_free(&bl);
        }
    }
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
    char root[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "git");
    test_env_isolate(root);

    char workdir[PATH_MAX];
    char bare_dir[PATH_MAX];
    char wt_dir[PATH_MAX];
    test_path_join(workdir, sizeof(workdir), root, "repo");
    test_path_join(bare_dir, sizeof(bare_dir), root, "bare");
    test_path_join(wt_dir, sizeof(wt_dir), root, "wt");
    test_mkdir_p(workdir);
    test_mkdir_p(bare_dir);

    assert(wsap_git_init() == WSAP_GIT_OK);

    const char *init_argv[] = { "git", "init", "-b", "main", NULL };
    run_git(workdir, init_argv);
    const char *cfg_name[] = { "git", "config", "user.name", "Test User", NULL };
    const char *cfg_mail[] = { "git", "config", "user.email", "test@example.com", NULL };
    run_git(workdir, cfg_name);
    run_git(workdir, cfg_mail);

    const char *bare_init[] = { "git", "init", "--bare", "-b", "main", NULL };
    run_git(bare_dir, bare_init);

    char sub_dir[PATH_MAX];
    test_path_join(sub_dir, sizeof(sub_dir), workdir, "sub");
    test_mkdir_p(sub_dir);

    /* Open from a nested directory inside the worktree. */
    wsap_git *repo = NULL;
    assert(wsap_git_open(sub_dir, &repo) == WSAP_GIT_OK);
    assert(repo != NULL);
    assert(wsap_git_workdir(repo) != NULL);
    assert(strcmp(wsap_git_workdir(repo), workdir) == 0);

    char f1[PATH_MAX];
    char f2[PATH_MAX];
    test_path_join(f1, sizeof(f1), workdir, "hello.txt");
    test_path_join(f2, sizeof(f2), workdir, "scratch.tmp");
    test_write_string(f1, "line1\nline2\nline3\n");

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
    test_write_string(f1, "line1\nline2_mod\nline3\nline4_add\n");
    /* Blame uses a short ID. A root commit has no parent and its patch must
     * come from the committed tree even with local modifications present. */
    char full[41], prefix[8];
    snprintf(prefix, sizeof(prefix), "%.7s", h1);
    assert(wsap_git_resolve_commit(repo, prefix, full) == WSAP_GIT_OK);
    assert(!strcmp(full, h1));
    wsap_git_shortstat totals;
    assert(wsap_git_commit_shortstat(repo, full, &totals) == WSAP_GIT_OK);
    assert(totals.available && totals.deletions == 0 && totals.additions == 3);
    assert(wsap_git_commit_shortstat(repo, prefix, &totals) == WSAP_GIT_ERR_INVALID);
    assert(!totals.available);
    char *details = NULL;
    size_t length = 0;
    assert(wsap_git_commit_details(repo, full, &details, &length) == WSAP_GIT_OK);
    assert(length == strlen(details) && strstr(details, h1));
    assert(strstr(details, "Author: Test User <test@example.com>"));
    assert(strstr(details, "Date:") && strstr(details, "Initial commit"));
    assert(strstr(details, "1 file changed") && strstr(details, "hello.txt"));
    assert(strstr(details, "+line1\n+line2\n+line3\n") && !strstr(details, "line2_mod"));
    free(details);
    assert(wsap_git_resolve_commit(repo, "0000000", full) == WSAP_GIT_ERR_INVALID);
    assert(wsap_git_resolve_commit(repo, "bad!", full) == WSAP_GIT_ERR_INVALID);
    assert(wsap_git_resolve_commit(repo, "HEAD", full) == WSAP_GIT_ERR_INVALID);
    assert(wsap_git_commit_details(repo, prefix, &details, &length) == WSAP_GIT_ERR_INVALID);
    assert(!details && length == 0);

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

    /* Changes in both the index and the working file are still uncommitted. */
    wsap_git_blame blame;
    assert(wsap_git_blame_file(repo, "hello.txt", 2, &blame) == WSAP_GIT_ERR_NOT_FOUND);
    assert(wsap_git_blame_file(repo, "hello.txt", 4, &blame) == WSAP_GIT_ERR_NOT_FOUND);
    assert(wsap_git_blame_file(repo, "hello.txt", 3, &blame) == WSAP_GIT_OK);
    assert(!strcmp(blame.hash, h1));
    wsap_git_blame_free(&blame);

    /* Unstage, stage_all, unstage_all, restore, trash_untracked. */
    assert(wsap_git_unstage_file(repo, "hello.txt") == WSAP_GIT_OK);
    test_write_string(f2, "temp\n");
    assert(wsap_git_blame_file(repo, "scratch.tmp", 1, &blame) == WSAP_GIT_ERR_NOT_FOUND);
    assert(wsap_git_stage_all(repo) == WSAP_GIT_OK);
    assert(wsap_git_unstage_all(repo) == WSAP_GIT_OK);
    assert(wsap_git_restore_file(repo, "hello.txt") == WSAP_GIT_OK);
    char *restored = read_file(f1);
    assert(strcmp(restored, "line1\nline2\nline3\n") == 0);
    free(restored);
    assert(wsap_git_trash_untracked(repo) == WSAP_GIT_OK);
    assert(access(f2, F_OK) != 0);

    /* Second commit + amend + blame + log. */
    test_write_string(f1, "line1\nline2_v2\nline3\n");
    assert(wsap_git_stage_file(repo, "hello.txt") == WSAP_GIT_OK);
    char h2[41] = { 0 };
    assert(wsap_git_commit(repo, "Second draft", false, h2) == WSAP_GIT_OK);
    char h2_amend[41] = { 0 };
    assert(wsap_git_commit(repo, "Second commit\n\nMore detail — café", true, h2_amend) == WSAP_GIT_OK);
    assert(strcmp(h2, h2_amend) != 0);
    assert(wsap_git_commit_shortstat(repo, h2_amend, &totals) == WSAP_GIT_OK);
    assert(totals.available && totals.deletions == 1 && totals.additions == 1);
    assert(wsap_git_commit_details(repo, h2_amend, &details, &length) == WSAP_GIT_OK);
    assert(strstr(details, "Second commit") && strstr(details, "More detail — café"));
    assert(strstr(details, " line1\n-line2\n+line2_v2\n line3\n"));
    free(details);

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

    assert(wsap_git_blame_file(repo, "hello.txt", 2, &blame) == WSAP_GIT_OK);
    assert(strcmp(blame.hash, h2_amend) == 0);
    assert(strcmp(blame.author, "Test User") == 0);
    assert(strcmp(blame.summary, "Second commit") == 0);
    wsap_git_blame_free(&blame);

    wsap_git_blame_source *source = NULL;
    assert(wsap_git_blame_load(repo, "hello.txt", NULL, &source) == WSAP_GIT_OK);
    check_blame_buffer(source, "line1\nline2_v2\nline3\n", "121-", h1, h2_amend);
    check_blame_buffer(source, "new\nline1\nline2_v2\nline3\n", "-121", h1, h2_amend);
    check_blame_buffer(source, "line1\n \nline2_v2\nline3 \nnew\n", "1-2--", h1, h2_amend);
    check_blame_buffer(source, "line2_v2\nline3\n", "21-", h1, h2_amend);
    check_blame_buffer(source, "line1\nline3\n", "11-", h1, h2_amend);
    check_blame_buffer(source, "line1\nline2_v2\nline3", "12-", h1, h2_amend);
    check_blame_buffer(source, "", "-", h1, h2_amend);
    wsap_git_blame_source_free(source);
    /* Splitting one old hunk must preserve the author on both sides. */
    assert(wsap_git_blame_load(repo, "hello.txt", h1, &source) == WSAP_GIT_OK);
    check_blame_buffer(source, "line1\nnew\nline2\nline3\n", "1-11", h1, h2_amend);
    wsap_git_blame_source_free(source);

    /* Branches. */
    char cur[128] = { 0 };
    assert(wsap_git_current_branch(repo, cur, sizeof(cur)) == WSAP_GIT_OK);
    assert(strcmp(cur, "main") == 0);
    assert(wsap_git_create_branch(repo, "feature", true) == WSAP_GIT_OK);
    assert(wsap_git_current_branch(repo, cur, sizeof(cur)) == WSAP_GIT_OK);
    assert(strcmp(cur, "feature") == 0);
    test_write_string(f1, "line1\nfeature_change\nline3\n");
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
    test_write_string(f1, "line1\nstashed\nline3\n");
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

    assert(wsap_git_create_branch(repo, "to-merge", true) == WSAP_GIT_OK);
    test_write_string(f2, "from feature\n");
    assert(wsap_git_stage_file(repo, "scratch.tmp") == WSAP_GIT_OK);
    assert(wsap_git_commit(repo, "Feature", false, full) == WSAP_GIT_OK);
    assert(wsap_git_checkout_branch(repo, "main") == WSAP_GIT_OK);
    run_git(workdir, (const char *const[]){ "git", "merge", "--no-ff", "to-merge",
                                             "-m", "Merge feature", NULL });
    assert(wsap_git_list_commits(repo, 1, &commits, &ccount) == WSAP_GIT_OK && ccount == 1);
    assert(commits[0].parent_count == 2);
    assert(wsap_git_commit_shortstat(repo, commits[0].hash, &totals) == WSAP_GIT_OK);
    assert(totals.available && totals.deletions == 0 && totals.additions == 1);
    assert(wsap_git_commit_details(repo, commits[0].hash, &details, &length) == WSAP_GIT_OK);
    assert(strstr(details, "Merge:") && strstr(details, "diff against first parent"));
    assert(strstr(details, "+from feature"));
    free(details);
    wsap_git_commits_free(commits, ccount);

    /* The merge and rename replaced the on-disk index outside the editor. */
    run_git(workdir, (const char *const[]){ "git", "mv", "hello.txt", "renamed.txt", NULL });
    assert(wsap_git_commit(repo, "Rename a file", false, full) == WSAP_GIT_OK);
    assert(wsap_git_commit_shortstat(repo, full, &totals) == WSAP_GIT_OK);
    assert(totals.available && totals.deletions == 0 && totals.additions == 0);
    assert(wsap_git_commit_details(repo, full, &details, &length) == WSAP_GIT_OK);
    assert(strstr(details, "rename from hello.txt") && strstr(details, "rename to renamed.txt"));
    assert(!strstr(details, "scratch.tmp"));
    free(details);

    test_write_string(f2, "external addition\n");
    run_git(workdir, (const char *const[]){ "git", "add", "scratch.tmp", NULL });
    assert(wsap_git_diff_file(repo, "scratch.tmp", true, &diff) == WSAP_GIT_OK);
    assert(diff.patch && strstr(diff.patch, "+external addition"));
    wsap_git_diff_free(&diff);

    test_write_string(f2, "another external addition\n");
    run_git(workdir, (const char *const[]){ "git", "add", "scratch.tmp", NULL });
    test_write_string(f1, "new file\n");
    assert(wsap_git_stage_file(repo, "hello.txt") == WSAP_GIT_OK);
    assert(wsap_git_diff_file(repo, "scratch.tmp", true, &diff) == WSAP_GIT_OK);
    assert(diff.patch && strstr(diff.patch, "+another external addition"));
    wsap_git_diff_free(&diff);

    test_write_string(f2, "keep this staged\n");
    run_git(workdir, (const char *const[]){ "git", "add", "scratch.tmp", NULL });
    assert(wsap_git_unstage_file(repo, "hello.txt") == WSAP_GIT_OK);
    assert(wsap_git_diff_file(repo, "scratch.tmp", true, &diff) == WSAP_GIT_OK);
    assert(diff.patch && strstr(diff.patch, "+keep this staged"));
    wsap_git_diff_free(&diff);

    /* Oversize patches should preserve the metadata and indicate truncation. */
    size_t limit = 2u * 1024u * 1024u;
    char *large = malloc(limit + 1);
    assert(large);
    memset(large, 'x', limit);
    large[limit] = '\0';
    test_write_string(f2, large);
    free(large);
    assert(wsap_git_stage_file(repo, "scratch.tmp") == WSAP_GIT_OK);
    assert(wsap_git_commit(repo, "Large change", false, full) == WSAP_GIT_OK);
    assert(wsap_git_commit_details(repo, full, &details, &length) == WSAP_GIT_OK);
    assert(strstr(details, "Large change") && strstr(details, "preview truncated"));
    assert(strlen(details) == length && length < limit);
    free(details);

    char *message = malloc(limit + 1);
    assert(message);
    memset(message, 'm', limit);
    memcpy(message, "Long message\n\n", 14);
    message[limit] = '\0';
    assert(wsap_git_commit(repo, message, true, full) == WSAP_GIT_OK);
    free(message);
    assert(wsap_git_commit_details(repo, full, &details, &length) == WSAP_GIT_OK);
    assert(strstr(details, "Long message") && strstr(details, "preview truncated"));
    assert(strlen(details) == length && length < limit);
    free(details);

    wsap_git_close(repo);
    wsap_git_shutdown();

    test_temp_dir_remove(root);
    printf("PASS: git tests\n");
    return 0;
#endif
}
