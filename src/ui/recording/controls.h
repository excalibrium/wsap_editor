#ifndef WSAP_UI_RECORDING_CONTROLS_H
#define WSAP_UI_RECORDING_CONTROLS_H

#include "ui/workspace.h"

/* Returns true from a successful start until the editor saves or discards the recording. */
bool wsap_recording_pending(const wsap_ide *ide);

/* Leaves unrelated actions enabled. A save in progress disables all recording commands. */
static inline bool wsap_recording_action_enabled(const wsap_ide *ide, wsap_action_id action)
{
    switch (action) {
    case WSAP_ACT_DEV_START_PERFORMANCE_RECORDING:
        return ide->timing_session && !wsap_recording_pending(ide);
    case WSAP_ACT_DEV_STOP_AND_SAVE_PERFORMANCE_RECORDING:
    case WSAP_ACT_DEV_DISCARD_PERFORMANCE_RECORDING:
        return !ide->recording_export && wsap_recording_pending(ide);
    default:
        return true;
    }
}

/* Adds an initially hidden button owned by the status bar. */
void wsap_recording_build_status(wsap_ide *ide);

/* Fits the recording button to the status bar. Returns the logical width
 * reserved for its label, padding, and gap, or zero when hidden. */
int wsap_recording_fit_status(wsap_ide *ide, int width);

/* Starts a timing recording on the UI thread if no previous recording remains. */
void wsap_recording_start(wsap_ide *ide);

/* Freezes the recording before opening the path prompt. A canceled prompt
 * retains the recording and cancels any request to quit after saving. */
void wsap_recording_request_save(wsap_ide *ide, bool quit_after_save);

/* Copies the submitted path and starts a worker that borrows the stopped
 * session. Returns false if the editor cannot start the save. */
bool wsap_recording_save(wsap_ide *ide, const char *path);

/* Opens a confirmation dialog. Canceling preserves the current recording state. */
void wsap_recording_request_discard(wsap_ide *ide);

/* Applies a completed save on the UI thread. Returns true when the UI changed.
 * A failed save leaves the stopped recording available for another attempt. */
bool wsap_recording_poll(wsap_ide *ide);

/* Joins and frees any save worker before the application releases the session. */
void wsap_recording_join(wsap_ide *ide);

#endif
