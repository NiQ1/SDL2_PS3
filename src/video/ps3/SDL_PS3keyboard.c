/*
    SDL - Simple DirectMedia Layer
    Copyright (C) 1997-2010 Sam Lantinga

    This library is free software; you can redistribute it and/or
    modify it under the terms of the GNU Lesser General Public
    License as published by the Free Software Foundation; either
    version 2.1 of the License, or (at your option) any later version.

    This library is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
    Lesser General Public License for more details.

    You should have received a copy of the GNU Lesser General Public
    License along with this library; if not, write to the Free Software
    Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA

    Sam Lantinga
    slouken@libsdl.org
*/
#include "../../SDL_internal.h"

#ifdef SDL_VIDEO_DRIVER_PS3

#include "SDL_events.h"
#include "SDL_hints.h"
#include "SDL_timer.h"
#include "../../events/SDL_keyboard_c.h"

#include <cell/keyboard.h>
#include <sys/memory.h>
#include <sys/timer.h>
#include <sysutil/sysutil_common.h>
#include <sysutil/sysutil_oskdialog.h>

#include "SDL_PS3keyboard_c.h"
#include "SDL_PS3video.h"

/* The keyboard is read in packet mode, which reports the keys held down, so
   key repeat is done here, like desktop systems do it by default */
#define PS3_KEY_REPEAT_DELAY    500 /* ms */
#define PS3_KEY_REPEAT_INTERVAL 33  /* ms */
#define PS3_MKEY_CTRL           0x11 /* left and right Ctrl bits of mkey */

/* The on-screen keyboard dialog. It's opened and closed asynchronously, and
   there's one in the system, so it can't be reopened before it's unloaded. */
#define PS3_OSK_PROMPT_SIZE    128 /* characters the dialog shows */
#define PS3_OSK_DEFAULT_PROMPT "Enter text"
static struct
{
    SDL_bool loaded;   /* from cellOskDialogLoadAsync() until it's unloaded */
    SDL_bool shown;    /* the game has it shown */
    SDL_bool finished; /* the user is done, or it was aborted: to unload */
    SDL_bool abort;    /* hidden by the game: the text is discarded */
    SDL_bool reopen;   /* shown again while it was closing */
    Uint16 text[CELL_OSKDIALOG_STRING_SIZE + 1];
    Uint16 prompt[PS3_OSK_PROMPT_SIZE + 1]; /* kept while it's loading */
} ps3_osk;

// Copied from PSL1GHT because it's opaque in Cell SDK
/*! \brief Keyboard Modifier Key State. */
typedef struct KbMkey {
	union {
		Uint32 mkeys;
		struct {
		Uint32 reserved	: 24;	/*!< \brief Reserved MSB */
		Uint32 r_win		: 1;	/*!< \brief Modifier Key Right WIN 0:OFF 1:ON Bit7 */
		Uint32 r_alt		: 1;	/*!< \brief Modifier Key Right ALT 0:OFF 1:ON Bit6 */
		Uint32 r_shift		: 1;	/*!< \brief Modifier Key Right SHIFT 0:OFF 1:ON Bit5 */		
		Uint32 r_ctrl		: 1;	/*!< \brief Modifier Key Right CTRL 0:OFF 1:ON Bit4 */
		Uint32 l_win		: 1;	/*!< \brief Modifier Key Left WIN 0:OFF 1:ON Bit3 */
		Uint32 l_alt		: 1;	/*!< \brief Modifier Key Left ALT 0:OFF 1:ON Bit2 */
		Uint32 l_shift		: 1;	/*!< \brief Modifier Key Left SHIFT 0:OFF 1:ON Bit1 */
		Uint32 l_ctrl		: 1;	/*!< \brief Modifier Key Left CTRL 0:OFF 1:ON Bit0 LSB */
		/* For Macintosh Keyboard ALT & WIN correspond respectively to OPTION & APPLE keys */
		}_KbMkeyS;
	}_KbMkeyU;
} KbMkey;

/*! \brief Keyboard Led State. */
typedef struct KbLed {
	union {
		Uint32 leds;
		struct {
		Uint32 reserved	: 27;	/*!< \brief Reserved MSB */
		Uint32 kana		: 1;	/*!< \brief LED Kana 0:OFF 1:ON Bit4 */
		Uint32 compose		: 1;	/*!< \brief LED Compose 0:OFF 1:ON Bit3 */
		Uint32 scroll_lock	: 1;	/*!< \brief LED Scroll Lock 0:OFF 1:ON Bit2 */
		Uint32 caps_lock	: 1;	/*!< \brief LED Caps Lock 0:OFF 1:ON Bit1 */
		Uint32 num_lock	: 1;	/*!< \brief LED Num Lock 0:OFF 1:ON Bit0 LSB */
		}_KbLedS;
	}_KbLedU;
} KbLed;

static void PS3_UnicodeToUtf8(Uint16 w, char *utf8buf)
{
    unsigned char *utf8s = (unsigned char *) utf8buf;

    if ( w < 0x0080 ) {
        utf8s[0] = ( unsigned char ) w;
        utf8s[1] = 0;
    }
    else if ( w < 0x0800 ) {
        utf8s[0] = 0xc0 | (( w ) >> 6 );
        utf8s[1] = 0x80 | (( w ) & 0x3f );
        utf8s[2] = 0;
    }
    else {
        utf8s[0] = 0xe0 | (( w ) >> 12 );
        utf8s[1] = 0x80 | (( ( w ) >> 6 ) & 0x3f );
        utf8s[2] = 0x80 | (( w ) & 0x3f );
        utf8s[3] = 0;
    }
}

static void updateKeymap(_THIS)
{
    SDL_DeviceData *data =
        (SDL_DeviceData *) _this->driverdata;

    SDL_Scancode scancode;
    SDL_Keycode keymap[SDL_NUM_SCANCODES];
    CellKbConfig kbConfig;
    KbMkey kbMkey;
    KbLed kbLed;
    Uint16 unicode;

    SDL_GetDefaultKeymap(keymap);

    cellKbGetConfiguration(0, &kbConfig);

    data->keyboard_mapping = kbConfig.arrange;

    kbMkey._KbMkeyU.mkeys = 0;
    kbLed._KbLedU.leds = 1; // Num lock

    // Update SDL keycodes according to the keymap
    for (scancode = 0; scancode < SDL_NUM_SCANCODES; ++scancode) {

        // Make sure this scancode is a valid character scancode
        if (scancode == SDL_SCANCODE_UNKNOWN ||
            scancode == SDL_SCANCODE_ESCAPE ||
            scancode == SDL_SCANCODE_RETURN ||
            (keymap[scancode] & SDLK_SCANCODE_MASK)) {
            continue;
        }

		unicode = cellKbCnvRawCode(data->keyboard_mapping, kbMkey._KbMkeyU.mkeys, kbLed._KbLedU.leds, scancode);

        // Ignore Keypad flag
        unicode &= ~CELL_KB_KEYPAD;

        // Exclude raw keys
        if (unicode != 0 && unicode < CELL_KB_RAWDAT) {
            keymap[scancode] = unicode;
        }
    }
    SDL_SetKeymap(0, keymap, SDL_NUM_SCANCODES, SDL_FALSE);
}

static void checkKeyboardConnected(_THIS)
{
    SDL_DeviceData *data =
        (SDL_DeviceData *) _this->driverdata;

    CellKbInfo kbInfo;
    cellKbGetInfo(&kbInfo);

    // While a system dialog (like the on-screen keyboard) has the keyboard,
    // reading it gives nothing, so the held keys are released and stop
    // repeating. They're pressed again when the game gets it back.
    if ((kbInfo.info & CELL_KB_INFO_INTERCEPTED) && !data->keyboard_intercepted) {
        data->keyboard_intercepted = SDL_TRUE;
        data->keyboard_repeat_key = SDL_SCANCODE_UNKNOWN;
        SDL_ResetKeyboard();
    } else if (!(kbInfo.info & CELL_KB_INFO_INTERCEPTED)) {
        data->keyboard_intercepted = SDL_FALSE;
    }

    if (kbInfo.status[0] == 1 && !data->keyboard_connected) // Connected
    {
        data->keyboard_connected = SDL_TRUE;

        // Old events in the queue are discarded
        cellKbClearBuf(0);

        // Set raw keyboard code types to get scan codes, and packet mode to
        // get all the keys held down, rather than just typed characters
        cellKbSetCodeType(0, CELL_KB_CODETYPE_RAW);
        cellKbSetReadMode(0, CELL_KB_RMODE_PACKET);
        data->keyboard_repeat_key = SDL_SCANCODE_UNKNOWN;

        updateKeymap(_this);
    }
    else if (kbInfo.status[0] != 1 && data->keyboard_connected) // Disconnected
    {
        data->keyboard_connected = SDL_FALSE;
        data->keyboard_repeat_key = SDL_SCANCODE_UNKNOWN;

        SDL_ResetKeyboard();
    }
}

static void updateModifierKey(SDL_bool oldState, SDL_bool newState, SDL_Scancode scancode)
{
    if (!oldState ^ !newState) {
        SDL_SendKeyboardKey(newState ? SDL_PRESSED : SDL_RELEASED, scancode);
    }
}

static void updateModifiers(_THIS, const CellKbData *Keys)
{
    SDL_Keymod modstate = SDL_GetModState();

    updateModifierKey((modstate & KMOD_LSHIFT) ? SDL_TRUE : SDL_FALSE, ((KbMkey*)(&Keys->mkey))->_KbMkeyU._KbMkeyS.l_shift ? SDL_TRUE : SDL_FALSE, SDL_SCANCODE_LSHIFT);
    updateModifierKey((modstate & KMOD_RSHIFT) ? SDL_TRUE : SDL_FALSE, ((KbMkey*)(&Keys->mkey))->_KbMkeyU._KbMkeyS.r_shift ? SDL_TRUE : SDL_FALSE, SDL_SCANCODE_RSHIFT);
    updateModifierKey((modstate & KMOD_LCTRL) ? SDL_TRUE : SDL_FALSE, ((KbMkey*)(&Keys->mkey))->_KbMkeyU._KbMkeyS.l_ctrl ? SDL_TRUE : SDL_FALSE, SDL_SCANCODE_LCTRL);
    updateModifierKey((modstate & KMOD_RCTRL) ? SDL_TRUE : SDL_FALSE, ((KbMkey*)(&Keys->mkey))->_KbMkeyU._KbMkeyS.r_ctrl ? SDL_TRUE : SDL_FALSE, SDL_SCANCODE_RCTRL);
    updateModifierKey((modstate & KMOD_LALT) ? SDL_TRUE : SDL_FALSE, ((KbMkey*)(&Keys->mkey))->_KbMkeyU._KbMkeyS.l_alt ? SDL_TRUE : SDL_FALSE, SDL_SCANCODE_LALT);
    updateModifierKey((modstate & KMOD_RALT) ? SDL_TRUE : SDL_FALSE, ((KbMkey*)(&Keys->mkey))->_KbMkeyU._KbMkeyS.r_alt ? SDL_TRUE : SDL_FALSE, SDL_SCANCODE_RALT);
    updateModifierKey((modstate & KMOD_LGUI) ? SDL_TRUE : SDL_FALSE, ((KbMkey*)(&Keys->mkey))->_KbMkeyU._KbMkeyS.l_win ? SDL_TRUE : SDL_FALSE, SDL_SCANCODE_LGUI);
    updateModifierKey((modstate & KMOD_RGUI) ? SDL_TRUE : SDL_FALSE, ((KbMkey*)(&Keys->mkey))->_KbMkeyU._KbMkeyS.r_win ? SDL_TRUE : SDL_FALSE, SDL_SCANCODE_RGUI);
}

/* Sends the text a key press types, if any. Ctrl with a key is a shortcut,
   which types nothing, like on other platforms. */
static void sendKeyText(SDL_DeviceData *data, SDL_Scancode scancode)
{
    Uint16 unicode;

    if (data->keyboard_mkey & PS3_MKEY_CTRL) {
        return;
    }
    unicode = cellKbCnvRawCode(data->keyboard_mapping, data->keyboard_mkey, data->keyboard_led, scancode);

    // Ignore Keypad flag
    unicode &= ~CELL_KB_KEYPAD;

    // Exclude raw keys
    if (unicode != 0 && unicode < CELL_KB_RAWDAT) {
        char utf8[SDL_TEXTINPUTEVENT_TEXT_SIZE];

        // Convert from Unicode to UTF-8
        PS3_UnicodeToUtf8(unicode, utf8);
        SDL_SendKeyboardText(utf8);
    }
}

static void updateKeys(_THIS, const CellKbData *Keys)
{
    SDL_DeviceData *data =
        (SDL_DeviceData *) _this->driverdata;

    int x = 0;
    int numKeys = 0;
    Uint8 newkeystate[SDL_NUM_SCANCODES];
    const Uint8 * keystate = SDL_GetKeyboardState(&numKeys);
    SDL_Scancode scancode;

    data->keyboard_mkey = Keys->mkey;
    data->keyboard_led = Keys->led;

    for (scancode = 0; scancode < SDL_NUM_SCANCODES; ++scancode) {
        newkeystate[scancode] = SDL_RELEASED;
    }

    /* A first keycode of 0 means that all the keys were released */
    if (Keys->keycode[0] != 0) {
        for (x = 0; x < Keys->len && x < CELL_KB_MAX_KEYCODES; x++) {
            /* In raw mode the key codes are USB HID usages, which match SDL scancodes */
            const Uint16 code = Keys->keycode[x] & ~CELL_KB_RAWDAT;
            if (code > 0 && code < SDL_NUM_SCANCODES) {
                newkeystate[code] = SDL_PRESSED;
            }
        }
    }

    for (scancode = 0; scancode < SDL_NUM_SCANCODES; ++scancode) {
        if ((newkeystate[scancode] != keystate[scancode])
                && (scancode < SDL_SCANCODE_LCTRL || scancode > SDL_SCANCODE_RGUI)) {

            // Send new key state
            SDL_SendKeyboardKey(newkeystate[scancode], scancode);

            if (newkeystate[scancode] == SDL_PRESSED) {
                // Send the text corresponding to the keypress
                sendKeyText(data, scancode);

                // The last key pressed repeats while it's held
                data->keyboard_repeat_key = scancode;
                data->keyboard_repeat_time = SDL_GetTicks64() + PS3_KEY_REPEAT_DELAY;
            } else if (scancode == data->keyboard_repeat_key) {
                data->keyboard_repeat_key = SDL_SCANCODE_UNKNOWN;
            }
        }
    }
}

static void openScreenKeyboard(_THIS)
{
    SDL_DeviceData *data =
        (SDL_DeviceData *) _this->driverdata;
    static Uint16 empty[1] = { 0 };
    const char *prompt = SDL_GetHint(SDL_HINT_SCREEN_KEYBOARD_PROMPT);
    CellOskDialogInputFieldInfo field;
    CellOskDialogParam param;
    Uint16 *ucs2;
    int result;

    // The prompt above the text, in UCS-2 like all the dialog's text
    SDL_zeroa(ps3_osk.prompt);
    ucs2 = (Uint16 *)SDL_iconv_string("UCS-2-INTERNAL", "UTF-8", prompt ? prompt : PS3_OSK_DEFAULT_PROMPT,
                                      SDL_strlen(prompt ? prompt : PS3_OSK_DEFAULT_PROMPT) + 1);
    if (ucs2) {
        size_t i;
        for (i = 0; i < PS3_OSK_PROMPT_SIZE && ucs2[i]; ++i) {
            ps3_osk.prompt[i] = ucs2[i];
        }
        SDL_free(ucs2);
    }

    // Text input events have no line breaks: Return is a key
    SDL_zero(field);
    field.message = ps3_osk.prompt;
    field.init_text = empty;
    field.limit_length = CELL_OSKDIALOG_STRING_SIZE;

    // The system's panels for its language, both the full keyboard and the
    // phone style one, in the middle of the screen
    SDL_zero(param);
    param.allowOskPanelFlg = CELL_OSKDIALOG_PANELMODE_DEFAULT;
    param.firstViewPanel = CELL_OSKDIALOG_PANELMODE_DEFAULT;
    param.controlPoint.x = 0.0f;
    param.controlPoint.y = 0.0f;
    param.prohibitFlgs = CELL_OSKDIALOG_NO_RETURN;

    cellOskDialogSetKeyLayoutOption(CELL_OSKDIALOG_10KEY_PANEL | CELL_OSKDIALOG_FULLKEY_PANEL);
    cellOskDialogSetLayoutMode(CELL_OSKDIALOG_LAYOUTMODE_X_ALIGN_CENTER | CELL_OSKDIALOG_LAYOUTMODE_Y_ALIGN_CENTER);
    if (data->keyboard_connected) {
        // Typing on the keyboard shows only the text field
        cellOskDialogSetInitialInputDevice(CELL_OSKDIALOG_INPUT_DEVICE_KEYBOARD);
    }

    result = cellOskDialogLoadAsync(SYS_MEMORY_CONTAINER_ID_INVALID, &param, &field);
    if (result != CELL_OK) {
        SDL_SetError("cellOskDialogLoadAsync() failed: 0x%.8x", result);
        return;
    }
    ps3_osk.loaded = SDL_TRUE;
    ps3_osk.shown = SDL_TRUE;
    ps3_osk.finished = SDL_FALSE;
    ps3_osk.abort = SDL_FALSE;
}

/* Gets the text when the dialog's done, as SDL's other on-screen keyboards
   do: the text, then Return, or Escape if it was canceled */
static void pumpScreenKeyboard(_THIS)
{
    CellOskDialogCallbackReturnParam output;

    if (ps3_osk.finished) {
        ps3_osk.finished = SDL_FALSE;

        SDL_zero(output);
        SDL_zeroa(ps3_osk.text);
        output.numCharsResultString = CELL_OSKDIALOG_STRING_SIZE;
        output.pResultString = ps3_osk.text;
        if (cellOskDialogUnloadAsync(&output) != CELL_OK || ps3_osk.abort) {
            output.result = CELL_OSKDIALOG_INPUT_FIELD_RESULT_ABORT;
        }
        ps3_osk.shown = SDL_FALSE;
        ps3_osk.abort = SDL_FALSE;

        switch (output.result) {
        case CELL_OSKDIALOG_INPUT_FIELD_RESULT_OK:
        {
            size_t length = 0;
            char *utf8;

            while (ps3_osk.text[length]) {
                ++length;
            }
            utf8 = SDL_iconv_string("UTF-8", "UCS-2-INTERNAL", (const char *)ps3_osk.text, (length + 1) * sizeof(Uint16));
            if (utf8) {
                if (*utf8) {
                    SDL_SendKeyboardText(utf8);
                }
                SDL_free(utf8);
            }
            SDL_SendKeyboardKeyAutoRelease(SDL_SCANCODE_RETURN);
            break;
        }
        case CELL_OSKDIALOG_INPUT_FIELD_RESULT_NO_INPUT_TEXT:
            SDL_SendKeyboardKeyAutoRelease(SDL_SCANCODE_RETURN);
            break;
        case CELL_OSKDIALOG_INPUT_FIELD_RESULT_CANCELED:
            SDL_SendKeyboardKeyAutoRelease(SDL_SCANCODE_ESCAPE);
            break;
        default:
            // Hidden by the game
            break;
        }
    }

    // Shown again by the game while it was closing
    if (ps3_osk.reopen && !ps3_osk.loaded) {
        ps3_osk.reopen = SDL_FALSE;
        openScreenKeyboard(_this);
    }
}

void
PS3_PumpKeyboard(_THIS)
{
    SDL_DeviceData *data =
        (SDL_DeviceData *) _this->driverdata;

    pumpScreenKeyboard(_this);
    checkKeyboardConnected(_this);

    if (data->keyboard_connected) {
        CellKbData Keys;

        // Read data from the keyboard buffer
        if (cellKbRead(0, &Keys) == 0 && Keys.len > 0) {
            const KbLed *led = (const KbLed *)&Keys.led;

            updateModifiers(_this, &Keys);
            updateKeys(_this, &Keys);

            // The lock keys follow the keyboard's lights, which may have
            // been on before the game started
            SDL_ToggleModState(KMOD_NUM, led->_KbLedU._KbLedS.num_lock ? SDL_TRUE : SDL_FALSE);
            SDL_ToggleModState(KMOD_CAPS, led->_KbLedU._KbLedS.caps_lock ? SDL_TRUE : SDL_FALSE);
            SDL_ToggleModState(KMOD_SCROLL, led->_KbLedU._KbLedS.scroll_lock ? SDL_TRUE : SDL_FALSE);
        }

        // Repeat the held key; SDL marks a press of a key that's down as a repeat
        if (data->keyboard_repeat_key != SDL_SCANCODE_UNKNOWN) {
            const Uint64 now = SDL_GetTicks64();

            if (now >= data->keyboard_repeat_time) {
                SDL_SendKeyboardKey(SDL_PRESSED, data->keyboard_repeat_key);
                sendKeyText(data, data->keyboard_repeat_key);
                data->keyboard_repeat_time = SDL_max(data->keyboard_repeat_time + PS3_KEY_REPEAT_INTERVAL, now);
            }
        }
    }
}

SDL_bool PS3_HasScreenKeyboardSupport(_THIS)
{
    return SDL_TRUE;
}

void PS3_ShowScreenKeyboard(_THIS, SDL_Window *window)
{
    if (ps3_osk.shown) {
        // Still shown
        ps3_osk.abort = SDL_FALSE;
    } else if (ps3_osk.loaded) {
        // It's closing: it's opened again once it's unloaded
        ps3_osk.reopen = SDL_TRUE;
    } else {
        openScreenKeyboard(_this);
    }
}

void PS3_HideScreenKeyboard(_THIS, SDL_Window *window)
{
    ps3_osk.reopen = SDL_FALSE;
    if (ps3_osk.shown) {
        ps3_osk.shown = SDL_FALSE;
        ps3_osk.abort = SDL_TRUE;
        // Before the dialog's loaded this fails; it's aborted when it is
        cellOskDialogAbort();
    }
}

SDL_bool PS3_IsScreenKeyboardShown(_THIS, SDL_Window *window)
{
    return (ps3_osk.shown || ps3_osk.reopen) ? SDL_TRUE : SDL_FALSE;
}

void PS3_ScreenKeyboardEvent(_THIS, Uint64 status)
{
    switch (status) {
    case CELL_SYSUTIL_OSKDIALOG_LOADED:
        if (ps3_osk.abort) {
            cellOskDialogAbort();
        }
        break;
    case CELL_SYSUTIL_OSKDIALOG_FINISHED:
        // It's unloaded outside the callback, as the SDK's samples do
        ps3_osk.finished = SDL_TRUE;
        break;
    case CELL_SYSUTIL_OSKDIALOG_UNLOADED:
        ps3_osk.loaded = SDL_FALSE;
        break;
    default:
        break;
    }
}

void PS3_QuitScreenKeyboard(_THIS)
{
    int i;

    if (!ps3_osk.loaded) {
        return;
    }

    // Closes the dialog, waiting up to a second for it
    PS3_HideScreenKeyboard(_this, NULL);
    for (i = 0; i < 60 && ps3_osk.loaded; ++i) {
        cellSysutilCheckCallback();
        pumpScreenKeyboard(_this);
        sys_timer_usleep(16 * 1000);
    }
    SDL_zero(ps3_osk);
}

void
PS3_InitKeyboard(_THIS)
{
    SDL_DeviceData *data =
        (SDL_DeviceData *) _this->driverdata;

    // Init the PS3 Keyboard
    cellKbInit(1);

    data->keyboard_connected = SDL_FALSE;
}

void
PS3_QuitKeyboard(_THIS)
{
    cellKbEnd();
}

#endif /* SDL_VIDEO_DRIVER_PS3 */

/* vi: set ts=4 sw=4 expandtab: */
