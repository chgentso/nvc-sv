//
//  Copyright (C) 2026  Christos Gentsos
//
//  This program is free software: you can redistribute it and/or modify
//  it under the terms of the GNU General Public License as published by
//  the Free Software Foundation, either version 3 of the License, or
//  (at your option) any later version.
//
//  This program is distributed in the hope that it will be useful,
//  but WITHOUT ANY WARRANTY; without even the implied warranty of
//  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
//  GNU General Public License for more details.
//
//  You should have received a copy of the GNU General Public License
//  along with this program.  If not, see <http://www.gnu.org/licenses/>.
//

#include "util.h"
#include "protect.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#ifdef HAVE_MBEDTLS
#include <mbedtls/platform_util.h>
#include <mbedtls/version.h>
#endif

static char     **key_paths;
static unsigned   nkey_paths;
static unsigned   max_key_paths;

static void protect_zeroize(void *buf, size_t len)
{
#ifdef HAVE_MBEDTLS
   mbedtls_platform_zeroize(buf, len);
#else
   volatile unsigned char *p = buf;
   while (len--)
      *p++ = 0;
#endif
}

bool protect_available(void)
{
#ifdef HAVE_MBEDTLS
   return true;
#else
   return false;
#endif
}

const char *protect_version_str(void)
{
#ifdef HAVE_MBEDTLS
   return "mbedTLS " MBEDTLS_VERSION_STRING;
#else
   return NULL;
#endif
}

void protect_add_key_path(const char *path)
{
   assert(path != NULL);

   if (nkey_paths == max_key_paths) {
      max_key_paths = MAX(max_key_paths * 2, 4u);
      key_paths = xrealloc_array(key_paths, max_key_paths, sizeof(char *));
   }

   key_paths[nkey_paths++] = xstrdup(path);
}

unsigned protect_key_path_count(void)
{
   return nkey_paths;
}

const char *protect_key_path(unsigned n)
{
   assert(n < nkey_paths);
   return key_paths[n];
}

void protect_cleanup(void)
{
   for (unsigned i = 0; i < nkey_paths; i++) {
      protect_zeroize(key_paths[i], strlen(key_paths[i]));
      free(key_paths[i]);
   }

   free(key_paths);
   key_paths = NULL;
   nkey_paths = max_key_paths = 0;
}
