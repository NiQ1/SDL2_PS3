/* Xbox 360 replacement for src/share/win_utf8_io/win_utf8_io.c
 *
 * libFLAC routes file access through the *_utf8 wrappers whenever _WIN32 is
 * defined (see include/share/compat.h). The Windows implementation converts
 * the names to UTF-16 for the wide character APIs, which the XDK doesn't
 * have; XDK file names are plain ANSI, so these just call the CRT.
 */

#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <io.h>
#include "share/win_utf8_io.h"

size_t strlen_utf8(const char *str)
{
    return strlen(str);
}

int win_get_console_width(void)
{
    return 80;
}

int get_utf8_argv(int *argc, char ***argv)
{
    return 0; /* the arguments are already in the right encoding */
}

int printf_utf8(const char *format, ...)
{
    int ret;
    va_list argptr;
    va_start(argptr, format);
    ret = vprintf(format, argptr);
    va_end(argptr);
    return ret;
}

int fprintf_utf8(FILE *stream, const char *format, ...)
{
    int ret;
    va_list argptr;
    va_start(argptr, format);
    ret = vfprintf(stream, format, argptr);
    va_end(argptr);
    return ret;
}

int vfprintf_utf8(FILE *stream, const char *format, va_list argptr)
{
    return vfprintf(stream, format, argptr);
}

FILE *fopen_utf8(const char *filename, const char *mode)
{
    return fopen(filename, mode);
}

int stat64_utf8(const char *path, struct __stat64 *buffer)
{
    return _stat64(path, buffer);
}

int chmod_utf8(const char *filename, int pmode)
{
    return _chmod(filename, pmode);
}

int utime_utf8(const char *filename, struct utimbuf *times)
{
    return _utime(filename, (struct _utimbuf *)times);
}

int unlink_utf8(const char *filename)
{
    return _unlink(filename);
}

int rename_utf8(const char *oldname, const char *newname)
{
    return rename(oldname, newname);
}
