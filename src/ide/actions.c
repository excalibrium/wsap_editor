#include "ide/actions.h"

#include <string.h>

#include "ide/actions_table.inc"

static const size_t WSAP_ACTION_TOTAL =
    sizeof(WSAP_ACTION_TABLE) / sizeof(WSAP_ACTION_TABLE[0]);

const wsap_action_info *wsap_action_get(wsap_action_id id)
{
    if (id <= WSAP_ACT_NONE || id >= WSAP_ACT_COUNT) {
        return NULL;
    }
    return &WSAP_ACTION_TABLE[(size_t)(id - 1)];
}

wsap_action_id wsap_action_find(const char *name)
{
    if (!name || !name[0]) {
        return WSAP_ACT_NONE;
    }
    /* Table is sorted lexicographically by name. */
    size_t lo = 0u;
    size_t hi = WSAP_ACTION_TOTAL;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        int cmp = strcmp(WSAP_ACTION_TABLE[mid].name, name);
        if (cmp == 0) {
            return WSAP_ACTION_TABLE[mid].id;
        }
        if (cmp < 0) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    return WSAP_ACT_NONE;
}

bool wsap_action_is_excluded(const char *name)
{
    if (!name || !name[0]) {
        return false;
    }
    for (size_t i = 0u; WSAP_ACTION_EXCLUDED[i]; i++) {
        if (strcmp(WSAP_ACTION_EXCLUDED[i], name) == 0) {
            return true;
        }
    }
    return false;
}

size_t wsap_action_count(void)
{
    return WSAP_ACTION_TOTAL;
}

const wsap_action_info *wsap_action_all(void)
{
    return WSAP_ACTION_TABLE;
}

size_t wsap_action_excluded_count(void)
{
    return (sizeof(WSAP_ACTION_EXCLUDED) / sizeof(WSAP_ACTION_EXCLUDED[0])) - 1u;
}

const char *const *wsap_action_excluded_names(void)
{
    return WSAP_ACTION_EXCLUDED;
}
