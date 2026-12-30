#define _POSIX_C_SOURCE 200809L

#include "editor/undo.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* A very long typing run stops joining one group after this many edits. The
 * history then holds bounded memory for each group. */
#define EDITOR_UNDO_GROUP_MAX 1024

struct editor_change {
    uint64_t offset;
    char *insert;
    size_t insert_length;
    char *remove;
    size_t remove_length;
};

struct editor_group {
    struct editor_change *changes;
    int count;
    int capacity;
    enum editor_edit_kind kind;
    /* A break or a command stops the group from taking more edits. */
    bool closed;
};

struct editor_undo_node {
    struct editor_group group;
    int32_t parent_id;
    int32_t active_child;
    int32_t prev_parent_active_child;
    uint32_t depth;
    uint32_t child_count;
    uint64_t timestamp_ms;
    char label[64];
};

struct editor_undo {
    struct editor_undo_node *nodes;
    size_t count;
    size_t capacity;
    /* Active node ID matching the current document text (always >= 0, node 0 is root). */
    int32_t current;
    /* Node ID matching the saved file, or -1 when no history node matches it. */
    int32_t saved;
};

static uint64_t now_epoch_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) {
        return 0u;
    }
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void change_free(struct editor_change *change)
{
    free(change->insert);
    free(change->remove);
    *change = (struct editor_change){0};
}

static void group_free(struct editor_group *group)
{
    for (int i = 0; i < group->count; i++) {
        change_free(&group->changes[i]);
    }
    free(group->changes);
    *group = (struct editor_group){0};
}

static void node_free(struct editor_undo_node *node)
{
    group_free(&node->group);
    *node = (struct editor_undo_node){0};
}

static void format_preview(const char *src, size_t len, char out[28])
{
    size_t w = 0u;
    for (size_t i = 0u; i < len && w < 24u; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == '\n') {
            if (w + 2u > 24u) {
                break;
            }
            out[w++] = '\\';
            out[w++] = 'n';
        } else if (c == '\r') {
            continue;
        } else if (c == '\t') {
            out[w++] = ' ';
        } else if (c >= 0x20u && c < 0x7Fu) {
            out[w++] = (char)c;
        } else if (c >= 0x80u) {
            out[w++] = (char)c;
        } else {
            out[w++] = '?';
        }
    }
    while (w > 0u && ((unsigned char)out[w - 1u] & 0xC0u) == 0x80u) {
        w--;
    }
    if (w > 0u && (unsigned char)out[w - 1u] >= 0xC0u) {
        w--;
    }
    out[w] = '\0';
}

static void update_node_label(struct editor_undo_node *node)
{
    const struct editor_group *g = &node->group;
    if (g->count <= 0) {
        snprintf(node->label, sizeof(node->label), "Initial");
        return;
    }
    uint64_t total_ins = 0u;
    uint64_t total_rem = 0u;
    for (int i = 0; i < g->count; i++) {
        total_ins += g->changes[i].insert_length;
        total_rem += g->changes[i].remove_length;
    }
    if (g->kind == EDITOR_EDIT_TYPING && total_rem == 0u) {
        char preview[28];
        const struct editor_change *first = &g->changes[0];
        if (g->count == 1) {
            format_preview(first->insert, first->insert_length, preview);
            snprintf(node->label, sizeof(node->label), "Type \"%s\"", preview);
        } else {
            snprintf(node->label, sizeof(node->label), "Type %lluB",
                     (unsigned long long)total_ins);
        }
    } else if (g->kind == EDITOR_EDIT_DELETE && total_ins == 0u) {
        snprintf(node->label, sizeof(node->label), "Delete %lluB",
                 (unsigned long long)total_rem);
    } else if (total_ins > 0u && total_rem > 0u) {
        snprintf(node->label, sizeof(node->label), "Replace %lluB -> %lluB",
                 (unsigned long long)total_rem, (unsigned long long)total_ins);
    } else if (total_ins > 0u && g->count > 1) {
        snprintf(node->label, sizeof(node->label), "Insert %lluB",
                 (unsigned long long)total_ins);
    } else if (total_ins > 0u) {
        char preview[28];
        format_preview(g->changes[0].insert, g->changes[0].insert_length, preview);
        snprintf(node->label, sizeof(node->label), "Insert \"%s\"", preview);
    } else {
        snprintf(node->label, sizeof(node->label), "Delete %lluB",
                 (unsigned long long)total_rem);
    }
}

static bool change_copy(struct editor_change *change, uint64_t offset,
                        const char *remove, size_t remove_length,
                        const char *insert, size_t insert_length)
{
    if ((!insert && insert_length > 0) || (!remove && remove_length > 0)) {
        return false;
    }
    *change = (struct editor_change){ .offset = offset };
    if (insert_length > 0) {
        change->insert = malloc(insert_length);
        if (!change->insert) {
            return false;
        }
        memcpy(change->insert, insert, insert_length);
        change->insert_length = insert_length;
    }
    if (remove_length > 0) {
        change->remove = malloc(remove_length);
        if (!change->remove) {
            change_free(change);
            return false;
        }
        memcpy(change->remove, remove, remove_length);
        change->remove_length = remove_length;
    }
    return true;
}

static bool group_add(struct editor_group *group, uint64_t offset,
                      const char *remove, size_t remove_length,
                      const char *insert, size_t insert_length)
{
    if (group->count == group->capacity) {
        if (group->capacity > INT_MAX / 2) {
            return false;
        }
        int capacity = group->capacity ? group->capacity * 2 : 8;
        struct editor_change *grown =
            realloc(group->changes, (size_t)capacity * sizeof(*grown));
        if (!grown) {
            return false;
        }
        group->changes = grown;
        group->capacity = capacity;
    }
    struct editor_change *change = &group->changes[group->count];
    if (!change_copy(change, offset, remove, remove_length, insert, insert_length)) {
        return false;
    }
    group->count++;
    return true;
}

/* Moves the changes of more to the end of group. Changes neither on failure. */
static bool group_append(struct editor_group *group, struct editor_group *more)
{
    if (more->count > INT_MAX - group->count) return false;
    int count = group->count + more->count;
    if (count > group->capacity) {
        struct editor_change *grown = realloc(group->changes, (size_t)count * sizeof(*grown));
        if (!grown) return false;
        group->changes = grown;
        group->capacity = count;
    }
    memcpy(group->changes + group->count, more->changes, (size_t)more->count * sizeof(*more->changes));
    group->count = count;
    free(more->changes);
    *more = (struct editor_group){0};
    return true;
}

/* Returns true when an edit continues the run of `group`. */
static bool change_joins(const struct editor_group *group, enum editor_edit_kind kind,
                         uint64_t offset, uint64_t remove_length,
                         size_t insert_length)
{
    if (group->closed || group->count == 0) {
        return false;
    }
    const struct editor_change *last = &group->changes[group->count - 1];
    if (kind == EDITOR_EDIT_TYPING) {
        return insert_length > 0 && remove_length == 0 && last->remove_length == 0 &&
               last->insert_length > 0 &&
               offset == last->offset + last->insert_length;
    }
    if (kind == EDITOR_EDIT_DELETE) {
        return insert_length == 0 && last->insert_length == 0 && remove_length > 0 &&
               last->remove_length > 0 &&
               (offset + remove_length == last->offset || offset == last->offset);
    }
    return false;
}

static void init_root_node(struct editor_undo_node *root)
{
    *root = (struct editor_undo_node){
        .parent_id = -1,
        .active_child = -1,
        .prev_parent_active_child = -1,
        .depth = 0u,
        .child_count = 0u,
        .timestamp_ms = now_epoch_ms(),
    };
    snprintf(root->label, sizeof(root->label), "Initial");
}

/* On success the new branch owns the group's changes. */
static bool push_group(struct editor_undo *undo, struct editor_group group)
{
    if (undo->count >= (size_t)INT32_MAX) {
        return false;
    }
    if (undo->count == undo->capacity) {
        if (undo->capacity > SIZE_MAX / 2u / sizeof(*undo->nodes)) {
            return false;
        }
        size_t capacity = undo->capacity ? undo->capacity * 2u : 16u;
        struct editor_undo_node *grown =
            realloc(undo->nodes, capacity * sizeof(*grown));
        if (!grown) {
            return false;
        }
        undo->nodes = grown;
        undo->capacity = capacity;
    }
    int32_t parent_id = undo->current;
    int32_t new_id = (int32_t)undo->count;
    struct editor_undo_node *parent = &undo->nodes[parent_id];
    struct editor_undo_node *node = &undo->nodes[new_id];
    *node = (struct editor_undo_node){
        .group = group,
        .parent_id = parent_id,
        .active_child = -1,
        .prev_parent_active_child = parent->active_child,
        .depth = parent->depth + 1u,
        .child_count = 0u,
        .timestamp_ms = now_epoch_ms(),
    };
    update_node_label(node);
    parent->active_child = new_id;
    parent->child_count++;
    undo->count++;
    undo->current = new_id;
    return true;
}

static bool undo_record(struct editor_undo *undo, enum editor_edit_kind kind,
                        uint64_t offset, const char *remove, size_t remove_length,
                        const char *insert, size_t insert_length)
{
    if (undo->current > 0 && undo->current != undo->saved) {
        struct editor_undo_node *cur = &undo->nodes[undo->current];
        /* Never coalesce into a node that already has child branches or is saved. */
        if (cur->child_count == 0u && cur->group.kind == kind &&
            cur->group.count < EDITOR_UNDO_GROUP_MAX &&
            change_joins(&cur->group, kind, offset, remove_length, insert_length)) {
            if (!group_add(&cur->group, offset, remove, remove_length, insert, insert_length)) {
                return false;
            }
            cur->timestamp_ms = now_epoch_ms();
            update_node_label(cur);
            return true;
        }
    }
    struct editor_group group = { .kind = kind };
    if (!group_add(&group, offset, remove, remove_length, insert, insert_length) ||
        !push_group(undo, group)) {
        group_free(&group);
        return false;
    }
    return true;
}

/* Removes the change that the last `undo_record` added when text mutation fails. */
static void undo_forget(struct editor_undo *undo)
{
    if (undo->current <= 0) {
        return;
    }
    struct editor_undo_node *node = &undo->nodes[undo->current];
    if (node->group.count == 0) {
        return;
    }
    change_free(&node->group.changes[--node->group.count]);
    if (node->group.count == 0 && node->child_count == 0u &&
        (size_t)undo->current + 1u == undo->count) {
        int32_t parent_id = node->parent_id;
        int32_t prev_active = node->prev_parent_active_child;
        node_free(node);
        undo->count--;
        if (parent_id >= 0) {
            struct editor_undo_node *parent = &undo->nodes[parent_id];
            parent->active_child = prev_active;
            if (parent->child_count > 0u) {
                parent->child_count--;
            }
        }
        undo->current = parent_id >= 0 ? parent_id : 0;
    } else {
        update_node_label(node);
    }
}

struct editor_undo *editor_undo_create(void)
{
    struct editor_undo *undo = calloc(1u, sizeof(*undo));
    if (!undo) {
        return NULL;
    }
    undo->nodes = calloc(16u, sizeof(*undo->nodes));
    if (!undo->nodes) {
        free(undo);
        return NULL;
    }
    undo->capacity = 16u;
    undo->count = 1u;
    undo->current = 0;
    undo->saved = 0;
    init_root_node(&undo->nodes[0]);
    return undo;
}

void editor_undo_destroy(struct editor_undo *undo)
{
    if (!undo) {
        return;
    }
    for (size_t i = 0u; i < undo->count; i++) {
        node_free(&undo->nodes[i]);
    }
    free(undo->nodes);
    free(undo);
}

void editor_undo_clear(struct editor_undo *undo)
{
    if (!undo) {
        return;
    }
    for (size_t i = 1u; i < undo->count; i++) {
        node_free(&undo->nodes[i]);
    }
    group_free(&undo->nodes[0].group);
    init_root_node(&undo->nodes[0]);
    undo->count = 1u;
    undo->current = 0;
    undo->saved = 0;
}

bool editor_undo_replace(struct editor_undo *undo, struct editor_text *text,
                         enum editor_edit_kind kind, uint64_t offset,
                         uint64_t remove, const char *insert,
                         size_t insert_length)
{
    if (!undo || !text) {
        return false;
    }
    uint64_t total = editor_text_length(text);
    if (offset > total || remove > total - offset) {
        return false;
    }
    if (remove == 0 && insert_length == 0) {
        return true;
    }
    if ((!insert && insert_length > 0) || remove > SIZE_MAX) {
        return false;
    }
    char *removed = NULL;
    if (remove > 0) {
        removed = malloc((size_t)remove);
        if (!removed) {
            return false;
        }
        editor_text_copy(text, offset, remove, removed);
    }
    if (!undo_record(undo, kind, offset, removed, (size_t)remove, insert,
                     insert_length)) {
        free(removed);
        return false;
    }
    free(removed);
    if (!editor_text_replace(text, offset, remove, insert, insert_length)) {
        undo_forget(undo);
        return false;
    }
    return true;
}

/* Reports the text range that `group` covers after an undo or a redo. Each
 * change has an offset in the text that the change before it leaves. */
static struct editor_edit_range group_range(const struct editor_group *group,
                                            bool undo)
{
    uint64_t start = 0, end = 0;
    for (int i = 0; i < group->count; i++) {
        const struct editor_change *change = &group->changes[undo ? group->count - 1 - i : i];
        uint64_t remove = undo ? change->insert_length : change->remove_length;
        uint64_t insert = undo ? change->remove_length : change->insert_length;
        uint64_t last = change->offset + remove;
        if (!i || change->offset < start) start = change->offset;
        if (!i || last > end) end = last;
        end = end - remove + insert;
    }
    return (struct editor_edit_range){ .offset = start, .length = end - start };
}

static bool apply_group_undo(const struct editor_group *group, struct editor_text *text)
{
    for (int i = group->count - 1; i >= 0; i--) {
        const struct editor_change *change = &group->changes[i];
        if (!editor_text_replace(text, change->offset, change->insert_length,
                                 change->remove, change->remove_length)) {
            for (int j = i + 1; j < group->count; j++) {
                const struct editor_change *redo = &group->changes[j];
                (void)editor_text_replace(text, redo->offset, redo->remove_length,
                                          redo->insert, redo->insert_length);
            }
            return false;
        }
    }
    return true;
}

static bool apply_group_redo(const struct editor_group *group, struct editor_text *text)
{
    for (int i = 0; i < group->count; i++) {
        const struct editor_change *change = &group->changes[i];
        if (!editor_text_replace(text, change->offset, change->remove_length,
                                 change->insert, change->insert_length)) {
            for (int j = i - 1; j >= 0; j--) {
                const struct editor_change *un = &group->changes[j];
                (void)editor_text_replace(text, un->offset, un->insert_length,
                                          un->remove, un->remove_length);
            }
            return false;
        }
    }
    return true;
}

bool editor_undo_replace_many(struct editor_undo *undo, struct editor_text *text,
                             const struct editor_replacement *items, size_t count)
{
    if (!undo || !text || !items || !count || count > INT_MAX) return false;
    uint64_t total = editor_text_length(text);
    uint64_t limit = total;
    struct editor_group group = {
        .kind = EDITOR_EDIT_COMMAND, .closed = true, .capacity = (int)count,
        .changes = calloc(count, sizeof(struct editor_change)),
    };
    if (!group.changes) return false;
    for (size_t i = count; i > 0; --i) {
        const struct editor_replacement *item = &items[i - 1];
        if (item->offset > limit || item->remove > limit - item->offset ||
            item->remove > SIZE_MAX || (!item->remove && !item->length) ||
            item->length > UINT64_MAX - (total - item->remove) ||
            !group_add(&group, item->offset, NULL, 0, item->bytes, item->length)) {
            group_free(&group);
            return false;
        }
        if (item->remove) {
            struct editor_change *change = &group.changes[group.count - 1];
            change->remove = malloc((size_t)item->remove);
            if (!change->remove ||
                editor_text_copy(text, item->offset, item->remove, change->remove) != item->remove) {
                group_free(&group);
                return false;
            }
            change->remove_length = (size_t)item->remove;
        }
        limit = item->offset;
        total = total - item->remove + item->length;
    }
    if (apply_group_redo(&group, text)) {
        if (push_group(undo, group)) return true;
        (void)apply_group_undo(&group, text);
    }
    group_free(&group);
    return false;
}

bool editor_undo_undo(struct editor_undo *undo, struct editor_text *text,
                      struct editor_edit_range *range)
{
    if (!undo || !text || undo->current <= 0) {
        return false;
    }
    struct editor_undo_node *node = &undo->nodes[undo->current];
    struct editor_edit_range changed = group_range(&node->group, true);
    if (!apply_group_undo(&node->group, text)) {
        return false;
    }
    undo->current = node->parent_id >= 0 ? node->parent_id : 0;
    if (range) {
        *range = changed;
    }
    return true;
}

bool editor_undo_redo(struct editor_undo *undo, struct editor_text *text,
                      struct editor_edit_range *range)
{
    if (!undo || !text) {
        return false;
    }
    int32_t next_id = undo->nodes[undo->current].active_child;
    if (next_id < 0 || (size_t)next_id >= undo->count) {
        return false;
    }
    struct editor_undo_node *next = &undo->nodes[next_id];
    struct editor_edit_range changed = group_range(&next->group, false);
    if (!apply_group_redo(&next->group, text)) {
        return false;
    }
    undo->current = next_id;
    if (range) {
        *range = changed;
    }
    return true;
}

void editor_undo_break(struct editor_undo *undo)
{
    if (!undo || undo->current <= 0) {
        return;
    }
    undo->nodes[undo->current].group.closed = true;
}

size_t editor_undo_mark(struct editor_undo *undo)
{
    editor_undo_break(undo);
    return undo ? undo->count : 0u;
}

void editor_undo_join(struct editor_undo *undo, size_t mark)
{
    if (!undo) return;
    editor_undo_break(undo);
    if (undo->saved >= 0 && undo->saved < undo->current && (size_t)undo->saved >= mark)
        mark = (size_t)undo->saved + 1u;
    size_t last = (size_t)undo->current;
    if (!mark || last + 1u != undo->count) return;
    for (size_t i = mark + 1u; i <= last; ++i)
        if (undo->nodes[i].parent_id != (int32_t)i - 1) return;
    while (last > mark) {
        struct editor_undo_node *node = &undo->nodes[last], *before = node - 1;
        if (!group_append(&before->group, &node->group)) return;
        before->group.kind = EDITOR_EDIT_COMMAND;
        before->group.closed = true;
        before->active_child = -1;
        before->child_count = 0u;
        update_node_label(before);
        undo->count = last--;
        undo->current = (int32_t)last;
        if (undo->saved == (int32_t)last + 1) undo->saved = (int32_t)last;
    }
}

bool editor_undo_can_undo(const struct editor_undo *undo)
{
    return undo && undo->current > 0;
}

bool editor_undo_can_redo(const struct editor_undo *undo)
{
    if (!undo) {
        return false;
    }
    int32_t next = undo->nodes[undo->current].active_child;
    return next >= 0 && (size_t)next < undo->count;
}

void editor_undo_mark_saved(struct editor_undo *undo)
{
    if (undo) {
        undo->saved = undo->current;
    }
}

void editor_undo_mark_modified(struct editor_undo *undo)
{
    if (undo) {
        undo->saved = -1;
    }
}

bool editor_undo_modified(const struct editor_undo *undo)
{
    return undo && (undo->saved < 0 || undo->saved != undo->current);
}

size_t editor_undo_node_count(const struct editor_undo *undo)
{
    return undo ? undo->count : 0u;
}

uint32_t editor_undo_current_node(const struct editor_undo *undo)
{
    return undo ? (uint32_t)undo->current : 0u;
}

static bool node_on_active_path(const struct editor_undo *undo, uint32_t node_id)
{
    int32_t id = (int32_t)node_id;
    int32_t cur = undo->current;
    uint32_t target_depth = undo->nodes[id].depth;
    uint32_t cur_depth = undo->nodes[cur].depth;
    if (target_depth <= cur_depth) {
        while (cur >= 0 && undo->nodes[cur].depth > target_depth) {
            cur = undo->nodes[cur].parent_id;
        }
        return cur == id;
    }
    while (cur >= 0 && undo->nodes[cur].depth < target_depth) {
        cur = undo->nodes[cur].active_child;
    }
    return cur == id;
}

bool editor_undo_get_node(const struct editor_undo *undo, uint32_t node_id,
                          struct editor_undo_node_info *out)
{
    if (!undo || !out || (size_t)node_id >= undo->count) {
        return false;
    }
    const struct editor_undo_node *node = &undo->nodes[node_id];
    *out = (struct editor_undo_node_info){
        .id = node_id,
        .parent_id = node->parent_id,
        .depth = node->depth,
        .child_count = node->child_count,
        .on_active_path = node_on_active_path(undo, node_id),
        .is_current = (int32_t)node_id == undo->current,
        .timestamp_ms = node->timestamp_ms,
    };
    snprintf(out->label, sizeof(out->label), "%s", node->label);
    return true;
}

bool editor_undo_jump_to(struct editor_undo *undo, struct editor_text *text,
                         uint32_t target_id, struct editor_edit_range *range)
{
    if (!undo || !text || (size_t)target_id >= undo->count) {
        return false;
    }
    if ((int32_t)target_id == undo->current) {
        if (range) {
            *range = (struct editor_edit_range){0};
        }
        return true;
    }

    int32_t a = undo->current;
    int32_t b = (int32_t)target_id;
    while (undo->nodes[a].depth > undo->nodes[b].depth) {
        a = undo->nodes[a].parent_id;
    }
    while (undo->nodes[b].depth > undo->nodes[a].depth) {
        b = undo->nodes[b].parent_id;
    }
    while (a != b) {
        a = undo->nodes[a].parent_id;
        b = undo->nodes[b].parent_id;
    }
    int32_t lca = a;

    size_t up_len = (size_t)(undo->nodes[undo->current].depth - undo->nodes[lca].depth);
    size_t down_len = (size_t)(undo->nodes[target_id].depth - undo->nodes[lca].depth);
    int32_t *up_ids = up_len > 0u ? malloc(up_len * sizeof(*up_ids)) : NULL;
    int32_t *down_ids = down_len > 0u ? malloc(down_len * sizeof(*down_ids)) : NULL;
    if ((up_len > 0u && !up_ids) || (down_len > 0u && !down_ids)) {
        free(up_ids);
        free(down_ids);
        return false;
    }

    int32_t walk = undo->current;
    for (size_t i = 0u; i < up_len; i++) {
        up_ids[i] = walk;
        walk = undo->nodes[walk].parent_id;
    }
    walk = (int32_t)target_id;
    for (size_t i = down_len; i > 0u; i--) {
        down_ids[i - 1u] = walk;
        walk = undo->nodes[walk].parent_id;
    }

    struct editor_edit_range last_range = {0};
    size_t undone = 0u;
    for (size_t i = 0u; i < up_len; i++) {
        const struct editor_group *g = &undo->nodes[up_ids[i]].group;
        if (!apply_group_undo(g, text)) {
            for (size_t k = undone; k > 0u; k--) {
                (void)apply_group_redo(&undo->nodes[up_ids[k - 1u]].group, text);
            }
            free(up_ids);
            free(down_ids);
            return false;
        }
        last_range = group_range(g, true);
        undone++;
    }

    size_t redone = 0u;
    for (size_t i = 0u; i < down_len; i++) {
        const struct editor_group *g = &undo->nodes[down_ids[i]].group;
        if (!apply_group_redo(g, text)) {
            for (size_t k = redone; k > 0u; k--) {
                (void)apply_group_undo(&undo->nodes[down_ids[k - 1u]].group, text);
            }
            for (size_t k = up_len; k > 0u; k--) {
                (void)apply_group_redo(&undo->nodes[up_ids[k - 1u]].group, text);
            }
            free(up_ids);
            free(down_ids);
            return false;
        }
        last_range = group_range(g, false);
        redone++;
    }

    for (size_t i = 0u; i < down_len; i++) {
        int32_t child = down_ids[i];
        int32_t parent = undo->nodes[child].parent_id;
        if (parent >= 0) {
            undo->nodes[parent].active_child = child;
        }
    }
    undo->current = (int32_t)target_id;
    free(up_ids);
    free(down_ids);
    if (range) {
        *range = last_range;
    }
    return true;
}
