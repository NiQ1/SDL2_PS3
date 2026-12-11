/*
  Simple DirectMedia Layer
  Copyright (C) 1997-2024 Sam Lantinga <slouken@libsdl.org>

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

// This file was created by Twilight. Licensed under LGPLv2.1+

#include "../../SDL_internal.h"
#include "../SDL_syslocale.h"
#include "SDL_assert.h"

#include <xtl.h>

void SDL_SYS_GetPreferredLocales(char *buf, size_t buflen)
{
	DWORD current_locale_int = 0;
	DWORD current_lang_int = 0;

    SDL_assert(buflen > 0);

	// Language and locale are different settings in Xbox
	current_locale_int = XGetLocale();
	current_lang_int = XGetLanguage();

	switch(current_lang_int) {
		case XC_LANGUAGE_ENGLISH:
			SDL_strlcpy(buf, "en", buflen);
			break;
		case XC_LANGUAGE_JAPANESE:
			SDL_strlcpy(buf, "ja", buflen);
			break;
		case XC_LANGUAGE_GERMAN:
			SDL_strlcpy(buf, "de", buflen);
			break;
		case XC_LANGUAGE_FRENCH:
			SDL_strlcpy(buf, "fr", buflen);
			break;
		case XC_LANGUAGE_SPANISH:
			SDL_strlcpy(buf, "es", buflen);
			break;
		case XC_LANGUAGE_ITALIAN:
			SDL_strlcpy(buf, "it", buflen);
			break;
		case XC_LANGUAGE_KOREAN:
			SDL_strlcpy(buf, "ko", buflen);
			break;
		case XC_LANGUAGE_TCHINESE:
			SDL_strlcpy(buf, "zh", buflen);
			break;
		case XC_LANGUAGE_PORTUGUESE:
			SDL_strlcpy(buf, "pt", buflen);
			break;
		case XC_LANGUAGE_SCHINESE_DEPRECATED:
			SDL_strlcpy(buf, "zh", buflen);
			break;
		case XC_LANGUAGE_POLISH:
			SDL_strlcpy(buf, "pl", buflen);
			break;
		case XC_LANGUAGE_RUSSIAN:
			SDL_strlcpy(buf, "ru", buflen);
			break;
		case XC_LANGUAGE_SWEDISH:
			SDL_strlcpy(buf, "sv", buflen);
			break;
		case XC_LANGUAGE_TURKISH:
			SDL_strlcpy(buf, "tr", buflen);
			break;
		case XC_LANGUAGE_BNORWEGIAN:
			SDL_strlcpy(buf, "nb", buflen);
			break;
		case XC_LANGUAGE_DUTCH:
			SDL_strlcpy(buf, "nl", buflen);
			break;
		case XC_LANGUAGE_SCHINESE:
			SDL_strlcpy(buf, "zh", buflen);
			break;
		default:
			// Shouldn't happen but default to English if it does
			SDL_strlcpy(buf, "en", buflen);
	}
	SDL_strlcat(buf, "_", buflen);

	// Yes, I know not all countries are listed. These are the countries
	// that the locale API can return. If your country isn't listed,
	// send your complaints to Microsoft.
    switch(current_locale_int) {
        case XC_LOCALE_AUSTRALIA:
            SDL_strlcat(buf, "AU", buflen);
            break;
        case XC_LOCALE_AUSTRIA:
            SDL_strlcat(buf, "AT", buflen);
            break;
        case XC_LOCALE_BELGIUM:
            SDL_strlcat(buf, "BE", buflen);
            break;
        case XC_LOCALE_BRAZIL:
            SDL_strlcat(buf, "BR", buflen);
            break;
        case XC_LOCALE_CANADA:
            SDL_strlcat(buf, "CA", buflen);
            break;
        case XC_LOCALE_CHILE:
            SDL_strlcat(buf, "CL", buflen);
            break;
        case XC_LOCALE_CHINA:
            SDL_strlcat(buf, "CN", buflen);
            break;
        case XC_LOCALE_COLOMBIA:
            SDL_strlcat(buf, "CO", buflen);
            break;
        case XC_LOCALE_CZECH_REPUBLIC:
            SDL_strlcat(buf, "CZ", buflen);
            break;
        case XC_LOCALE_DENMARK:
            SDL_strlcat(buf, "DK", buflen);
            break;
        case XC_LOCALE_FINLAND:
            SDL_strlcat(buf, "FI", buflen);
            break;
        case XC_LOCALE_FRANCE:
            SDL_strlcat(buf, "FR", buflen);
            break;
        case XC_LOCALE_GERMANY:
            SDL_strlcat(buf, "DE", buflen);
            break;
        case XC_LOCALE_GREECE:
            SDL_strlcat(buf, "GR", buflen);
            break;
        case XC_LOCALE_HONG_KONG:
            SDL_strlcat(buf, "HK", buflen);
            break;
        case XC_LOCALE_HUNGARY:
            SDL_strlcat(buf, "HU", buflen);
            break;
        case XC_LOCALE_INDIA:
            SDL_strlcat(buf, "IN", buflen);
            break;
        case XC_LOCALE_IRELAND:
            SDL_strlcat(buf, "IE", buflen);
            break;
        case XC_LOCALE_ITALY:
            SDL_strlcat(buf, "IT", buflen);
            break;
        case XC_LOCALE_JAPAN:
            SDL_strlcat(buf, "JP", buflen);
            break;
        case XC_LOCALE_KOREA:
            SDL_strlcat(buf, "KR", buflen);
            break;
        case XC_LOCALE_MEXICO:
            SDL_strlcat(buf, "MX", buflen);
            break;
        case XC_LOCALE_NETHERLANDS:
            SDL_strlcat(buf, "NL", buflen);
            break;
        case XC_LOCALE_NEW_ZEALAND:
            SDL_strlcat(buf, "NZ", buflen);
            break;
        case XC_LOCALE_NORWAY:
            SDL_strlcat(buf, "NO", buflen);
            break;
        case XC_LOCALE_POLAND:
            SDL_strlcat(buf, "PL", buflen);
            break;
        case XC_LOCALE_PORTUGAL:
            SDL_strlcat(buf, "PT", buflen);
            break;
        case XC_LOCALE_SINGAPORE:
            SDL_strlcat(buf, "SG", buflen);
            break;
        case XC_LOCALE_SLOVAK_REPUBLIC:
            SDL_strlcat(buf, "SK", buflen);
            break;
        case XC_LOCALE_SOUTH_AFRICA:
            SDL_strlcat(buf, "ZA", buflen);
            break;
        case XC_LOCALE_SPAIN:
            SDL_strlcat(buf, "ES", buflen);
            break;
        case XC_LOCALE_SWEDEN:
            SDL_strlcat(buf, "SE", buflen);
            break;
        case XC_LOCALE_SWITZERLAND:
            SDL_strlcat(buf, "CH", buflen);
            break;
        case XC_LOCALE_TAIWAN:
            SDL_strlcat(buf, "TW", buflen);
            break;
        case XC_LOCALE_GREAT_BRITAIN:
            SDL_strlcat(buf, "GB", buflen);
            break;
        case XC_LOCALE_UNITED_STATES:
            SDL_strlcat(buf, "US", buflen);
            break;
        case XC_LOCALE_RUSSIAN_FEDERATION:
            SDL_strlcat(buf, "RU", buflen);
            break;
        case XC_LOCALE_WORLD_WIDE:
            SDL_strlcat(buf, "XX", buflen);
            break;
        case XC_LOCALE_TURKEY:
            SDL_strlcat(buf, "TR", buflen);
            break;
        case XC_LOCALE_ARGENTINA:
            SDL_strlcat(buf, "AR", buflen);
            break;
        case XC_LOCALE_SAUDI_ARABIA:
            SDL_strlcat(buf, "SA", buflen);
            break;
        case XC_LOCALE_ISRAEL:
            SDL_strlcat(buf, "IL", buflen);
            break;
        case XC_LOCALE_UNITED_ARAB_EMIRATES:
            SDL_strlcat(buf, "AE", buflen);
            break;
        default:
            /* Unknown country: report just the language (drop the '_') */
            buf[SDL_strlen(buf) - 1] = '\0';
            break;
    }
}

/* vi: set ts=4 sw=4 expandtab: */
