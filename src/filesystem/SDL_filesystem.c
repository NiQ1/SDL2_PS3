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

#include "../SDL_internal.h"

/* SDL 3's filesystem operations, from its src/filesystem/SDL_filesystem.c,
   for storage. The path functions that SDL 2 already has are still in each
   platform's SDL_sysfilesystem.c. */

#include "SDL_sysfilesystem.h"

SDL_bool SDL_RemovePath(const char *path)
{
    if (!path) {
        SDL_InvalidParamError("path");
        return SDL_FALSE;
    }
    return SDL_SYS_RemovePath(path);
}

SDL_bool SDL_RenamePath(const char *oldpath, const char *newpath)
{
    if (!oldpath) {
        SDL_InvalidParamError("oldpath");
        return SDL_FALSE;
    }
    if (!newpath) {
        SDL_InvalidParamError("newpath");
        return SDL_FALSE;
    }
    return SDL_SYS_RenamePath(oldpath, newpath);
}

SDL_bool SDL_CopyFile(const char *oldpath, const char *newpath)
{
    if (!oldpath) {
        SDL_InvalidParamError("oldpath");
        return SDL_FALSE;
    }
    if (!newpath) {
        SDL_InvalidParamError("newpath");
        return SDL_FALSE;
    }
    return SDL_SYS_CopyFile(oldpath, newpath);
}

SDL_bool SDL_CreateDirectory(const char *path)
{
    SDL_bool retval;

    if (!path) {
        SDL_InvalidParamError("path");
        return SDL_FALSE;
    }

    retval = SDL_SYS_CreateDirectory(path);
    if (!retval && *path) {  /* maybe we're missing parent directories? */
        char *parents = SDL_strdup(path);
        size_t slen;
        char *ptr;

        if (!parents) {
            return SDL_FALSE;  /* oh well. */
        }

        /* in case there was a separator at the end of the path and it was
           upsetting something, chop it off. */
        slen = SDL_strlen(parents);
#ifdef SDL_FSOPS_WINDOWS
        if ((parents[slen - 1] == '/') || (parents[slen - 1] == '\\'))
#else
        if (parents[slen - 1] == '/')
#endif
        {
            parents[slen - 1] = '\0';
            retval = SDL_SYS_CreateDirectory(parents);
        }

        if (!retval) {
            for (ptr = parents; *ptr; ptr++) {
                const char ch = *ptr;
                SDL_bool issep;
#ifdef SDL_FSOPS_WINDOWS
                issep = ((ch == '/') || (ch == '\\')) ? SDL_TRUE : SDL_FALSE;
                if (issep && ((ptr - parents) == 2) && (parents[1] == ':')) {
                    continue;  /* it's just the drive letter, skip it. */
                }
#else
                issep = (ch == '/') ? SDL_TRUE : SDL_FALSE;
                if (issep && ((ptr - parents) == 0)) {
                    continue; /* it's just the root directory, skip it. */
                }
#endif

                if (issep) {
                    *ptr = '\0';
                    /* (this does not fail if the path already exists as a directory.) */
                    retval = SDL_SYS_CreateDirectory(parents);
                    if (!retval) {  /* still failing when making parents? Give up. */
                        break;
                    }
                    *ptr = ch;
                }
            }

            /* last chance: did it work this time? */
            retval = SDL_SYS_CreateDirectory(parents);
        }

        SDL_free(parents);
    }
    return retval;
}

SDL_bool SDL_EnumerateDirectory(const char *path, SDL_EnumerateDirectoryCallback callback, void *userdata)
{
    if (!path) {
        SDL_InvalidParamError("path");
        return SDL_FALSE;
    }
    if (!callback) {
        SDL_InvalidParamError("callback");
        return SDL_FALSE;
    }
    return SDL_SYS_EnumerateDirectory(path, callback, userdata);
}

SDL_bool SDL_GetPathInfo(const char *path, SDL_PathInfo *info)
{
    SDL_PathInfo dummy;

    if (!info) {
        info = &dummy;
    }
    SDL_zerop(info);

    if (!path) {
        SDL_InvalidParamError("path");
        return SDL_FALSE;
    }
    return SDL_SYS_GetPathInfo(path, info);
}

char *SDL_GetCurrentDirectory(void)
{
    return SDL_SYS_GetCurrentDirectory();
}

static SDL_bool EverythingMatch(const char *pattern, const char *str, SDL_bool *matched_to_dir)
{
    SDL_assert(pattern == NULL);
    SDL_assert(str != NULL);
    SDL_assert(matched_to_dir != NULL);

    *matched_to_dir = SDL_TRUE;
    return SDL_TRUE;  /* everything matches! */
}

/* this is just '*' and '?', with '/' matching nothing. */
static SDL_bool WildcardMatch(const char *pattern, const char *str, SDL_bool *matched_to_dir)
{
    const char *str_backtrack = NULL;
    const char *pattern_backtrack = NULL;
    char sch_backtrack = 0;
    char sch = *str;
    char pch = *pattern;

    SDL_assert(pattern != NULL);
    SDL_assert(str != NULL);
    SDL_assert(matched_to_dir != NULL);

    while (sch) {
        if (pch == '*') {
            str_backtrack = str;
            pattern_backtrack = ++pattern;
            sch_backtrack = sch;
            pch = *pattern;
        } else if (pch == sch) {
            if (pch == '/') {
                str_backtrack = pattern_backtrack = NULL;
            }
            sch = *(++str);
            pch = *(++pattern);
        } else if ((pch == '?') && (sch != '/')) {  /* end of string (checked at `while`) or path separator do not match '?'. */
            sch = *(++str);
            pch = *(++pattern);
        } else if (!pattern_backtrack || (sch_backtrack == '/')) { /* we didn't have a match. Are we in a '*' and NOT on a path separator? Keep going. Otherwise, fail. */
            *matched_to_dir = SDL_FALSE;
            return SDL_FALSE;
        } else {  /* still here? Wasn't a match, but we're definitely in a '*' pattern. */
            str = ++str_backtrack;
            pattern = pattern_backtrack;
            sch_backtrack = sch;
            sch = *str;
            pch = *pattern;
        }

#ifdef SDL_FSOPS_WINDOWS
        if (sch == '\\') {
            sch = '/';
        }
#endif
    }

    /* '*' at the end can be ignored, they are allowed to match nothing. */
    while (pch == '*') {
        pch = *(++pattern);
    }

    *matched_to_dir = (pch == '/') ? SDL_TRUE : SDL_FALSE;  /* end of string and the pattern failed at a '/'? We should descend into this directory. */

    return (pch == '\0') ? SDL_TRUE : SDL_FALSE;  /* survived the whole pattern? That's a match! */
}

/* SDL 3 folds all of Unicode, with tables SDL 2 doesn't have; this folds the
   letters A to Z, and leaves the rest as it is. */
static char *CaseFoldUtf8String(const char *fname)
{
    char *result = SDL_strdup(fname);
    char *ptr;

    if (result) {
        for (ptr = result; *ptr; ++ptr) {
            if (*ptr >= 'A' && *ptr <= 'Z') {
                *ptr += 'a' - 'A';
            }
        }
    }
    return result;
}

typedef struct GlobDirCallbackData
{
    SDL_bool (*matcher)(const char *pattern, const char *str, SDL_bool *matched_to_dir);
    const char *pattern;
    int num_entries;
    SDL_GlobFlags flags;
    SDL_GlobEnumeratorFunc enumerator;
    SDL_GlobGetPathInfoFunc getpathinfo;
    void *fsuserdata;
    size_t basedirlen;
    /* the matched paths, one after the other with their terminators; SDL 3
       uses a dynamic memory stream, which SDL 2 doesn't have */
    char *strings;
    size_t strings_len;
    size_t strings_max;
} GlobDirCallbackData;

static SDL_bool GlobAddString(GlobDirCallbackData *data, const char *str, size_t slen)
{
    if (data->strings_len + slen > data->strings_max) {
        size_t newmax = data->strings_max ? data->strings_max * 2 : 1024;
        char *ptr;

        while (data->strings_len + slen > newmax) {
            newmax *= 2;
        }
        ptr = (char *)SDL_realloc(data->strings, newmax);
        if (!ptr) {
            SDL_OutOfMemory();
            return SDL_FALSE;
        }
        data->strings = ptr;
        data->strings_max = newmax;
    }
    SDL_memcpy(data->strings + data->strings_len, str, slen);
    data->strings_len += slen;
    return SDL_TRUE;
}

static SDL_EnumerationResult SDLCALL GlobDirectoryCallback(void *userdata, const char *dirname, const char *fname)
{
    GlobDirCallbackData *data = (GlobDirCallbackData *) userdata;
    char *fullpath = NULL;
    char *folded = NULL;
    SDL_bool matched_to_dir = SDL_FALSE;
    SDL_bool matched;
    SDL_EnumerationResult result = SDL_ENUM_CONTINUE;  /* keep enumerating by default. */

    SDL_assert(userdata != NULL);
    SDL_assert(dirname != NULL);
    SDL_assert(fname != NULL);

    /* !!! FIXME: if we're careful, we can keep a single buffer in `data` that we push and pop paths off the end of as we walk the tree,
       !!! FIXME: and only casefold the new pieces instead of allocating and folding full paths for all of this. */

    if (SDL_asprintf(&fullpath, "%s%s", dirname, fname) < 0) {
        return SDL_ENUM_FAILURE;
    }

    if (data->flags & SDL_GLOB_CASEINSENSITIVE) {
        folded = CaseFoldUtf8String(fullpath);
        if (!folded) {
            SDL_free(fullpath);
            return SDL_ENUM_FAILURE;
        }
    }

    matched = data->matcher(data->pattern, (folded ? folded : fullpath) + data->basedirlen, &matched_to_dir);
    SDL_free(folded);

    if (matched) {
        const char *subpath = fullpath + data->basedirlen;
        const size_t slen = SDL_strlen(subpath) + 1;
        if (!GlobAddString(data, subpath, slen)) {
            SDL_free(fullpath);
            return SDL_ENUM_FAILURE;  /* stop enumerating, return failure to the app. */
        }
        data->num_entries++;
    }

    if (matched_to_dir) {
        SDL_PathInfo info;
        if (data->getpathinfo(fullpath, &info, data->fsuserdata) && (info.type == SDL_PATHTYPE_DIRECTORY)) {
            if (!data->enumerator(fullpath, GlobDirectoryCallback, data, data->fsuserdata)) {
                result = SDL_ENUM_FAILURE;
            }
        }
    }

    SDL_free(fullpath);

    return result;
}

char **SDL_InternalGlobDirectory(const char *path, const char *pattern, SDL_GlobFlags flags, int *count, SDL_GlobEnumeratorFunc enumerator, SDL_GlobGetPathInfoFunc getpathinfo, void *userdata)
{
    int dummycount;
    char *pathcpy = NULL;
    size_t pathlen;
    char *folded = NULL;
    GlobDirCallbackData data;
    char **result = NULL;

    if (!count) {
        count = &dummycount;
    }
    *count = 0;

    if (!path) {
        SDL_InvalidParamError("path");
        return NULL;
    }

    /* if path ends with any slash, chop them off, so we don't confuse the pattern matcher later. */
    pathlen = SDL_strlen(path);
    if ((pathlen > 1) && ((path[pathlen-1] == '/') || (path[pathlen-1] == '\\'))) {
        char *ptr;

        pathcpy = SDL_strdup(path);
        if (!pathcpy) {
            return NULL;
        }
        ptr = &pathcpy[pathlen-1];
        while ((ptr > pathcpy) && ((*ptr == '/') || (*ptr == '\\'))) {
            *(ptr--) = '\0';
            --pathlen;
        }
        path = pathcpy;
    }

    if (!pattern) {
        flags &= ~SDL_GLOB_CASEINSENSITIVE;  /* avoid some unnecessary allocations and work later. */
    }

    if (flags & SDL_GLOB_CASEINSENSITIVE) {
        SDL_assert(pattern != NULL);
        folded = CaseFoldUtf8String(pattern);
        if (!folded) {
            SDL_free(pathcpy);
            return NULL;
        }
    }

    SDL_zero(data);

    if (!pattern) {
        data.matcher = EverythingMatch;  /* no pattern? Everything matches. */
    } else {
        data.matcher = WildcardMatch;
    }

    data.pattern = folded ? folded : pattern;
    data.flags = flags;
    data.enumerator = enumerator;
    data.getpathinfo = getpathinfo;
    data.fsuserdata = userdata;

    data.basedirlen = 0;
    if (*path) {
        if (SDL_strcmp(path, "/") == 0 || SDL_strcmp(path, "\\") == 0) {
            data.basedirlen = 1;
        } else {
            data.basedirlen = pathlen + 1; /* +1 for the '/' we'll be adding. */
        }
    }

    if (data.enumerator(path, GlobDirectoryCallback, &data, data.fsuserdata)) {
        const size_t buflen = data.strings_len + ((data.num_entries + 1) * sizeof (char *));  /* +1 for NULL terminator at end of array. */
        result = (char **) SDL_malloc(buflen);
        if (result) {
            if (data.num_entries > 0) {
                char *ptr = (char *) (result + (data.num_entries + 1));
                int i;

                SDL_memcpy(ptr, data.strings, data.strings_len);
                for (i = 0; i < data.num_entries; i++) {
                    result[i] = ptr;
                    ptr += SDL_strlen(ptr) + 1;
                }
            }
            result[data.num_entries] = NULL;  /* NULL terminate the list. */
            *count = data.num_entries;
        } else {
            SDL_OutOfMemory();
        }
    }

    SDL_free(data.strings);
    SDL_free(folded);
    SDL_free(pathcpy);

    return result;
}

/* vi: set ts=4 sw=4 expandtab: */
