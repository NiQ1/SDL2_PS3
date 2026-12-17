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
#include "SDL_timer.h"
#include "../../events/SDL_keyboard_c.h"

#include <cell/keyboard.h>

#include "SDL_PS3keyboard_c.h"
#include "SDL_PS3video.h"

/* The keyboard is read in packet mode, which reports the keys held down, so
   key repeat is done here, like desktop systems do it by default */
#define PS3_KEY_REPEAT_DELAY    500 /* ms */
#define PS3_KEY_REPEAT_INTERVAL 33  /* ms */
#define PS3_MKEY_CTRL           0x11 /* left and right Ctrl bits of mkey */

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

void
PS3_PumpKeyboard(_THIS)
{
    SDL_DeviceData *data =
        (SDL_DeviceData *) _this->driverdata;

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
