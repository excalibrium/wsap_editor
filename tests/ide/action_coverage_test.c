#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>

#include "ide/actions.h"
#include "ide/keymap.h"
#include "../test_support.h"

int main(void)
{
    char root[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "action-coverage");
    test_env_isolate(root);

    size_t act_count = wsap_action_count();
    assert(act_count == 532u);
    const wsap_action_info *all = wsap_action_all();
    for (size_t i = 0u; i < act_count; i++) {
        assert(all[i].id > WSAP_ACT_NONE && all[i].id < WSAP_ACT_COUNT);
        assert(all[i].name && all[i].name[0]);
        assert(all[i].label && all[i].label[0]);
        assert(all[i].ns && all[i].ns[0]);
        assert(wsap_action_find(all[i].name) == all[i].id);
        assert(wsap_action_get(all[i].id) == &all[i]);
    }

    size_t excl_count = wsap_action_excluded_count();
    assert(excl_count == 93u);
    const char *const *excl = wsap_action_excluded_names();
    for (size_t i = 0u; i < excl_count; i++) {
        assert(excl[i] && excl[i][0]);
        assert(wsap_action_is_excluded(excl[i]));
        assert(wsap_action_find(excl[i]) == WSAP_ACT_NONE);
    }

    static const char *const FILES[] = {
        WSAP_EDITOR_DEV_ASSETS_DIR "/keymaps/default-linux.json",
        WSAP_EDITOR_DEV_ASSETS_DIR "/keymaps/default-macos.json",
        WSAP_EDITOR_DEV_ASSETS_DIR "/keymaps/default-windows.json",
    };

    for (size_t i = 0u; i < sizeof(FILES) / sizeof(FILES[0]); i++) {
        wsap_keymap *km = wsap_keymap_create();
        assert(km != NULL);
        char err[256] = { 0 };
        bool loaded = wsap_keymap_load_file(km, FILES[i], false, err, sizeof(err));
        if (!loaded) {
            fprintf(stderr, "Failed to load %s: %s\n", FILES[i], err);
        }
        assert(loaded);
        if (wsap_keymap_parse_errors(km) != 0u) {
            fprintf(stderr, "%s had %zu parse errors (last: %s)\n",
                    FILES[i], wsap_keymap_parse_errors(km), err);
        }
        assert(wsap_keymap_parse_errors(km) == 0u);
        size_t unk = wsap_keymap_unknown_count(km);
        for (size_t u = 0u; u < unk; u++) {
            fprintf(stderr, "%s unknown action: %s\n", FILES[i], wsap_keymap_unknown_name(km, u));
        }
        assert(unk == 0u);
        printf("%s: bindings=%zu skipped_excluded=%zu\n",
               FILES[i], wsap_keymap_count(km), wsap_keymap_skipped_excluded_count(km));
        wsap_keymap_destroy(km);
    }

    test_temp_dir_remove(root);
    printf("action_coverage_test: PASS (actions=%zu, excluded=%zu)\n", act_count, excl_count);
    return 0;
}
