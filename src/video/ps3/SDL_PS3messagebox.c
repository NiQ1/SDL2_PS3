/*
  Simple DirectMedia Layer
  Copyright (C) 1997-2026 Sam Lantinga <slouken@libsdl.org>

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely, subject to the following restrictions:

  1. The origin of this software must not be misrepresented; you must not
     claim that you wrote the original software. If you use this software
     in a product, an acknowledgment in the product documentation would be
     appreciated but is not required.
  2. Altered source versions must be plainly marked as such, and must not be
     misrepresented as being the original software.
  3. This notice may not be removed or altered from any source distribution.
*/
#include "../../SDL_internal.h"

#ifdef SDL_VIDEO_DRIVER_PS3

/* Message boxes with the system's message dialog. It has an OK button or
   Yes and No buttons, which can't be relabeled, so a message box has up to
   2 buttons. The game's last frame is kept on screen while the message
   box is open, under the dialog's background or, with
   SDL_HINT_PS3_MESSAGEBOX_TRANSPARENT, under the dialog itself. */

#include "SDL_hints.h"
#include "SDL_messagebox.h"
#include "SDL_PS3video.h"
#include "SDL_PS3messagebox.h"

#include <sys/timer.h>
#include <sysutil/sysutil_common.h>
#include <sysutil/sysutil_msgdialog.h>

/* The system utility callback slot for the message box; SDL's video driver
   uses slot 0 */
#define PS3_MSGBOX_CALLBACK_SLOT 1
/* The longest message the dialog shows, with the terminator */
#define PS3_MSGBOX_MESSAGE_SIZE  512

typedef struct PS3_MessageBoxState
{
    volatile SDL_bool done;
    volatile int button; /* CELL_MSGDIALOG_BUTTON_* */
} PS3_MessageBoxState;

static void PS3_MessageBoxCallback(int button, void *userdata)
{
    PS3_MessageBoxState *state = (PS3_MessageBoxState *)userdata;

    state->button = button;
    state->done = SDL_TRUE;
}

static void PS3_MessageBoxSysutilCallback(uint64_t status, uint64_t param, void *userdata)
{
    PS3_MessageBoxState *state = (PS3_MessageBoxState *)userdata;

    (void)param;
    /* The game has to quit: the message box is closed, and SDL's video
       driver, if it's running, sends SDL_QUIT */
    if (status == CELL_SYSUTIL_REQUEST_EXITGAME && !state->done) {
        cellMsgDialogAbort();
        state->button = CELL_MSGDIALOG_BUTTON_NONE;
        state->done = SDL_TRUE;
    }
}

static int PS3_FindButton(const SDL_MessageBoxData *messageboxdata, Uint32 flag)
{
    int i, found = -1;

    for (i = 0; i < messageboxdata->numbuttons; ++i) {
        if (messageboxdata->buttons[i].flags & flag) {
            if (found >= 0) {
                return -1;
            }
            found = i;
        }
    }
    return found;
}

int PS3_ShowMessageBox(const SDL_MessageBoxData *messageboxdata, int *buttonid)
{
    PS3_MessageBoxState state;
    PS3_DialogFrames frames;
    char *text;
    char message[PS3_MSGBOX_MESSAGE_SIZE];
    unsigned int type;
    int yes = -1, no = -1, ok = -1, escape, result;

    if (messageboxdata->numbuttons > 2) {
        return SDL_SetError("The PS3's message dialog has up to 2 buttons");
    }

    type = (messageboxdata->flags & SDL_MESSAGEBOX_ERROR) ? CELL_MSGDIALOG_TYPE_SE_TYPE_ERROR : CELL_MSGDIALOG_TYPE_SE_TYPE_NORMAL;
    type |= CELL_MSGDIALOG_TYPE_DISABLE_CANCEL_OFF;

    if (messageboxdata->numbuttons == 2) {
        /* No is the button Escape picks, otherwise Yes is the one Return
           picks, otherwise they're in order */
        const int escape_button = PS3_FindButton(messageboxdata, SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT);
        const int return_button = PS3_FindButton(messageboxdata, SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT);

        if (escape_button >= 0) {
            no = escape_button;
            yes = 1 - no;
        } else if (return_button >= 0) {
            yes = return_button;
            no = 1 - yes;
        } else {
            yes = 0;
            no = 1;
        }
        type |= CELL_MSGDIALOG_TYPE_BUTTON_TYPE_YESNO;
        type |= (return_button == no) ? CELL_MSGDIALOG_TYPE_DEFAULT_CURSOR_NO : CELL_MSGDIALOG_TYPE_DEFAULT_CURSOR_YES;
    } else {
        /* With no buttons, there's still OK to close it */
        if (messageboxdata->numbuttons == 1) {
            ok = 0;
        }
        type |= CELL_MSGDIALOG_TYPE_BUTTON_TYPE_OK | CELL_MSGDIALOG_TYPE_DEFAULT_CURSOR_OK;
    }

    /* The dialog has no title, so it goes above the message. Longer text is
       cut, without leaving a character cut in half. */
    if (*messageboxdata->title && *messageboxdata->message) {
        if (SDL_asprintf(&text, "%s\n\n%s", messageboxdata->title, messageboxdata->message) < 0) {
            return SDL_OutOfMemory();
        }
        SDL_utf8strlcpy(message, text, sizeof(message));
        SDL_free(text);
    } else {
        SDL_utf8strlcpy(message, *messageboxdata->title ? messageboxdata->title : messageboxdata->message, sizeof(message));
    }

    if (PS3_BeginDialogFrames(&frames) < 0) {
        return -1;
    }
    /* The dialog's own dark background, over the game's frame, or just the
       frame if the game wants that */
    if (frames.shows_frame && SDL_GetHintBoolean(SDL_HINT_PS3_MESSAGEBOX_TRANSPARENT, SDL_FALSE)) {
        type |= CELL_MSGDIALOG_TYPE_BG_INVISIBLE;
    } else {
        type |= CELL_MSGDIALOG_TYPE_BG_VISIBLE;
    }

    SDL_zero(state);
    cellSysutilRegisterCallback(PS3_MSGBOX_CALLBACK_SLOT, PS3_MessageBoxSysutilCallback, &state);
    result = cellMsgDialogOpen2(type, message, PS3_MessageBoxCallback, &state, NULL);
    if (result != CELL_OK) {
        cellSysutilUnregisterCallback(PS3_MSGBOX_CALLBACK_SLOT);
        PS3_EndDialogFrames(&frames);
        return SDL_SetError("cellMsgDialogOpen2() failed: 0x%.8x", result);
    }

    /* The dialog is drawn on the frames shown while it's open, including
       while it closes, which takes a moment after its callback */
    while (!state.done) {
        cellSysutilCheckCallback();
        PS3_PresentDialogFrame(&frames);
    }
    for (result = 0; result < 30; ++result) {
        cellSysutilCheckCallback();
        PS3_PresentDialogFrame(&frames);
    }
    cellSysutilUnregisterCallback(PS3_MSGBOX_CALLBACK_SLOT);
    PS3_EndDialogFrames(&frames);

    /* Back picks the button Escape would, or none */
    escape = PS3_FindButton(messageboxdata, SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT);
    switch (state.button) {
    case CELL_MSGDIALOG_BUTTON_YES: /* also OK */
        result = (messageboxdata->numbuttons == 2) ? yes : ok;
        break;
    case CELL_MSGDIALOG_BUTTON_NO:
        result = no;
        break;
    case CELL_MSGDIALOG_BUTTON_ESCAPE:
        result = escape;
        break;
    default:
        result = -1;
        break;
    }
    *buttonid = (result >= 0) ? messageboxdata->buttons[result].buttonid : -1;
    return 0;
}

#endif /* SDL_VIDEO_DRIVER_PS3 */

/* vi: set ts=4 sw=4 expandtab: */
