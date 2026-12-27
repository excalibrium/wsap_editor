#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "ide/actions.h"
#include "ide/keymap.h"

#define SCRATCH_ROOT "/mnt/HDD/GitHub/guistuff/.scratch/wsap-editor-tests/keymap"

static void mkdir_p(const char *path)
{
    char buf[1024];
    snprintf(buf, sizeof(buf), "%s", path);
    for (char *p = buf + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            (void)mkdir(buf, 0755);
            *p = '/';
        }
    }
    (void)mkdir(buf, 0755);
}

static void isolate_env(void)
{
    mkdir_p(SCRATCH_ROOT "/config");
    mkdir_p(SCRATCH_ROOT "/data");
    mkdir_p(SCRATCH_ROOT "/cache");
    mkdir_p(SCRATCH_ROOT "/home");
    assert(setenv("XDG_CONFIG_HOME", SCRATCH_ROOT "/config", 1) == 0);
    assert(setenv("XDG_DATA_HOME", SCRATCH_ROOT "/data", 1) == 0);
    assert(setenv("XDG_CACHE_HOME", SCRATCH_ROOT "/cache", 1) == 0);
    assert(setenv("HOME", SCRATCH_ROOT "/home", 1) == 0);
}

static void test_keystroke_parse_and_format(void)
{
    wsap_keystroke ks;
    assert(wsap_keystroke_parse("ctrl-shift-p", &ks));
    assert(ks.key_kind == WSAP_KEY_CHAR && ks.codepoint == 'p');
    assert(ks.mods == (WSAP_MOD_CTRL | WSAP_MOD_SHIFT));

    char buf[64];
    wsap_keystroke_format(&ks, buf, sizeof(buf));
    assert(strcmp(buf, "ctrl-shift-p") == 0);

    assert(wsap_keystroke_parse("-", &ks));
    assert(ks.key_kind == WSAP_KEY_CHAR && ks.codepoint == '-' && ks.mods == 0u);

    assert(wsap_keystroke_parse("ctrl--", &ks));
    assert(ks.key_kind == WSAP_KEY_CHAR && ks.codepoint == '-' && ks.mods == WSAP_MOD_CTRL);
    wsap_keystroke_format(&ks, buf, sizeof(buf));
    assert(strcmp(buf, "ctrl--") == 0);

    assert(wsap_keystroke_parse("secondary-s", &ks));
#if defined(__APPLE__)
    assert(ks.mods == WSAP_MOD_SUPER);
#else
    assert(ks.mods == WSAP_MOD_CTRL);
#endif

    assert(wsap_keystroke_parse("cmd-f12", &ks));
    assert(ks.key_kind == WSAP_KEY_F12 && ks.mods == WSAP_MOD_SUPER);

    assert(wsap_keystroke_parse("escape", &ks));
    assert(ks.key_kind == WSAP_KEY_ESCAPE && ks.mods == 0u);

    assert(wsap_keystroke_parse("space", &ks));
    assert(ks.key_kind == WSAP_KEY_SPACE && ks.codepoint == ' ');

    assert(wsap_keystroke_parse("fn-f", &ks));
    assert(ks.key_kind == WSAP_KEY_CHAR && ks.codepoint == 'f' && ks.mods == WSAP_MOD_FN);

    wsap_keystroke chord[WSAP_KEYMAP_MAX_CHORD];
    size_t count = 0u;
    assert(wsap_chord_parse("ctrl-k ctrl-s", chord, &count));
    assert(count == 2u);
    wsap_binding_format_keys(chord, count, buf, sizeof(buf));
    assert(strcmp(buf, "ctrl-k ctrl-s") == 0);

    assert(wsap_chord_parse("g d", chord, &count));
    assert(count == 2u);
    assert(chord[0].codepoint == 'g' && chord[1].codepoint == 'd');
    assert(!wsap_chord_parse("a b c d e", chord, &count));
    assert(!wsap_keystroke_parse("unknownkeyname", &ks));
}

static bool dyn_flag(const char *name, void *user)
{
    (void)user;
    return strcmp(name, "dynamic_flag") == 0;
}

static const char *dyn_val(const char *key, void *user)
{
    (void)user;
    return strcmp(key, "dyn_k") == 0 ? "dyn_v" : NULL;
}

static void test_context_expressions(void)
{
    char err[128] = { 0 };
    const char *gp_flags[] = { "CallHierarchyPicker" };
    wsap_context_env gp_env = { .flags = gp_flags, .flag_count = 1u };
    const char *parent_flags[] = { "CommandPalette", "Picker", "Pane" };
    wsap_context_env parent_env = {
        .flags = parent_flags,
        .flag_count = 3u,
        .parent = &gp_env,
    };
    const char *leaf_flags[] = { "Editor", "not_editing" };
    wsap_ctx_kv leaf_kv[] = {
        { "mode", "full" },
        { "extension", "c" },
        { "os", "linux" },
        { "depth", "3" },
    };
    wsap_context_env leaf_env = {
        .flags = leaf_flags,
        .flag_count = 2u,
        .kv = leaf_kv,
        .kv_count = 4u,
        .parent = &parent_env,
        .has_flag = dyn_flag,
        .get_value = dyn_val,
    };

    wsap_context_expr *e1 = wsap_context_expr_parse("Editor && mode == full && os == linux", err, sizeof(err));
    assert(e1 != NULL);
    assert(wsap_context_expr_eval(e1, &leaf_env));
    wsap_context_expr_free(e1);

    wsap_context_expr *e2 = wsap_context_expr_parse("Editor && extension in [rs, c, h]", err, sizeof(err));
    assert(e2 != NULL);
    assert(wsap_context_expr_eval(e2, &leaf_env));
    wsap_context_expr_free(e2);

    wsap_context_expr *e3 = wsap_context_expr_parse("depth > 2 && depth < 10 && mode != inline", err, sizeof(err));
    assert(e3 != NULL);
    assert(wsap_context_expr_eval(e3, &leaf_env));
    wsap_context_expr_free(e3);

    wsap_context_expr *e4 = wsap_context_expr_parse("CommandPalette > Editor && !Terminal", err, sizeof(err));
    assert(e4 != NULL);
    assert(wsap_context_expr_eval(e4, &leaf_env));
    wsap_context_expr_free(e4);

    wsap_context_expr *e5 = wsap_context_expr_parse("!AcpThread > Editor && mode == full", err, sizeof(err));
    assert(e5 != NULL);
    assert(wsap_context_expr_eval(e5, &leaf_env));
    wsap_context_expr_free(e5);

    wsap_context_expr *e6 = wsap_context_expr_parse("GitPanel || (CommandPalette > Editor)", err, sizeof(err));
    assert(e6 != NULL);
    assert(wsap_context_expr_eval(e6, &leaf_env));
    wsap_context_expr_free(e6);

    wsap_context_expr *e7 = wsap_context_expr_parse("CallHierarchyPicker > Picker > Editor", err, sizeof(err));
    assert(e7 != NULL);
    assert(wsap_context_expr_eval(e7, &leaf_env));
    wsap_context_expr_free(e7);

    wsap_context_expr *e8 = wsap_context_expr_parse("!CommandPalette > Editor", err, sizeof(err));
    assert(e8 != NULL);
    assert(!wsap_context_expr_eval(e8, &leaf_env));
    wsap_context_expr_free(e8);

    wsap_context_expr *e9 = wsap_context_expr_parse("dynamic_flag && dyn_k == dyn_v", err, sizeof(err));
    assert(e9 != NULL);
    assert(wsap_context_expr_eval(e9, &leaf_env));
    wsap_context_expr_free(e9);

    wsap_context_expr *bad = wsap_context_expr_parse("Editor && (", err, sizeof(err));
    assert(bad == NULL && err[0] != '\0');
}

static void test_resolve_unbind_hints_and_save(void)
{
    const char *jsonc =
        "[\n"
        "  // Test keymap with comments and trailing commas\n"
        "  {\n"
        "    \"context\": \"Editor\",\n"
        "    \"bindings\": {\n"
        "      \"ctrl-s\": \"workspace::Save\",\n"
        "      \"ctrl-k ctrl-s\": [\"zed::OpenKeymap\", { \"from_test\": true }],\n"
        "      \"ctrl-k ctrl-o\": \"workspace::Open\",\n"
        "      \"ctrl-u\": \"editor::Undo\",\n"
        "    },\n"
        "  },\n"
        "  {\n"
        "    \"context\": \"Editor\",\n"
        "    \"bindings\": {\n"
        "      \"ctrl-s\": \"workspace::SaveAll\",\n"
        "      \"ctrl-u\": null,\n"
        "    },\n"
        "  },\n"
        "]\n";

    wsap_keymap *km = wsap_keymap_create();
    assert(km != NULL);
    char err[256] = { 0 };
    assert(wsap_keymap_load_memory(km, jsonc, strlen(jsonc), false, err, sizeof(err)));
    assert(wsap_keymap_parse_errors(km) == 0u);
    assert(wsap_keymap_unknown_count(km) == 0u);

    const char *flags[] = { "Editor" };
    wsap_context_env env = { .flags = flags, .flag_count = 1u };
    wsap_keystroke ks_s, ks_u, ks_k, ks_o;
    assert(wsap_keystroke_parse("ctrl-s", &ks_s));
    assert(wsap_keystroke_parse("ctrl-u", &ks_u));
    assert(wsap_keystroke_parse("ctrl-k", &ks_k));
    assert(wsap_keystroke_parse("ctrl-o", &ks_o));

    wsap_key_match match;
    assert(wsap_keymap_resolve(km, NULL, 0u, &ks_s, &env, &match, NULL, 0u, NULL) == WSAP_KEY_MATCH);
    assert(strcmp(match.action_name, "workspace::SaveAll") == 0);

    assert(wsap_keymap_resolve(km, NULL, 0u, &ks_u, &env, &match, NULL, 0u, NULL) == WSAP_KEY_NONE);

    wsap_key_hint hints[8];
    size_t hcount = 0u;
    assert(wsap_keymap_resolve(km, NULL, 0u, &ks_k, &env, &match, hints, 8u, &hcount) == WSAP_KEY_PENDING);
    assert(hcount == 2u);

    wsap_keystroke pending[1] = { ks_k };
    assert(wsap_keymap_resolve(km, pending, 1u, &ks_s, &env, &match, NULL, 0u, NULL) == WSAP_KEY_MATCH);
    assert(strcmp(match.action_name, "zed::OpenKeymap") == 0);
    assert(match.arg_json != NULL && strstr(match.arg_json, "from_test") != NULL);

    size_t conflicts[16];
    size_t ccount = wsap_keymap_find_conflicts(km, conflicts, 16u);
    assert(ccount == 2u);

    size_t filtered[16];
    assert(wsap_keymap_filter(km, "openkeymap", false, filtered, 16u) == 1u);
    assert(wsap_keymap_filter(km, NULL, true, filtered, 16u) == 2u);

    /* Unbinding both chord continuations clears the pending state. */
    assert(wsap_keymap_add_binding(km, "Editor", "ctrl-k ctrl-s", NULL, NULL, true, NULL));
    assert(wsap_keymap_add_binding(km, "Editor", "ctrl-k ctrl-o", NULL, NULL, true, NULL));
    assert(wsap_keymap_resolve(km, NULL, 0u, &ks_k, &env, &match, hints, 8u, &hcount) == WSAP_KEY_NONE);
    assert(wsap_keymap_remove_binding(km, wsap_keymap_count(km) - 1u));
    assert(wsap_keymap_remove_binding(km, wsap_keymap_count(km) - 1u));

    size_t added_idx = 0u;
    assert(wsap_keymap_add_binding(km, "Editor", "ctrl-alt-t", "terminal_panel::Toggle", "{\"focus\":true}", true, &added_idx));
    assert(wsap_keymap_edit_binding(km, added_idx, "Editor", "ctrl-alt-t", "workspace::NewTerminal", "{\"split\":false}"));

    const char *save_path = SCRATCH_ROOT "/config/wsap_editor/keymap.json";
    assert(wsap_keymap_save_user(km, save_path));

    wsap_keymap *reloaded = wsap_keymap_create();
    assert(wsap_keymap_load_file(reloaded, save_path, true, err, sizeof(err)));
    assert(wsap_keymap_count(reloaded) == 1u);
    const wsap_keybinding *rb = wsap_keymap_get(reloaded, 0u);
    assert(rb && rb->is_user && strcmp(rb->action_name, "workspace::NewTerminal") == 0);
    assert(rb->arg_json && strstr(rb->arg_json, "split") != NULL);
    assert(wsap_keymap_remove_binding(reloaded, 0u));
    assert(wsap_keymap_count(reloaded) == 0u);

    wsap_keymap_destroy(reloaded);
    wsap_keymap_destroy(km);
}

static void test_load_defaults(void)
{
    wsap_keymap *km = wsap_keymap_create();
    char err[256] = { 0 };
    assert(wsap_keymap_load_defaults(km, err, sizeof(err)));
    assert(wsap_keymap_parse_errors(km) == 0u);
    assert(wsap_keymap_unknown_count(km) == 0u);
    assert(wsap_keymap_count(km) > 300u);
    wsap_keymap_destroy(km);
}

int main(void)
{
    isolate_env();
    test_keystroke_parse_and_format();
    test_context_expressions();
    test_resolve_unbind_hints_and_save();
    test_load_defaults();
    printf("keymap_test: PASS\n");
    return 0;
}
