#ifndef CATA_LUA_SCRIPT_FILE_H
#define CATA_LUA_SCRIPT_FILE_H

#include <stdio.h>
#if defined(LUA_USE_WINDOWS)
#include <errno.h>
#include <stdlib.h>
#include <windows.h>
#endif

/* Lua opens scripts as text, then reopens bytecode in binary mode. */
static FILE *open_script_file(const char *filename, FILE *previous) {
#if defined(LUA_USE_WINDOWS)
  int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, filename, -1, NULL, 0);
  if (count > 0) {
    wchar_t *path = (wchar_t *)malloc((size_t)count * sizeof(*path));
    FILE *result;
    if (path == NULL) {
      if (previous != NULL) fclose(previous);
      errno = ENOMEM;
      return NULL;
    }
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, filename, -1, path, count);
    result = previous ? _wfreopen(path, L"rb", previous) : _wfopen(path, L"r");
    free(path);
    return result;
  }
#endif
  return previous ? freopen(filename, "rb", previous) : fopen(filename, "r");
}

#endif
