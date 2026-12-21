/*
  Simple DirectMedia Layer
  Copyright (C) 1997-2025 Sam Lantinga <slouken@libsdl.org>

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

#ifdef SDL_VIDEO_DRIVER_XBOX360

/* Xbox 360 event handling: USB keyboards and the chatpad through
   XInputGetKeystroke(), the system's keyboard as the on-screen keyboard,
   and focus changes when the guide UI is shown. Controllers are handled
   by the joystick driver. */

#include "SDL_hints.h"
#include "SDL_timer.h"
#include "../../core/xbox360/SDL_xbox360.h"
#include "../../events/SDL_events_c.h"
#include "../../events/SDL_keyboard_c.h"

#include "SDL_xbox360video.h"
#include "SDL_xbox360events_c.h"

static SDL_bool text_input_active = SDL_FALSE;

/* The on-screen keyboard: the system's keyboard, which is open until the
   player enters the text or cancels, or the game hides it */
#define XBOX360_OSK_TEXT_SIZE      256 /* characters, with the terminator */
#define XBOX360_OSK_PROMPT_SIZE    128
#define XBOX360_OSK_DEFAULT_PROMPT "Enter text"

static struct
{
    XOVERLAPPED overlapped;
    WCHAR text[XBOX360_OSK_TEXT_SIZE];
    WCHAR prompt[XBOX360_OSK_PROMPT_SIZE];
    SDL_bool open;     /* until the system's done with it */
    SDL_bool canceled; /* hidden by the game */
    SDL_bool reopen;   /* shown again by the game while it was closing */
    SDL_bool pending;  /* waiting for the system to show it */
    Uint32 pending_since;
    SDL_bool focus_lost; /* the system's UI took the window's focus */
} xbox360_osk;

/* Fallback for keystrokes without a USB HID code (e.g. from the chatpad) */
static SDL_Scancode XBOX360_ScancodeFromVirtualKey(WORD vk)
{
    if (vk >= 'A' && vk <= 'Z') {
        return (SDL_Scancode)(SDL_SCANCODE_A + (vk - 'A'));
    }
    if (vk >= '1' && vk <= '9') {
        return (SDL_Scancode)(SDL_SCANCODE_1 + (vk - '1'));
    }
    if (vk >= VK_F1 && vk <= VK_F12) {
        return (SDL_Scancode)(SDL_SCANCODE_F1 + (vk - VK_F1));
    }
    if (vk >= VK_F13 && vk <= VK_F24) {
        return (SDL_Scancode)(SDL_SCANCODE_F13 + (vk - VK_F13));
    }
    if (vk >= VK_NUMPAD1 && vk <= VK_NUMPAD9) {
        return (SDL_Scancode)(SDL_SCANCODE_KP_1 + (vk - VK_NUMPAD1));
    }

    switch (vk) {
    case '0': return SDL_SCANCODE_0;
    case VK_NUMPAD0: return SDL_SCANCODE_KP_0;
    case VK_BACK: return SDL_SCANCODE_BACKSPACE;
    case VK_TAB: return SDL_SCANCODE_TAB;
    case VK_CLEAR: return SDL_SCANCODE_CLEAR;
    case VK_RETURN: return SDL_SCANCODE_RETURN;
    case VK_PAUSE: return SDL_SCANCODE_PAUSE;
    case VK_CAPITAL: return SDL_SCANCODE_CAPSLOCK;
    case VK_ESCAPE: return SDL_SCANCODE_ESCAPE;
    case VK_SPACE: return SDL_SCANCODE_SPACE;
    case VK_PRIOR: return SDL_SCANCODE_PAGEUP;
    case VK_NEXT: return SDL_SCANCODE_PAGEDOWN;
    case VK_END: return SDL_SCANCODE_END;
    case VK_HOME: return SDL_SCANCODE_HOME;
    case VK_LEFT: return SDL_SCANCODE_LEFT;
    case VK_UP: return SDL_SCANCODE_UP;
    case VK_RIGHT: return SDL_SCANCODE_RIGHT;
    case VK_DOWN: return SDL_SCANCODE_DOWN;
    case VK_SNAPSHOT: return SDL_SCANCODE_PRINTSCREEN;
    case VK_INSERT: return SDL_SCANCODE_INSERT;
    case VK_DELETE: return SDL_SCANCODE_DELETE;
    case VK_APPS: return SDL_SCANCODE_APPLICATION;
    case VK_MULTIPLY: return SDL_SCANCODE_KP_MULTIPLY;
    case VK_ADD: return SDL_SCANCODE_KP_PLUS;
    case VK_SUBTRACT: return SDL_SCANCODE_KP_MINUS;
    case VK_DECIMAL: return SDL_SCANCODE_KP_PERIOD;
    case VK_DIVIDE: return SDL_SCANCODE_KP_DIVIDE;
    case VK_NUMLOCK: return SDL_SCANCODE_NUMLOCKCLEAR;
    case VK_SCROLL: return SDL_SCANCODE_SCROLLLOCK;
    case VK_SHIFT:
    case VK_LSHIFT: return SDL_SCANCODE_LSHIFT;
    case VK_RSHIFT: return SDL_SCANCODE_RSHIFT;
    case VK_CONTROL:
    case VK_LCONTROL: return SDL_SCANCODE_LCTRL;
    case VK_RCONTROL: return SDL_SCANCODE_RCTRL;
    case VK_MENU:
    case VK_LMENU: return SDL_SCANCODE_LALT;
    case VK_RMENU: return SDL_SCANCODE_RALT;
    case VK_OEM_1: return SDL_SCANCODE_SEMICOLON;
    case VK_OEM_PLUS: return SDL_SCANCODE_EQUALS;
    case VK_OEM_COMMA: return SDL_SCANCODE_COMMA;
    case VK_OEM_MINUS: return SDL_SCANCODE_MINUS;
    case VK_OEM_PERIOD: return SDL_SCANCODE_PERIOD;
    case VK_OEM_2: return SDL_SCANCODE_SLASH;
    case VK_OEM_3: return SDL_SCANCODE_GRAVE;
    case VK_OEM_4: return SDL_SCANCODE_LEFTBRACKET;
    case VK_OEM_5: return SDL_SCANCODE_BACKSLASH;
    case VK_OEM_6: return SDL_SCANCODE_RIGHTBRACKET;
    case VK_OEM_7: return SDL_SCANCODE_APOSTROPHE;
    case VK_OEM_102: return SDL_SCANCODE_NONUSBACKSLASH;
    default: return SDL_SCANCODE_UNKNOWN;
    }
}

static void XBOX360_SendText(WCHAR ch)
{
    char text[5];

    /* SDL_UCS4ToUTF8() equivalent for the BMP; surrogates aren't generated by the chatpad or keyboards */
    if (ch < 0x80) {
        text[0] = (char)ch;
        text[1] = '\0';
    } else if (ch < 0x800) {
        text[0] = (char)(0xC0 | (ch >> 6));
        text[1] = (char)(0x80 | (ch & 0x3F));
        text[2] = '\0';
    } else {
        text[0] = (char)(0xE0 | (ch >> 12));
        text[1] = (char)(0x80 | ((ch >> 6) & 0x3F));
        text[2] = (char)(0x80 | (ch & 0x3F));
        text[3] = '\0';
    }
    SDL_SendKeyboardText(text);
}

/* The system gives no text for the keypad's keys; these are what they type,
   the digits and the decimal point only with Num Lock on */
static WCHAR XBOX360_KeypadText(WORD vk, DWORD flags)
{
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) {
        return (flags & XINPUT_KEYSTROKE_NUMLOCK) ? (WCHAR)('0' + (vk - VK_NUMPAD0)) : 0;
    }
    switch (vk) {
    case VK_DECIMAL: return (flags & XINPUT_KEYSTROKE_NUMLOCK) ? L'.' : 0;
    case VK_DIVIDE: return L'/';
    case VK_MULTIPLY: return L'*';
    case VK_SUBTRACT: return L'-';
    case VK_ADD: return L'+';
    default: return 0;
    }
}

/* Each keystroke has the state of the lock keys after it. SDL toggles a lock
   key's modifier itself when the key is pressed, so for that key, it's set
   to the state before. */
static void XBOX360_SyncLockKeys(DWORD flags, SDL_Scancode pressed)
{
    SDL_bool caps = (flags & XINPUT_KEYSTROKE_CAPSLOCK) ? SDL_TRUE : SDL_FALSE;
    SDL_bool num = (flags & XINPUT_KEYSTROKE_NUMLOCK) ? SDL_TRUE : SDL_FALSE;

    if (pressed == SDL_SCANCODE_CAPSLOCK) {
        caps = !caps;
    } else if (pressed == SDL_SCANCODE_NUMLOCKCLEAR) {
        num = !num;
    }
    SDL_ToggleModState(KMOD_CAPS, caps);
    SDL_ToggleModState(KMOD_NUM, num);
}

static void XBOX360_PumpKeyboard(void)
{
    XINPUT_KEYSTROKE keystroke;

    /* Drain all the queued keystrokes, from any user */
    while (XInputGetKeystroke(XUSER_INDEX_ANY, XINPUT_FLAG_KEYBOARD, &keystroke) == ERROR_SUCCESS) {
        SDL_Scancode scancode;

        if (keystroke.VirtualKey == 0) {
            break; /* no more keys */
        }

        /* USB HID usage codes are SDL scancodes */
        if (keystroke.HidCode != 0 && keystroke.HidCode < SDL_NUM_SCANCODES) {
            scancode = (SDL_Scancode)keystroke.HidCode;
        } else {
            scancode = XBOX360_ScancodeFromVirtualKey(keystroke.VirtualKey);
        }

        if (keystroke.Flags & XINPUT_KEYSTROKE_KEYUP) {
            XBOX360_SyncLockKeys(keystroke.Flags, SDL_SCANCODE_UNKNOWN);
            if (scancode != SDL_SCANCODE_UNKNOWN) {
                SDL_SendKeyboardKey(SDL_RELEASED, scancode);
            }
        } else {
            WCHAR ch = keystroke.Unicode ? keystroke.Unicode : XBOX360_KeypadText(keystroke.VirtualKey, keystroke.Flags);

            XBOX360_SyncLockKeys(keystroke.Flags, scancode);
            if (scancode != SDL_SCANCODE_UNKNOWN) {
                SDL_SendKeyboardKey(SDL_PRESSED, scancode);
            }
            /* Like on Windows, Ctrl and Alt combinations aren't text, but
               AltGr ones are */
            if ((keystroke.Flags & (XINPUT_KEYSTROKE_CTRL | XINPUT_KEYSTROKE_ALT)) &&
                !(keystroke.Flags & XINPUT_KEYSTROKE_ALTGR)) {
                ch = 0;
            }
            if (text_input_active && ch >= 0x20 && ch != 0x7F) {
                XBOX360_SendText(ch);
            }
        }
    }
}

static void XBOX360_PumpNotifications(_THIS)
{
    SDL_VideoData *data = (SDL_VideoData *)_this->driverdata;
    DWORD id;
    ULONG_PTR param;

    if (!data->notify_listener) {
        return;
    }

    while (XNotifyGetNext(data->notify_listener, 0, &id, &param)) {
        if (id == XN_SYS_UI && _this->windows) {
            /* param is TRUE while the guide (or another system UI) is
               shown. The game keeps the focus while it shows the on-screen
               keyboard, as on other platforms (SDL_StopTextInput() only
               hides it for the window with the focus). */
            if (param) {
                if (!xbox360_osk.open && !xbox360_osk.focus_lost) {
                    xbox360_osk.focus_lost = SDL_TRUE;
                    SDL_SetKeyboardFocus(NULL);
                    SDL_SendWindowEvent(_this->windows, SDL_WINDOWEVENT_FOCUS_LOST, 0, 0);
                }
            } else if (xbox360_osk.focus_lost) {
                xbox360_osk.focus_lost = SDL_FALSE;
                SDL_SetKeyboardFocus(_this->windows);
                SDL_SendWindowEvent(_this->windows, SDL_WINDOWEVENT_FOCUS_GAINED, 0, 0);
            }
        }
    }
}

void XBOX360_InitKeyboard(_THIS)
{
    SDL_Keycode keymap[SDL_NUM_SCANCODES];

    /* The USB HID codes are positional; use the default US layout for keycodes */
    SDL_GetDefaultKeymap(keymap);
    SDL_SetKeymap(0, keymap, SDL_NUM_SCANCODES, SDL_FALSE);
}

void XBOX360_StartTextInput(_THIS)
{
    text_input_active = SDL_TRUE;
}

static void XBOX360_OpenScreenKeyboard(void)
{
    const char *prompt = SDL_GetHint(SDL_HINT_SCREEN_KEYBOARD_PROMPT);
    DWORD rc;

    if (!prompt) {
        prompt = XBOX360_OSK_DEFAULT_PROMPT;
    }
    if (MultiByteToWideChar(CP_UTF8, 0, prompt, -1, xbox360_osk.prompt, XBOX360_OSK_PROMPT_SIZE) == 0) {
        xbox360_osk.prompt[0] = 0;
    }

    SDL_zero(xbox360_osk.overlapped);
    SDL_zeroa(xbox360_osk.text);
    rc = XShowKeyboardUI(XUSER_INDEX_ANY, VKBD_DEFAULT, L"", xbox360_osk.prompt[0] ? xbox360_osk.prompt : NULL, NULL,
                         xbox360_osk.text, XBOX360_OSK_TEXT_SIZE, &xbox360_osk.overlapped);
    if (rc == ERROR_ACCESS_DENIED) {
        /* Right after another of the system's screens closed, the system
           refuses to show one for a moment: it's tried again while events
           are pumped */
        if (!xbox360_osk.pending) {
            xbox360_osk.pending = SDL_TRUE;
            xbox360_osk.pending_since = SDL_GetTicks();
        } else if (SDL_TICKS_PASSED(SDL_GetTicks(), xbox360_osk.pending_since + XBOX360_SYSTEM_UI_BUSY_WAIT)) {
            xbox360_osk.pending = SDL_FALSE;
            SDL_SetError("XShowKeyboardUI() failed (error %lu)", (unsigned long)rc);
        }
        return;
    }
    xbox360_osk.pending = SDL_FALSE;
    if (rc != ERROR_IO_PENDING) {
        SDL_SetError("XShowKeyboardUI() failed (error %lu)", (unsigned long)rc);
        return;
    }
    xbox360_osk.open = SDL_TRUE;
    xbox360_osk.canceled = SDL_FALSE;
}

/* Gets the text when the keyboard's closed, as SDL's other on-screen
   keyboards do: the text, then Return, or Escape if it was canceled */
static void XBOX360_PumpScreenKeyboard(void)
{
    if (xbox360_osk.open && XHasOverlappedIoCompleted(&xbox360_osk.overlapped)) {
        const DWORD rc = XGetOverlappedResult(&xbox360_osk.overlapped, NULL, TRUE);

        xbox360_osk.open = SDL_FALSE;
        if (!xbox360_osk.canceled) {
            if (rc == ERROR_SUCCESS) {
                char text[XBOX360_OSK_TEXT_SIZE * 3];

                xbox360_osk.text[XBOX360_OSK_TEXT_SIZE - 1] = 0;
                if (WideCharToMultiByte(CP_UTF8, 0, xbox360_osk.text, -1, text, sizeof(text), NULL, NULL) > 0 && *text) {
                    SDL_SendKeyboardText(text);
                }
                SDL_SendKeyboardKeyAutoRelease(SDL_SCANCODE_RETURN);
            } else {
                /* B closes it with an error (ERROR_FUNCTION_FAILED) */
                SDL_SendKeyboardKeyAutoRelease(SDL_SCANCODE_ESCAPE);
            }
        }
        xbox360_osk.canceled = SDL_FALSE;
    }
    if (xbox360_osk.reopen && !xbox360_osk.open) {
        xbox360_osk.reopen = SDL_FALSE;
        XBOX360_OpenScreenKeyboard();
    } else if (xbox360_osk.pending) {
        XBOX360_OpenScreenKeyboard();
    }
}

SDL_bool XBOX360_HasScreenKeyboardSupport(_THIS)
{
    return SDL_TRUE;
}

void XBOX360_ShowScreenKeyboard(_THIS, SDL_Window *window)
{
    if (!xbox360_osk.open) {
        if (!xbox360_osk.pending) {
            XBOX360_OpenScreenKeyboard();
        }
    } else if (xbox360_osk.canceled) {
        /* It's closing: it's opened again once it's closed */
        xbox360_osk.reopen = SDL_TRUE;
    }
}

void XBOX360_HideScreenKeyboard(_THIS, SDL_Window *window)
{
    xbox360_osk.reopen = SDL_FALSE;
    xbox360_osk.pending = SDL_FALSE;
    if (xbox360_osk.open && !xbox360_osk.canceled) {
        xbox360_osk.canceled = SDL_TRUE;
        XCancelOverlapped(&xbox360_osk.overlapped);
    }
}

SDL_bool XBOX360_IsScreenKeyboardShown(_THIS, SDL_Window *window)
{
    return (xbox360_osk.open && !xbox360_osk.canceled) || xbox360_osk.reopen || xbox360_osk.pending;
}

void XBOX360_StopTextInput(_THIS)
{
    text_input_active = SDL_FALSE;
}

void XBOX360_PumpEvents(_THIS)
{
    XBOX360_PumpScreenKeyboard();
    XBOX360_PumpKeyboard();
    XBOX360_PumpNotifications(_this);
}

#endif /* SDL_VIDEO_DRIVER_XBOX360 */

/* vi: set ts=4 sw=4 expandtab: */
