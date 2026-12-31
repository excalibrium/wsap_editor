#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "ide/actions.h"
#include "ide/keymap.h"
#include "../test_support.h"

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

static void test_resolve_unbind_hints_and_save(const char *root)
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

    char save_path[PATH_MAX];
    test_path_join(save_path, sizeof(save_path), root,
                   "config/wsap_editor/keymap.json");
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

static wsap_keymap *make_override_defaults(void)
{
    wsap_keymap *km = wsap_keymap_create();
    assert(km);
    assert(wsap_keymap_add_binding(km, "Editor", "ctrl-a", "editor::Copy", NULL, false, NULL));
    assert(wsap_keymap_add_binding(km, "Editor", "ctrl-b", "editor::Paste", NULL, false, NULL));
    assert(wsap_keymap_add_binding(km, "Editor", "ctrl-c", "workspace::Save",
                                   "{\"name\":\"value\"}", false, NULL));
    return km;
}

static void check_user_overrides(wsap_keymap *km)
{
    const char *flags[] = { "Editor" };
    wsap_context_env env = { .flags = flags, .flag_count = 1 };
    const char *keys[] = { "ctrl-a", "ctrl-b", "ctrl-c", "ctrl-d", "ctrl-f" };
    const char *actions[] = { NULL, "editor::Cut", NULL, "workspace::Save", "editor::Paste" };
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        wsap_keystroke stroke;
        wsap_key_match match;
        assert(wsap_keystroke_parse(keys[i], &stroke));
        wsap_key_match_result result = wsap_keymap_resolve(km, NULL, 0, &stroke, &env, &match, NULL, 0, NULL);
        if (actions[i]) {
            assert(result == WSAP_KEY_MATCH && !strcmp(match.action_name, actions[i]));
            if (i == 3) assert(match.arg_json && strstr(match.arg_json, "value"));
        } else {
            assert(result == WSAP_KEY_NONE);
        }
    }
    assert(wsap_keymap_filter(km, "ctrl-b", false, NULL, 0) == 1);
    assert(wsap_keymap_filter(km, "ctrl-b", true, NULL, 0) == 0);
}

static void test_user_overrides(const char *root)
{
    wsap_keymap *km = make_override_defaults();
    size_t target;
    assert(wsap_keymap_update_user_binding(km, 0, NULL, NULL, NULL, &target));
    assert(wsap_keymap_get(km, target)->is_unbind);
    assert(wsap_keymap_update_user_binding(km, 1, "Editor", "ctrl-b", "editor::Cut", &target));
    assert(wsap_keymap_get(km, target)->is_user);
    size_t count = wsap_keymap_count(km);
    assert(!wsap_keymap_add_binding(km, NULL, "ctrl-a", "editor::Cop", NULL, true, NULL));
    assert(!wsap_keymap_edit_binding(km, target, NULL, "ctrl-a", "editor::Cop", NULL));
    assert(!strcmp(wsap_keymap_get(km, target)->action_name, "editor::Cut"));
    assert(!wsap_keymap_update_user_binding(km, 2, "(", "ctrl-d", "workspace::Save", NULL));
    assert(wsap_keymap_count(km) == count);
    assert(wsap_keymap_update_user_binding(km, 2, "Editor", "ctrl-d", "workspace::Save", &target));
    assert(wsap_keymap_get(km, target)->arg_json);

    /* Reordering nonadjacent context groups would change the last matching action. */
    assert(wsap_keymap_add_binding(km, "Editor", "ctrl-f", "editor::Undo", NULL, true, NULL));
    assert(wsap_keymap_add_binding(km, NULL, "ctrl-f", "editor::Redo", NULL, true, NULL));
    assert(wsap_keymap_add_binding(km, "Editor", "ctrl-f", "editor::Cut", NULL, true, NULL));
    assert(wsap_keymap_add_binding(km, "Editor", "ctrl-f", "editor::Paste", NULL, true, NULL));
    check_user_overrides(km);
    char path[PATH_MAX];
    test_path_join(path, sizeof(path), root, "overrides.json");
    assert(wsap_keymap_save_user(km, path));
    wsap_keymap_destroy(km);
    km = make_override_defaults();
    assert(wsap_keymap_load_file(km, path, true, NULL, 0));
    check_user_overrides(km);
    assert(wsap_keymap_update_user_binding(km, 3, NULL, NULL, NULL, &target));
    assert(target == SIZE_MAX);
    assert(wsap_keymap_filter(km, "editor::Copy", false, NULL, 0) == 1);
    wsap_keymap_destroy(km);
}

static void test_move_default_context(const char *root)
{
    wsap_keymap *km = make_override_defaults();
    const char *flags[] = { "Editor" };
    wsap_context_env editor = { .flags = flags, .flag_count = 1 };
    wsap_keystroke stroke;
    assert(wsap_keystroke_parse("ctrl-a", &stroke));
    size_t target;
    assert(wsap_keymap_update_user_binding(km, 0, NULL, "ctrl-a", "editor::Cut", &target));
    char path[PATH_MAX];
    test_path_join(path, sizeof(path), root, "moved.json");
    for (int i = 0; i < 2; ++i) {
        wsap_key_match match;
        assert(wsap_keymap_resolve(km, NULL, 0, &stroke, &editor, &match, NULL, 0, NULL) == WSAP_KEY_MATCH);
        assert(match.action_id == WSAP_ACT_EDITOR_CUT && match.binding_index == target);
        assert(wsap_keymap_resolve(km, NULL, 0, &stroke, NULL, &match, NULL, 0, NULL) == WSAP_KEY_MATCH);
        assert(match.action_id == WSAP_ACT_EDITOR_CUT);
        if (i == 0) {
            assert(wsap_keymap_save_user(km, path));
            wsap_keymap_destroy(km);
            km = make_override_defaults();
            assert(wsap_keymap_load_file(km, path, true, NULL, 0));
        }
    }
    wsap_keymap_destroy(km);
}

static void test_context_lifetime(void)
{
    const char *src =
        "[{\"context\":\"Editor && !Menu\",\"bindings\":{"
        "\"ctrl-a\":\"editor::Copy\",\"ctrl-b\":[\"editor::Cut\",{\"line\":true}],"
        "\"ctrl-c\":\"editor::Paste\"}},{\"bindings\":{\"ctrl-d\":\"editor::Undo\"}}]";
    wsap_keymap *km = wsap_keymap_create();
    assert(km && wsap_keymap_load_memory(km, src, strlen(src), true, NULL, 0));
    assert(wsap_keymap_count(km) == 4);
    assert(wsap_keymap_remove_binding(km, 0));
    const wsap_keybinding *b = wsap_keymap_get(km, 0);
    assert(b && !strcmp(b->context, "Editor && !Menu"));
    assert(wsap_keymap_edit_binding(km, 0, b->context, "ctrl-s", b->action_name, b->arg_json));
    const char *flags[] = { "Editor", "Menu" };
    wsap_context_env env = { .flags = flags, .flag_count = 1 };
    wsap_key_match m;
    wsap_keystroke ks;
    assert(wsap_keystroke_parse("ctrl-s", &ks));
    assert(wsap_keymap_resolve(km, NULL, 0, &ks, &env, &m, NULL, 0, NULL) == WSAP_KEY_MATCH);
    assert(!strcmp(m.arg_json, "{\"line\":true}"));
    assert(!strcmp(m.action_name, "editor::Cut"));
    assert(wsap_keymap_remove_binding(km, 0));
    assert(wsap_keystroke_parse("ctrl-c", &ks));
    assert(wsap_keymap_resolve(km, NULL, 0, &ks, &env, &m, NULL, 0, NULL) == WSAP_KEY_MATCH);
    assert(!strcmp(m.context, "Editor && !Menu"));
    env.flag_count = 2;
    assert(wsap_keymap_resolve(km, NULL, 0, &ks, &env, &m, NULL, 0, NULL) == WSAP_KEY_NONE);
    assert(wsap_keystroke_parse("ctrl-d", &ks));
    assert(wsap_keymap_resolve(km, NULL, 0, &ks, &env, &m, NULL, 0, NULL) == WSAP_KEY_MATCH);
    assert(!m.context);
    wsap_keymap_destroy(km);
}

static bool count_lookup(const char *flag, void *user)
{
    ++*(unsigned *)user;
    return !strcmp(flag, "Editor");
}

static void test_chord_index(void)
{
    wsap_keymap *km = wsap_keymap_create();
    assert(km);
    unsigned lookups = 0;
    wsap_context_env env = { .has_flag = count_lookup, .user = &lookups };
    wsap_keystroke prefix, next;
    assert(wsap_keystroke_parse("ctrl-k", &prefix));
    assert(wsap_keystroke_parse("backspace", &next));
    for (size_t i = 0; i < 140; ++i) {
        char keys[32];
        snprintf(keys, sizeof(keys), "ctrl-k %c %c", (char)('a' + i / 10), (char)('0' + i % 10));
        assert(wsap_keymap_add_binding(km, "Editor", keys, "editor::Copy", NULL, false, NULL));
    }
    wsap_key_hint hints[20];
    wsap_key_match match;
    size_t count;
    assert(wsap_keymap_resolve(km, NULL, 0, &next, &env, NULL, NULL, 0, NULL) == WSAP_KEY_NONE);
    assert(lookups == 0);
    assert(wsap_keymap_resolve(km, NULL, 0, &prefix, &env, NULL, hints, 20, &count) == WSAP_KEY_PENDING);
    assert(count == 14);
    for (size_t i = 0; i < count; ++i) {
        assert(hints[i].is_prefix && hints[i].next_stroke.codepoint == 'a' + i);
        assert(hints[i].action_id == WSAP_ACT_EDITOR_COPY);
    }

    assert(wsap_keymap_update_user_binding(km, 0, "Editor", "backspace", "editor::Cut", NULL));
    assert(wsap_keymap_resolve(km, NULL, 0, &next, &env, &match, NULL, 0, NULL) == WSAP_KEY_MATCH);
    assert(match.action_id == WSAP_ACT_EDITOR_CUT);
    assert(wsap_keymap_edit_binding(km, 1, NULL, "ctrl-k a 1", "editor::Paste", NULL));
    assert(wsap_keymap_resolve(km, NULL, 0, &prefix, &env, NULL, hints, 1, &count) == WSAP_KEY_PENDING);
    assert(count == 1 && hints[0].action_id == WSAP_ACT_EDITOR_PASTE);
    assert(wsap_keymap_remove_binding(km, 1));
    assert(wsap_keymap_resolve(km, NULL, 0, &prefix, &env, NULL, hints, 1, &count) == WSAP_KEY_PENDING);
    assert(count == 1 && hints[0].action_id == WSAP_ACT_EDITOR_COPY);
    assert(wsap_keymap_add_binding(km, NULL, "ctrl-k", "editor::Cut", NULL, true, NULL));
    assert(wsap_keymap_resolve(km, NULL, 0, &prefix, &env, &match, hints, 1, &count) == WSAP_KEY_MATCH);
    assert(count == 0 && match.action_id == WSAP_ACT_EDITOR_CUT);
    wsap_keymap_destroy(km);
}

static const char *resolve_name(const wsap_keymap *km, const char *key, const wsap_context_env *env)
{
    wsap_keystroke stroke;
    wsap_key_match match;
    assert(wsap_keystroke_parse(key, &stroke));
    return wsap_keymap_resolve(km, NULL, 0, &stroke, env, &match, NULL, 0, NULL) == WSAP_KEY_MATCH
        ? match.action_name : "";
}

/* A built-in shortcut of the pane yields to one of the focused view, whichever loads last. */
static void test_enclosing_scope(void)
{
    static const char bindings[] =
        "[{ \"context\": \"Editor && mode == full\", \"bindings\": { \"ctrl-a\": \"editor::Copy\" } },"
        " { \"bindings\": { \"ctrl-b\": \"editor::Copy\" } },"
        " { \"context\": \"Pane\", \"bindings\": {"
        "   \"ctrl-a\": \"editor::Cut\", \"ctrl-b\": \"editor::Cut\", \"ctrl-c\": \"editor::Cut\" } }]";
    wsap_keymap *km = wsap_keymap_create();
    assert(km && wsap_keymap_load_memory(km, bindings, sizeof(bindings) - 1, false, NULL, 0));
    const char *flags[] = { "Pane", "Editor", "Workspace" };
    const wsap_ctx_kv mode = { "mode", "full" };
    wsap_context_env env = {
        .flags = flags, .flag_count = 3, .kv = &mode, .kv_count = 1, .enclosing_flag = "Pane",
    };
    assert(!strcmp(resolve_name(km, "ctrl-a", &env), "editor::Copy"));
    assert(!strcmp(resolve_name(km, "ctrl-b", &env), "editor::Cut"));
    assert(!strcmp(resolve_name(km, "ctrl-c", &env), "editor::Cut"));
    assert(wsap_keymap_add_binding(km, "Pane", "ctrl-a", "editor::Paste", NULL, true, NULL));
    assert(!strcmp(resolve_name(km, "ctrl-a", &env), "editor::Paste"));
    wsap_keymap_destroy(km);

    km = wsap_keymap_create();
    assert(km && wsap_keymap_load_defaults(km, NULL, 0));
#ifdef __APPLE__
    assert(!strcmp(resolve_name(km, "cmd-f", &env), "buffer_search::Deploy"));
    assert(!strcmp(resolve_name(km, "cmd-shift-enter", &env), "editor::NewlineAbove"));
#else
    assert(!strcmp(resolve_name(km, "ctrl-f", &env), "buffer_search::Deploy"));
    assert(!strcmp(resolve_name(km, "ctrl-shift-enter", &env), "editor::NewlineAbove"));
#endif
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

static void test_deep_context_depth_limit(void)
{
    char deep[256];
    size_t pos = 0u;
    for (int i = 0; i < 80; i++) deep[pos++] = '(';
    memcpy(deep + pos, "Editor", 6u);
    pos += 6u;
    for (int i = 0; i < 80; i++) deep[pos++] = ')';
    deep[pos] = '\0';
    char err[128] = { 0 };
    assert(wsap_context_expr_parse(deep, err, sizeof(err)) == NULL);
}

static void test_utf8_and_expr_edges(const char *root)
{
    wsap_keystroke ks;
    /* Malformed UTF-8 sequences must be rejected. */
    assert(!wsap_keystroke_parse("\xC3", &ks));
    assert(!wsap_keystroke_parse("\xC3\x28", &ks));
    assert(!wsap_keystroke_parse("\xC0\xAF", &ks));
    assert(!wsap_keystroke_parse("\xE0\x80\xAF", &ks));
    assert(!wsap_keystroke_parse("\xED\xA0\x80", &ks));
    assert(!wsap_keystroke_parse("\xF4\x90\x80\x80", &ks));
    assert(wsap_keystroke_parse("\xC3\xA9", &ks) && ks.codepoint == 0xE9u);
    assert(wsap_keystroke_parse("F1", &ks) && ks.key_kind == WSAP_KEY_F1);
    assert(wsap_keystroke_parse("F24", &ks) && ks.key_kind == WSAP_KEY_F24);
    assert(!wsap_keystroke_parse("F0", &ks));
    assert(!wsap_keystroke_parse("F25", &ks));

    char buf[4];
    assert(wsap_keystroke_format(&ks, buf, sizeof(buf)) > 0u);
    assert(wsap_keystroke_format(NULL, buf, sizeof(buf)) == 0u);

    /* Context parser errors and numeric/NaN comparisons. */
    char err[128] = {0};
    assert(wsap_context_expr_parse("a == \"unterminated", err, sizeof(err)) == NULL);
    assert(wsap_context_expr_parse("a ) b", err, sizeof(err)) == NULL);
    wsap_context_expr *e = wsap_context_expr_parse("x in []", err, sizeof(err));
    assert(e != NULL);
    wsap_context_expr_free(e);
    e = wsap_context_expr_parse("x in \"sub\"", err, sizeof(err));
    assert(e != NULL);
    wsap_ctx_kv kv = { .key = "x", .value = "ub" };
    wsap_context_env env = { .kv = &kv, .kv_count = 1u };
    assert(wsap_context_expr_eval(e, &env));
    wsap_context_expr_free(e);

    e = wsap_context_expr_parse("x == \"a\\\"b\"", err, sizeof(err));
    assert(e != NULL);
    kv.value = "a\"b";
    assert(wsap_context_expr_eval(e, &env));
    wsap_context_expr_free(e);

    e = wsap_context_expr_parse("n > -5", err, sizeof(err));
    assert(e != NULL);
    kv.key = "n";
    kv.value = "-2";
    assert(wsap_context_expr_eval(e, &env));
    kv.value = "NaN";
    /* NaN must not compare equal to a numeric threshold; strcmp("NaN", "-5") > 0. */
    wsap_context_expr_free(e);

    e = wsap_context_expr_parse("n == 1", err, sizeof(err));
    assert(e != NULL);
    kv.value = "NaN";
    assert(!wsap_context_expr_eval(e, &env));
    wsap_context_expr_free(e);

    /* load_memory unknown action, excluded entry, and duplicate save groups with arg_json. */
    wsap_keymap *km = wsap_keymap_create();
    assert(km != NULL);
    const char *json =
        "[{\"context\":\"Editor\",\"bindings\":{"
        "\"ctrl-k\":[\"editor::MoveLeft\",{\"by\":\"line\"}],"
        "\"ctrl-j\":\"nonexistent::Action\""
        "}}]";
    assert(wsap_keymap_load_memory(km, json, strlen(json), true, err, sizeof(err)));
    assert(wsap_keymap_unknown_count(km) == 1u);
    assert(strcmp(wsap_keymap_unknown_name(km, 0u), "nonexistent::Action") == 0);
    assert(wsap_keymap_unknown_name(km, 99u) == NULL);
    assert(wsap_keymap_get(km, 99u) == NULL);
    assert(wsap_keymap_add_binding(km, "Editor", "ctrl-k", "editor::MoveRight", NULL, true, NULL));
    char saved[PATH_MAX];
    test_path_join(saved, sizeof(saved), root, "dup-keymap.json");
    assert(wsap_keymap_save_user(km, saved));
    assert(!wsap_keymap_load_memory(km, "{bad", 4u, true, err, sizeof(err)));
    wsap_keymap_destroy(km);
}

int main(void)
{
    char root[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "keymap");
    test_env_isolate(root);
    test_keystroke_parse_and_format();
    test_context_expressions();
    test_deep_context_depth_limit();
    test_resolve_unbind_hints_and_save(root);
    test_user_overrides(root);
    test_move_default_context(root);
    test_context_lifetime();
    test_chord_index();
    test_load_defaults();
    test_enclosing_scope();
    test_utf8_and_expr_edges(root);
    test_temp_dir_remove(root);
    printf("keymap_test: PASS\n");
    return 0;
}
