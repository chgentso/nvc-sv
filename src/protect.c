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
#include "diag.h"
#include "protect.h"

#include <assert.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef HAVE_MBEDTLS
#include <mbedtls/aes.h>
#include <mbedtls/base64.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/des.h>
#include <mbedtls/entropy.h>
#include <mbedtls/md.h>
#include <mbedtls/pk.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/rsa.h>
#include <mbedtls/version.h>
#endif

// ---------------------------------------------------------------------------
// Global key store state
// ---------------------------------------------------------------------------

static char     **key_paths;
static unsigned   nkey_paths;
static unsigned   max_key_paths;
static unsigned   loaded_key_paths;
static bool       env_keys_loaded;
static bool       des_warned;

static protect_rights_t *interned_rights;
static unsigned          ninterned_rights;
static unsigned          max_interned_rights;

static uint32_t         *active_rights_stack;
static unsigned          nactive_rights;
static unsigned          max_active_rights;

#ifdef HAVE_MBEDTLS
typedef struct {
   char               *owner;      // NULL for bare PEM auto-match
   char               *name;       // NULL for bare PEM auto-match
   char               *source;     // File path (for diagnostics only)
   bool                is_sym;
   mbedtls_pk_context  pk;         // Valid when !is_sym
   unsigned char      *sym_key;    // Valid when is_sym
   size_t              sym_len;
} prot_key_t;

static prot_key_t *keys;
static unsigned    nkeys;
static unsigned    max_keys;

static bool                     rng_ready;
static mbedtls_entropy_context  rng_entropy;
static mbedtls_ctr_drbg_context rng_drbg;
#endif

// ---------------------------------------------------------------------------
// Low-level memory & string helpers
// ---------------------------------------------------------------------------

void protect_wipe(void *buf, size_t len)
{
   if (buf == NULL || len == 0)
      return;
#ifdef HAVE_MBEDTLS
   mbedtls_platform_zeroize(buf, len);
#else
   volatile unsigned char *p = buf;
   while (len--)
      *p++ = 0;
#endif
}

static bool ct_memeq(const unsigned char *a, const unsigned char *b, size_t n)
{
   unsigned diff = 0;
   for (size_t i = 0; i < n; i++)
      diff |= a[i] ^ b[i];
   return diff == 0;
}

static char *xasprintf_local(const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   char *res = xvasprintf(fmt, ap);
   va_end(ap);
   return res;
}

static char *str_dup_range(const char *s, size_t len)
{
   char *out = xmalloc(len + 1);
   if (len > 0)
      memcpy(out, s, len);
   out[len] = '\0';
   return out;
}

static char *str_trim_inplace(char *s)
{
   while (*s && isspace((unsigned char)*s))
      s++;
   size_t len = strlen(s);
   while (len > 0 && isspace((unsigned char)s[len - 1]))
      s[--len] = '\0';
   return s;
}

static char *str_lower_dup(const char *s)
{
   size_t len = strlen(s);
   char *out = xmalloc(len + 1);
   for (size_t i = 0; i < len; i++)
      out[i] = (char)tolower((unsigned char)s[i]);
   out[len] = '\0';
   return out;
}

static bool str_ieq(const char *a, const char *b)
{
   if (a == NULL || b == NULL)
      return a == b;
   while (*a && *b) {
      if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
         return false;
      a++;
      b++;
   }
   return *a == '\0' && *b == '\0';
}

static bool str_ends_with_i(const char *s, const char *suffix)
{
   size_t slen = strlen(s);
   size_t xlen = strlen(suffix);
   if (slen < xlen)
      return false;
   return str_ieq(s + slen - xlen, suffix);
}

static void set_error(char **err_out, const char *fmt, ...)
{
   if (err_out == NULL || *err_out != NULL)
      return;
   va_list ap;
   va_start(ap, fmt);
   *err_out = xvasprintf(fmt, ap);
   va_end(ap);
}

// ---------------------------------------------------------------------------
// Rights helpers
// ---------------------------------------------------------------------------

static void rights_add_viewport(protect_rights_t *r, const char *object,
                                const char *access)
{
   if (object == NULL || object[0] == '\0')
      return;

   for (unsigned i = 0; i < r->nviewports; i++) {
      if (strcmp(r->viewports[i].object, object) == 0) {
         free(r->viewports[i].access);
         r->viewports[i].access = access ? xstrdup(access) : xstrdup("read");
         return;
      }
   }

   r->viewports = xrealloc_array(r->viewports, r->nviewports + 1,
                                 sizeof(protect_viewport_t));
   r->viewports[r->nviewports].object = xstrdup(object);
   r->viewports[r->nviewports].access = access ? xstrdup(access) : xstrdup("read");
   r->nviewports++;
}

void protect_rights_copy(protect_rights_t *dst, const protect_rights_t *src)
{
   memset(dst, 0, sizeof(*dst));
   if (src == NULL)
      return;

   dst->flags = src->flags;
   dst->has_rights = src->has_rights;
   if (src->nviewports > 0) {
      dst->viewports = xcalloc_array(src->nviewports, sizeof(protect_viewport_t));
      dst->nviewports = src->nviewports;
      for (unsigned i = 0; i < src->nviewports; i++) {
         dst->viewports[i].object = xstrdup(src->viewports[i].object);
         dst->viewports[i].access = src->viewports[i].access
            ? xstrdup(src->viewports[i].access) : NULL;
      }
   }
}

void protect_rights_free(protect_rights_t *r)
{
   if (r == NULL)
      return;
   for (unsigned i = 0; i < r->nviewports; i++) {
      free(r->viewports[i].object);
      free(r->viewports[i].access);
   }
   free(r->viewports);
   memset(r, 0, sizeof(*r));
}

bool protect_rights_allows(const protect_rights_t *rights, protect_vis_t vis,
                           const char *member)
{
   if (rights == NULL)
      return false;

   uint32_t bit = 0;
   switch (vis) {
   case PROT_VIS_WAVES: bit = PROT_R_VIS_WAVES; break;
   case PROT_VIS_VPI:   bit = PROT_R_VIS_VPI;   break;
   case PROT_VIS_DEBUG: bit = PROT_R_VIS_DEBUG; break;
   case PROT_VIS_COVER: bit = PROT_R_VIS_COVER; break;
   }
   if (rights->flags & bit)
      return true;

   // Explicit viewport entries grant waves and VPI/VHPI access to that object
   if (member != NULL && (vis == PROT_VIS_WAVES || vis == PROT_VIS_VPI)) {
      for (unsigned i = 0; i < rights->nviewports; i++) {
         if (str_ieq(rights->viewports[i].object, member))
            return true;
      }
   }

   return false;
}

void protect_free_result(protect_result_t *res)
{
   if (res == NULL)
      return;
   if (res->plaintext != NULL) {
      protect_wipe(res->plaintext, res->plaintext_len + 1);
      free(res->plaintext);
   }
   free(res->error);
   protect_rights_free(&res->rights);
   memset(res, 0, sizeof(*res));
}

static bool rights_equal(const protect_rights_t *a, const protect_rights_t *b)
{
   if (a->flags != b->flags || a->has_rights != b->has_rights
       || a->nviewports != b->nviewports)
      return false;
   for (unsigned i = 0; i < a->nviewports; i++) {
      if (strcmp(a->viewports[i].object, b->viewports[i].object) != 0)
         return false;
      const char *aa = a->viewports[i].access ? a->viewports[i].access : "";
      const char *ba = b->viewports[i].access ? b->viewports[i].access : "";
      if (strcmp(aa, ba) != 0)
         return false;
   }
   return true;
}

uint32_t protect_intern_rights(const protect_rights_t *rights)
{
   if (rights == NULL)
      return 0;

   for (unsigned i = 0; i < ninterned_rights; i++) {
      if (rights_equal(&interned_rights[i], rights))
         return i + 1;
   }

   if (ninterned_rights == max_interned_rights) {
      max_interned_rights = MAX(max_interned_rights * 2, 8u);
      interned_rights = xrealloc_array(interned_rights, max_interned_rights,
                                       sizeof(protect_rights_t));
   }

   uint32_t id = ninterned_rights + 1;
   protect_rights_copy(&interned_rights[ninterned_rights++], rights);
   return id;
}

const protect_rights_t *protect_get_rights(uint32_t id)
{
   if (id == 0 || id > ninterned_rights)
      return NULL;
   return &interned_rights[id - 1];
}

void protect_push_active(uint32_t rights_id)
{
   if (nactive_rights == max_active_rights) {
      max_active_rights = MAX(max_active_rights * 2, 8u);
      active_rights_stack = xrealloc_array(active_rights_stack,
                                           max_active_rights,
                                           sizeof(uint32_t));
   }
   active_rights_stack[nactive_rights++] = rights_id;
}

void protect_pop_active(void)
{
   if (nactive_rights > 0)
      nactive_rights--;
}

uint32_t protect_active_rights(void)
{
   if (nactive_rights == 0)
      return 0;
   return active_rights_stack[nactive_rights - 1];
}

// ---------------------------------------------------------------------------
// Public version & key path API
// ---------------------------------------------------------------------------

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
   if (path[0] == '\0')
      return;

   if (nkey_paths == max_key_paths) {
      max_key_paths = MAX(max_key_paths * 2, 4u);
      key_paths = xrealloc_array(key_paths, max_key_paths, sizeof(char *));
   }

   key_paths[nkey_paths++] = xstrdup(path);
}

void protect_load_env(void)
{
   if (env_keys_loaded)
      return;
   env_keys_loaded = true;

   const char *env = getenv("NVC_PROTECT_KEYS");
   if (env == NULL || env[0] == '\0')
      return;

#ifdef _WIN32
   const char sep = ';';
#else
   const char sep = ':';
#endif

   const char *p = env;
   while (*p != '\0') {
      const char *end = strchr(p, sep);
      size_t len = end ? (size_t)(end - p) : strlen(p);
      if (len > 0) {
         char *entry = str_dup_range(p, len);
         char *trimmed = str_trim_inplace(entry);
         if (trimmed[0] != '\0')
            protect_add_key_path(trimmed);
         free(entry);
      }
      if (!end)
         break;
      p = end + 1;
   }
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
      protect_wipe(key_paths[i], strlen(key_paths[i]));
      free(key_paths[i]);
   }
   free(key_paths);
   key_paths = NULL;
   nkey_paths = max_key_paths = loaded_key_paths = 0;
   env_keys_loaded = false;
   des_warned = false;

   for (unsigned i = 0; i < ninterned_rights; i++)
      protect_rights_free(&interned_rights[i]);
   free(interned_rights);
   interned_rights = NULL;
   ninterned_rights = max_interned_rights = 0;

   free(active_rights_stack);
   active_rights_stack = NULL;
   nactive_rights = max_active_rights = 0;

#ifdef HAVE_MBEDTLS
   for (unsigned i = 0; i < nkeys; i++) {
      free(keys[i].owner);
      free(keys[i].name);
      free(keys[i].source);
      if (keys[i].is_sym) {
         protect_wipe(keys[i].sym_key, keys[i].sym_len);
         free(keys[i].sym_key);
      }
      else {
         mbedtls_pk_free(&keys[i].pk);
      }
   }
   free(keys);
   keys = NULL;
   nkeys = max_keys = 0;

   if (rng_ready) {
      mbedtls_ctr_drbg_free(&rng_drbg);
      mbedtls_entropy_free(&rng_entropy);
      rng_ready = false;
   }
#endif
}

// ---------------------------------------------------------------------------
// Encoding decoders: base64, uuencode, raw
// ---------------------------------------------------------------------------

static unsigned char *decode_base64(const char *src, size_t src_len,
                                    size_t *out_len, char **err_out)
{
   // Strip ASCII whitespace before decoding
   char *clean = xmalloc(src_len + 1);
   size_t clen = 0;
   for (size_t i = 0; i < src_len; i++) {
      unsigned char c = (unsigned char)src[i];
      if (!isspace(c))
         clean[clen++] = (char)c;
   }
   clean[clen] = '\0';

   if (clen == 0) {
      free(clean);
      *out_len = 0;
      return xcalloc(1);
   }

#ifdef HAVE_MBEDTLS
   size_t cap = (clen / 4) * 3 + 4;
   unsigned char *out = xmalloc(cap);
   size_t olen = 0;
   int rc = mbedtls_base64_decode(out, cap, &olen,
                                  (const unsigned char *)clean, clen);
   free(clean);
   if (rc != 0) {
      protect_wipe(out, cap);
      free(out);
      set_error(err_out, "invalid base64 data in IEEE 1735 envelope");
      return NULL;
   }
   *out_len = olen;
   return out;
#else
   // Standalone base64 fallback so unit tests work even without mbedTLS
   static const signed char b64tab[256] = {
      -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
      -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
      -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,
      52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-2,-1,-1,
      -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,
      15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
      -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,
      41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
      -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
      -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
      -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
      -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
      -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
      -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
      -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
      -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1
   };
   if ((clen % 4) != 0) {
      free(clean);
      set_error(err_out, "invalid base64 data in IEEE 1735 envelope");
      return NULL;
   }
   size_t cap = (clen / 4) * 3 + 4;
   unsigned char *out = xmalloc(cap);
   size_t olen = 0;
   for (size_t i = 0; i < clen; i += 4) {
      int a = b64tab[(unsigned char)clean[i]];
      int b = b64tab[(unsigned char)clean[i + 1]];
      int c = b64tab[(unsigned char)clean[i + 2]];
      int d = b64tab[(unsigned char)clean[i + 3]];
      if (a < 0 || b < 0 || c == -1 || d == -1) {
         free(clean);
         free(out);
         set_error(err_out, "invalid base64 data in IEEE 1735 envelope");
         return NULL;
      }
      if (c == -2 && d != -2) {
         free(clean);
         free(out);
         set_error(err_out, "invalid base64 padding in IEEE 1735 envelope");
         return NULL;
      }
      unsigned val = ((unsigned)a << 18) | ((unsigned)b << 12)
         | ((unsigned)(c < 0 ? 0 : c) << 6) | (unsigned)(d < 0 ? 0 : d);
      out[olen++] = (unsigned char)((val >> 16) & 0xff);
      if (c >= 0) out[olen++] = (unsigned char)((val >> 8) & 0xff);
      if (d >= 0) out[olen++] = (unsigned char)(val & 0xff);
   }
   free(clean);
   *out_len = olen;
   return out;
#endif
}

static unsigned uu_dec_char(unsigned char c)
{
   return (unsigned)((c - 0x20u) & 0x3fu);
}

static unsigned char *decode_uuencode(const char *src, size_t src_len,
                                      size_t *out_len, char **err_out)
{
   unsigned char *out = xmalloc(src_len + 4);
   size_t olen = 0;

   size_t pos = 0;
   while (pos < src_len) {
      // Find end of line
      size_t eol = pos;
      while (eol < src_len && src[eol] != '\n' && src[eol] != '\r')
         eol++;
      size_t line_len = eol - pos;
      const char *line = src + pos;

      pos = eol;
      while (pos < src_len && (src[pos] == '\n' || src[pos] == '\r'))
         pos++;

      if (line_len == 0)
         continue;
      if (line_len >= 6 && strncmp(line, "begin ", 6) == 0)
         continue;
      if (line_len == 3 && strncmp(line, "end", 3) == 0)
         break;

      unsigned char first = (unsigned char)line[0];
      if (first == '`' || first == ' ')
         break;
      if (first < 0x20 || first > 0x60) {
         protect_wipe(out, olen);
         free(out);
         set_error(err_out, "invalid uuencode length byte in IEEE 1735 envelope");
         return NULL;
      }

      unsigned nbytes = uu_dec_char(first);
      size_t needed_groups = (nbytes + 2) / 3;
      if (1 + needed_groups * 4 > line_len) {
         protect_wipe(out, olen);
         free(out);
         set_error(err_out, "truncated uuencode line in IEEE 1735 envelope");
         return NULL;
      }

      const unsigned char *p = (const unsigned char *)line + 1;
      for (unsigned rem = nbytes; rem > 0; p += 4) {
         unsigned c0 = uu_dec_char(p[0]);
         unsigned c1 = uu_dec_char(p[1]);
         unsigned c2 = uu_dec_char(p[2]);
         unsigned c3 = uu_dec_char(p[3]);

         if (rem >= 1) { out[olen++] = (unsigned char)((c0 << 2) | (c1 >> 4)); rem--; }
         if (rem >= 1) { out[olen++] = (unsigned char)((c1 << 4) | (c2 >> 2)); rem--; }
         if (rem >= 1) { out[olen++] = (unsigned char)((c2 << 6) | c3); rem--; }
      }
   }

   *out_len = olen;
   return out;
}

unsigned char *protect_decode_data(const char *enctype, const char *src,
                                   size_t src_len, size_t expected_bytes,
                                   size_t *out_len, char **err_out)
{
   unsigned char *out = NULL;
   size_t olen = 0;

   if (enctype == NULL || enctype[0] == '\0' || str_ieq(enctype, "base64")) {
      out = decode_base64(src, src_len, &olen, err_out);
   }
   else if (str_ieq(enctype, "uuencode") || str_ieq(enctype, "uue")
            || str_ieq(enctype, "uu")) {
      out = decode_uuencode(src, src_len, &olen, err_out);
   }
   else if (str_ieq(enctype, "raw") || str_ieq(enctype, "binary")
            || str_ieq(enctype, "identity") || str_ieq(enctype, "none")) {
      olen = src_len;
      out = xmalloc(olen + 1);
      if (olen > 0)
         memcpy(out, src, olen);
      out[olen] = '\0';
   }
   else {
      set_error(err_out, "sorry, IEEE 1735 encoding '%s' is not supported",
                enctype);
      return NULL;
   }

   if (out == NULL)
      return NULL;

   if (expected_bytes > 0) {
      if (olen < expected_bytes) {
         protect_wipe(out, olen);
         free(out);
         set_error(err_out,
                   "IEEE 1735 encoded block truncated (%zu < %zu bytes)",
                   olen, expected_bytes);
         return NULL;
      }
      olen = expected_bytes;
   }

   *out_len = olen;
   return out;
}

// ---------------------------------------------------------------------------
// Key store loader (mbedTLS)
// ---------------------------------------------------------------------------

#ifdef HAVE_MBEDTLS
static bool ensure_rng(char **err_out)
{
   if (rng_ready)
      return true;
   mbedtls_entropy_init(&rng_entropy);
   mbedtls_ctr_drbg_init(&rng_drbg);
   static const unsigned char pers[] = "nvc-sv-ieee1735";
   int rc = mbedtls_ctr_drbg_seed(&rng_drbg, mbedtls_entropy_func,
                                  &rng_entropy, pers, sizeof(pers) - 1);
   if (rc != 0) {
      mbedtls_ctr_drbg_free(&rng_drbg);
      mbedtls_entropy_free(&rng_entropy);
      set_error(err_out, "failed to seed cryptographic RNG (mbedTLS %d)", rc);
      return false;
   }
   rng_ready = true;
   return true;
}

static prot_key_t *alloc_key_slot(void)
{
   if (nkeys == max_keys) {
      max_keys = MAX(max_keys * 2, 8u);
      keys = xrealloc_array(keys, max_keys, sizeof(prot_key_t));
   }
   prot_key_t *k = &keys[nkeys++];
   memset(k, 0, sizeof(*k));
   return k;
}

static int hex_nibble(char c)
{
   if (c >= '0' && c <= '9') return c - '0';
   if (c >= 'a' && c <= 'f') return c - 'a' + 10;
   if (c >= 'A' && c <= 'F') return c - 'A' + 10;
   return -1;
}

static unsigned char *decode_hex(const char *hex, size_t *out_len)
{
   size_t slen = strlen(hex);
   char *clean = xmalloc(slen + 1);
   size_t clen = 0;
   for (size_t i = 0; i < slen; i++) {
      if (isspace((unsigned char)hex[i]) || hex[i] == ':' || hex[i] == '-')
         continue;
      clean[clen++] = hex[i];
   }
   clean[clen] = '\0';
   if (clen == 0 || (clen % 2) != 0) {
      free(clean);
      return NULL;
   }
   unsigned char *out = xmalloc(clen / 2);
   for (size_t i = 0; i < clen; i += 2) {
      int hi = hex_nibble(clean[i]);
      int lo = hex_nibble(clean[i + 1]);
      if (hi < 0 || lo < 0) {
         protect_wipe(out, clen / 2);
         free(out);
         free(clean);
         return NULL;
      }
      out[i / 2] = (unsigned char)((hi << 4) | lo);
   }
   free(clean);
   *out_len = clen / 2;
   return out;
}

static void parse_pem_header_comments(const char *path, char **owner_out,
                                      char **name_out)
{
   FILE *f = fopen(path, "rb");
   if (f == NULL)
      return;

   char line[512];
   while (fgets(line, sizeof(line), f) != NULL) {
      char *s = str_trim_inplace(line);
      if (strncmp(s, "-----BEGIN", 10) == 0)
         break;
      if (s[0] != '#')
         continue;
      s = str_trim_inplace(s + 1);
      char *eq = strchr(s, '=');
      if (eq == NULL)
         continue;
      *eq = '\0';
      char *k = str_trim_inplace(s);
      char *v = str_trim_inplace(eq + 1);
      size_t vlen = strlen(v);
      if (vlen >= 2 && ((v[0] == '"' && v[vlen - 1] == '"')
                        || (v[0] == '\'' && v[vlen - 1] == '\''))) {
         v[vlen - 1] = '\0';
         v++;
      }
      if (str_ieq(k, "keyowner") && *owner_out == NULL && v[0] != '\0')
         *owner_out = xstrdup(v);
      else if (str_ieq(k, "keyname") && *name_out == NULL && v[0] != '\0')
         *name_out = xstrdup(v);
   }
   fclose(f);
}

static void load_pem_key_file(const char *path, const char *owner,
                              const char *name)
{
   char *err = NULL;
   if (!ensure_rng(&err)) {
      free(err);
      return;
   }

   const char *pwd = getenv("NVC_PROTECT_PASSPHRASE");
   size_t pwd_len = (pwd != NULL) ? strlen(pwd) : 0;

   mbedtls_pk_context pk;
   mbedtls_pk_init(&pk);

   int rc = mbedtls_pk_parse_keyfile(&pk, path, pwd_len > 0 ? pwd : NULL,
                                     mbedtls_ctr_drbg_random, &rng_drbg);
   if (rc != 0) {
      mbedtls_pk_free(&pk);
      return;
   }

   if (!mbedtls_pk_can_do(&pk, MBEDTLS_PK_RSA)) {
      mbedtls_pk_free(&pk);
      return;
   }

   char *hdr_owner = NULL;
   char *hdr_name = NULL;
   if (owner == NULL && name == NULL)
      parse_pem_header_comments(path, &hdr_owner, &hdr_name);

   prot_key_t *k = alloc_key_slot();
   k->owner = owner ? xstrdup(owner) : hdr_owner;
   k->name = name ? xstrdup(name) : hdr_name;
   if (owner != NULL) free(hdr_owner);
   if (name != NULL) free(hdr_name);
   k->source = xstrdup(path);
   k->is_sym = false;
   k->pk = pk;
}

static char *resolve_relative_path(const char *base_file, const char *rel)
{
   if (rel[0] == '/'
#ifdef _WIN32
       || (isalpha((unsigned char)rel[0]) && rel[1] == ':')
#endif
       )
      return xstrdup(rel);

   const char *slash = strrchr(base_file, '/');
#ifdef _WIN32
   const char *bslash = strrchr(base_file, '\\');
   if (bslash && (!slash || bslash > slash))
      slash = bslash;
#endif
   if (slash == NULL)
      return xstrdup(rel);

   size_t dir_len = (size_t)(slash - base_file);
   return xasprintf_local("%.*s/%s", (int)dir_len, base_file, rel);
}

static void flush_toml_entry(const char *toml_path, char **owner, char **name,
                             char **priv_path, char **sym_hex)
{
   if (*sym_hex != NULL && (*sym_hex)[0] != '\0') {
      size_t slen = 0;
      unsigned char *raw = decode_hex(*sym_hex, &slen);
      if (raw != NULL && (slen == 8 || slen == 16 || slen == 24 || slen == 32)) {
         prot_key_t *k = alloc_key_slot();
         k->owner = *owner ? xstrdup(*owner) : NULL;
         k->name = *name ? xstrdup(*name) : NULL;
         k->source = xstrdup(toml_path);
         k->is_sym = true;
         k->sym_key = raw;
         k->sym_len = slen;
      }
      else if (raw != NULL) {
         protect_wipe(raw, slen);
         free(raw);
      }
   }
   else if (*priv_path != NULL && (*priv_path)[0] != '\0') {
      char *resolved = resolve_relative_path(toml_path, *priv_path);
      load_pem_key_file(resolved, *owner, *name);
      free(resolved);
   }

   free(*owner); *owner = NULL;
   free(*name); *name = NULL;
   free(*priv_path); *priv_path = NULL;
   if (*sym_hex != NULL)
      protect_wipe(*sym_hex, strlen(*sym_hex));
   free(*sym_hex); *sym_hex = NULL;
}

static void load_toml_manifest(const char *path)
{
   FILE *f = fopen(path, "rb");
   if (f == NULL)
      return;

   bool in_key = false;
   char *owner = NULL, *name = NULL, *priv_path = NULL, *sym_hex = NULL;
   char line[1024];

   while (fgets(line, sizeof(line), f) != NULL) {
      char *s = str_trim_inplace(line);
      if (s[0] == '\0' || s[0] == '#')
         continue;

      if (s[0] == '[') {
         if (in_key)
            flush_toml_entry(path, &owner, &name, &priv_path, &sym_hex);
         in_key = (strncmp(s, "[[key]]", 7) == 0);
         continue;
      }

      if (!in_key)
         continue;

      char *eq = strchr(s, '=');
      if (eq == NULL)
         continue;
      *eq = '\0';
      char *k = str_trim_inplace(s);
      char *v = str_trim_inplace(eq + 1);

      // Strip trailing comment outside quotes
      if (v[0] == '"' || v[0] == '\'') {
         char q = v[0];
         char *close = v + 1;
         while (*close && *close != q) {
            if (*close == '\\' && close[1] != '\0')
               close++;
            close++;
         }
         *close = '\0';
         v++;
      }
      else {
         char *hash = strchr(v, '#');
         if (hash != NULL) {
            *hash = '\0';
            v = str_trim_inplace(v);
         }
      }

      if (str_ieq(k, "keyowner")) {
         free(owner);
         owner = xstrdup(v);
      }
      else if (str_ieq(k, "keyname")) {
         free(name);
         name = xstrdup(v);
      }
      else if (str_ieq(k, "private_key")) {
         free(priv_path);
         priv_path = xstrdup(v);
      }
      else if (str_ieq(k, "symmetric_key_hex")) {
         if (sym_hex != NULL)
            protect_wipe(sym_hex, strlen(sym_hex));
         free(sym_hex);
         sym_hex = xstrdup(v);
      }
   }

   if (in_key)
      flush_toml_entry(path, &owner, &name, &priv_path, &sym_hex);

   protect_wipe(line, sizeof(line));
   fclose(f);
}

static void load_key_file(const char *path)
{
   if (str_ends_with_i(path, ".toml"))
      load_toml_manifest(path);
   else
      load_pem_key_file(path, NULL, NULL);
}

static void load_key_path(const char *path)
{
   struct stat st;
   if (stat(path, &st) != 0)
      return;

   if (S_ISDIR(st.st_mode)) {
      DIR *dir = opendir(path);
      if (dir == NULL)
         return;
      struct dirent *ent;
      while ((ent = readdir(dir)) != NULL) {
         if (ent->d_name[0] == '.')
            continue;
         if (!str_ends_with_i(ent->d_name, ".pem")
             && !str_ends_with_i(ent->d_name, ".key")
             && !str_ends_with_i(ent->d_name, ".toml"))
            continue;
         char *full = xasprintf_local("%s/%s", path, ent->d_name);
         struct stat fst;
         if (stat(full, &fst) == 0 && S_ISREG(fst.st_mode))
            load_key_file(full);
         free(full);
      }
      closedir(dir);
   }
   else if (S_ISREG(st.st_mode)) {
      load_key_file(path);
   }
}

static void ensure_keys_loaded(void)
{
   protect_load_env();
   while (loaded_key_paths < nkey_paths) {
      load_key_path(key_paths[loaded_key_paths]);
      loaded_key_paths++;
   }
}
#endif

// ---------------------------------------------------------------------------
// Cipher / digest / encoding lookup
// ---------------------------------------------------------------------------

typedef enum {
   SYM_UNKNOWN = 0,
   SYM_AES_128_CBC,
   SYM_AES_192_CBC,
   SYM_AES_256_CBC,
   SYM_3DES_CBC,
   SYM_DES_CBC,
} sym_cipher_t;

typedef enum {
   KEYM_UNKNOWN = 0,
   KEYM_RSA_V15,
   KEYM_RSA_OAEP,
   KEYM_RSA_OAEP_SHA1,
   KEYM_RSA_OAEP_SHA256,
} key_method_t;

static sym_cipher_t parse_sym_cipher(const char *s, size_t *key_len,
                                     size_t *block_len)
{
   if (s == NULL || s[0] == '\0')
      return SYM_UNKNOWN;

   if (str_ieq(s, "aes128-cbc") || str_ieq(s, "aes-128-cbc")
       || str_ieq(s, "aes128")) {
      *key_len = 16; *block_len = 16;
      return SYM_AES_128_CBC;
   }
   if (str_ieq(s, "aes192-cbc") || str_ieq(s, "aes-192-cbc")
       || str_ieq(s, "aes192")) {
      *key_len = 24; *block_len = 16;
      return SYM_AES_192_CBC;
   }
   if (str_ieq(s, "aes256-cbc") || str_ieq(s, "aes-256-cbc")
       || str_ieq(s, "aes256")) {
      *key_len = 32; *block_len = 16;
      return SYM_AES_256_CBC;
   }
   if (str_ieq(s, "3des-cbc") || str_ieq(s, "des-ede3-cbc")
       || str_ieq(s, "des3-cbc")) {
      *key_len = 24; *block_len = 8;
      return SYM_3DES_CBC;
   }
   if (str_ieq(s, "des-cbc")) {
      *key_len = 8; *block_len = 8;
      return SYM_DES_CBC;
   }
   return SYM_UNKNOWN;
}

static key_method_t parse_key_method(const char *s)
{
   if (s == NULL || s[0] == '\0')
      return KEYM_RSA_V15;
   if (str_ieq(s, "rsa") || str_ieq(s, "rsa-pkcs1-v15")
       || str_ieq(s, "rsa-v15") || str_ieq(s, "rsa15"))
      return KEYM_RSA_V15;
   if (str_ieq(s, "rsa-oaep"))
      return KEYM_RSA_OAEP;
   if (str_ieq(s, "rsa-oaep-sha256") || str_ieq(s, "rsa-oaep-256"))
      return KEYM_RSA_OAEP_SHA256;
   if (str_ieq(s, "rsa-oaep-sha1") || str_ieq(s, "rsa-oaep-1"))
      return KEYM_RSA_OAEP_SHA1;
   return KEYM_UNKNOWN;
}

#ifdef HAVE_MBEDTLS
static mbedtls_md_type_t parse_md_type(const char *s)
{
   if (s == NULL || s[0] == '\0')
      return MBEDTLS_MD_NONE;
   if (str_ieq(s, "sha256") || str_ieq(s, "sha-256"))
      return MBEDTLS_MD_SHA256;
   if (str_ieq(s, "sha512") || str_ieq(s, "sha-512"))
      return MBEDTLS_MD_SHA512;
   if (str_ieq(s, "sha1") || str_ieq(s, "sha-1"))
      return MBEDTLS_MD_SHA1;
   if (str_ieq(s, "md5"))
      return MBEDTLS_MD_MD5;
   return MBEDTLS_MD_NONE;
}
#endif

// ---------------------------------------------------------------------------
// Constant-time PKCS#7 unpadding & CBC decryption
// ---------------------------------------------------------------------------

#ifdef HAVE_MBEDTLS
static bool pkcs7_unpad_ct(const unsigned char *buf, size_t len,
                           size_t block_size, size_t *out_len)
{
   if (len == 0 || (len % block_size) != 0)
      return false;

   unsigned char pad = buf[len - 1];
   unsigned bad = 0;
   bad |= (unsigned)(pad == 0);
   bad |= (unsigned)(pad > block_size);

   size_t limit = len < block_size ? len : block_size;
   for (size_t i = 0; i < limit; i++) {
      // Branchless mask: 0xff when i < pad, else 0x00
      unsigned in_pad = (unsigned)(((int)i - (int)pad) >> 31) & 1u;
      unsigned mask = 0u - in_pad;
      bad |= (buf[len - 1 - i] ^ pad) & mask;
   }

   if (bad != 0)
      return false;

   *out_len = len - pad;
   return true;
}

static bool decrypt_cbc_block(sym_cipher_t cipher, const unsigned char *key,
                              size_t key_len, const unsigned char *in,
                              size_t in_len, unsigned char **out_buf,
                              size_t *out_len, char **err_out)
{
   size_t exp_key = 0, block_len = 0;
   switch (cipher) {
   case SYM_AES_128_CBC: exp_key = 16; block_len = 16; break;
   case SYM_AES_192_CBC: exp_key = 24; block_len = 16; break;
   case SYM_AES_256_CBC: exp_key = 32; block_len = 16; break;
   case SYM_3DES_CBC:    exp_key = 24; block_len = 8;  break;
   case SYM_DES_CBC:     exp_key = 8;  block_len = 8;  break;
   default: return false;
   }

   if (key_len != exp_key || in_len < block_len * 2
       || (in_len % block_len) != 0) {
      set_error(err_out, "failed to decrypt IEEE 1735 envelope");
      return false;
   }

   unsigned char iv[16];
   memcpy(iv, in, block_len);
   const unsigned char *ct = in + block_len;
   size_t ct_len = in_len - block_len;

   unsigned char *pt = xmalloc(ct_len + 1);
   int rc = -1;

   switch (cipher) {
   case SYM_AES_128_CBC:
   case SYM_AES_192_CBC:
   case SYM_AES_256_CBC:
      {
         mbedtls_aes_context aes;
         mbedtls_aes_init(&aes);
         rc = mbedtls_aes_setkey_dec(&aes, key, (unsigned)(key_len * 8));
         if (rc == 0)
            rc = mbedtls_aes_crypt_cbc(&aes, MBEDTLS_AES_DECRYPT, ct_len,
                                       iv, ct, pt);
         mbedtls_aes_free(&aes);
      }
      break;
   case SYM_3DES_CBC:
      {
         mbedtls_des3_context des3;
         mbedtls_des3_init(&des3);
         rc = mbedtls_des3_set3key_dec(&des3, key);
         if (rc == 0)
            rc = mbedtls_des3_crypt_cbc(&des3, MBEDTLS_DES_DECRYPT, ct_len,
                                        iv, ct, pt);
         mbedtls_des3_free(&des3);
      }
      break;
   case SYM_DES_CBC:
      {
         mbedtls_des_context des;
         mbedtls_des_init(&des);
         rc = mbedtls_des_setkey_dec(&des, key);
         if (rc == 0)
            rc = mbedtls_des_crypt_cbc(&des, MBEDTLS_DES_DECRYPT, ct_len,
                                       iv, ct, pt);
         mbedtls_des_free(&des);
      }
      break;
   default:
      break;
   }

   protect_wipe(iv, sizeof(iv));

   size_t pt_len = 0;
   if (rc != 0 || !pkcs7_unpad_ct(pt, ct_len, block_len, &pt_len)) {
      protect_wipe(pt, ct_len + 1);
      free(pt);
      set_error(err_out, "failed to decrypt IEEE 1735 envelope");
      return false;
   }

   // Wipe padding tail and NUL-terminate
   protect_wipe(pt + pt_len, ct_len - pt_len);
   pt[pt_len] = '\0';
   *out_buf = pt;
   *out_len = pt_len;
   return true;
}

static bool rsa_unwrap_one(mbedtls_pk_context *pk, key_method_t method,
                           const unsigned char *ct, size_t ct_len,
                           unsigned char *out, size_t out_cap,
                           size_t *out_len)
{
   char *err = NULL;
   if (!ensure_rng(&err)) {
      free(err);
      return false;
   }

   mbedtls_rsa_context *rsa = mbedtls_pk_rsa(*pk);
   if (rsa == NULL)
      return false;

   if (mbedtls_rsa_get_len(rsa) != ct_len)
      return false;

   int rc = -1;
   if (method == KEYM_RSA_V15) {
      mbedtls_rsa_set_padding(rsa, MBEDTLS_RSA_PKCS_V15, MBEDTLS_MD_NONE);
      rc = mbedtls_rsa_pkcs1_decrypt(rsa, mbedtls_ctr_drbg_random, &rng_drbg,
                                     out_len, ct, out, out_cap);
   }
   else if (method == KEYM_RSA_OAEP_SHA256) {
      mbedtls_rsa_set_padding(rsa, MBEDTLS_RSA_PKCS_V21, MBEDTLS_MD_SHA256);
      rc = mbedtls_rsa_pkcs1_decrypt(rsa, mbedtls_ctr_drbg_random, &rng_drbg,
                                     out_len, ct, out, out_cap);
   }
   else if (method == KEYM_RSA_OAEP_SHA1) {
      mbedtls_rsa_set_padding(rsa, MBEDTLS_RSA_PKCS_V21, MBEDTLS_MD_SHA1);
      rc = mbedtls_rsa_pkcs1_decrypt(rsa, mbedtls_ctr_drbg_random, &rng_drbg,
                                     out_len, ct, out, out_cap);
   }
   else if (method == KEYM_RSA_OAEP) {
      // Unspecified OAEP hash: try SHA-256 first, then SHA-1
      mbedtls_rsa_set_padding(rsa, MBEDTLS_RSA_PKCS_V21, MBEDTLS_MD_SHA256);
      rc = mbedtls_rsa_pkcs1_decrypt(rsa, mbedtls_ctr_drbg_random, &rng_drbg,
                                     out_len, ct, out, out_cap);
      if (rc != 0) {
         mbedtls_rsa_set_padding(rsa, MBEDTLS_RSA_PKCS_V21, MBEDTLS_MD_SHA1);
         rc = mbedtls_rsa_pkcs1_decrypt(rsa, mbedtls_ctr_drbg_random, &rng_drbg,
                                        out_len, ct, out, out_cap);
      }
   }

   return rc == 0;
}

static bool verify_digest(const char *method_name, const unsigned char *data,
                          size_t data_len, const unsigned char *expected,
                          size_t expected_len, char **err_out)
{
   mbedtls_md_type_t md_type = parse_md_type(method_name);
   if (md_type == MBEDTLS_MD_NONE) {
      set_error(err_out, "sorry, IEEE 1735 digest method '%s' is not supported",
                method_name ? method_name : "(none)");
      return false;
   }

   const mbedtls_md_info_t *info = mbedtls_md_info_from_type(md_type);
   if (info == NULL) {
      set_error(err_out, "sorry, IEEE 1735 digest method '%s' is not supported",
                method_name);
      return false;
   }

   size_t md_len = mbedtls_md_get_size(info);
   unsigned char actual[64];
   if (md_len > sizeof(actual) || mbedtls_md(info, data, data_len, actual) != 0) {
      set_error(err_out, "IEEE 1735 digest verification failed");
      return false;
   }

   bool ok = (expected_len == md_len) && ct_memeq(actual, expected, md_len);
   protect_wipe(actual, sizeof(actual));
   if (!ok) {
      set_error(err_out, "IEEE 1735 digest verification failed");
      return false;
   }
   return true;
}
#endif

// ---------------------------------------------------------------------------
// Rights expression evaluator (commonblock / toolblock / rights_block)
// ---------------------------------------------------------------------------

typedef struct {
   const char *p;
   const char *end;
   unsigned    depth;
   bool        err;
} rexpr_t;

static void rexpr_ws(rexpr_t *e)
{
   while (e->p < e->end && isspace((unsigned char)*e->p))
      e->p++;
}

static bool rexpr_match(rexpr_t *e, const char *tok)
{
   rexpr_ws(e);
   size_t n = strlen(tok);
   if ((size_t)(e->end - e->p) >= n && memcmp(e->p, tok, n) == 0) {
      e->p += n;
      return true;
   }
   return false;
}

typedef struct {
   bool  is_str;
   bool  bval;
   char *sval;
} rval_t;

static void rval_free(rval_t *v)
{
   free(v->sval);
   v->sval = NULL;
}

static bool rval_truthy(const rval_t *v)
{
   if (v->is_str)
      return str_ieq(v->sval, "true") || strcmp(v->sval, "1") == 0;
   return v->bval;
}

static rval_t rexpr_parse_or(rexpr_t *e);

static rval_t rexpr_parse_atom(rexpr_t *e)
{
   rval_t v = { 0 };
   if (e->err)
      return v;
   rexpr_ws(e);
   if (e->p >= e->end) {
      e->err = true;
      return v;
   }

   if (*e->p == '(') {
      if (++e->depth > 256) {
         e->depth--;
         e->err = true;
         return v;
      }
      e->p++;
      v = rexpr_parse_or(e);
      e->depth--;
      if (!rexpr_match(e, ")"))
         e->err = true;
      return v;
   }

   if (*e->p == '"' || *e->p == '\'') {
      char q = *e->p++;
      const char *start = e->p;
      while (e->p < e->end && *e->p != q)
         e->p++;
      if (e->p >= e->end) {
         e->err = true;
         return v;
      }
      v.is_str = true;
      v.sval = str_dup_range(start, (size_t)(e->p - start));
      e->p++;
      return v;
   }

   const char *start = e->p;
   while (e->p < e->end && (isalnum((unsigned char)*e->p)
                            || *e->p == '_' || *e->p == '-' || *e->p == '.'))
      e->p++;
   if (e->p == start) {
      e->err = true;
      return v;
   }
   char *id = str_dup_range(start, (size_t)(e->p - start));
   if (str_ieq(id, "true")) {
      v.is_str = false; v.bval = true;
      free(id);
   }
   else if (str_ieq(id, "false")) {
      v.is_str = false; v.bval = false;
      free(id);
   }
   else if (str_ieq(id, "activity")) {
      v.is_str = true; v.sval = xstrdup("simulation");
      free(id);
   }
   else if (str_ieq(id, "tool_name")) {
      v.is_str = true; v.sval = xstrdup("nvc-sv");
      free(id);
   }
   else if (str_ieq(id, "tool_version")) {
      v.is_str = true; v.sval = xstrdup(PACKAGE_VERSION);
      free(id);
   }
   else {
      v.is_str = true; v.sval = id;
   }
   return v;
}

static rval_t rexpr_parse_unary(rexpr_t *e)
{
   if (e->err)
      return (rval_t){ 0 };
   rexpr_ws(e);
   if (rexpr_match(e, "!")) {
      if (++e->depth > 256) {
         e->depth--;
         e->err = true;
         return (rval_t){ 0 };
      }
      rval_t v = rexpr_parse_unary(e);
      e->depth--;
      bool b = !rval_truthy(&v);
      rval_free(&v);
      return (rval_t){ .is_str = false, .bval = b };
   }
   return rexpr_parse_atom(e);
}

static rval_t rexpr_parse_cmp(rexpr_t *e)
{
   rval_t lhs = rexpr_parse_unary(e);
   rexpr_ws(e);
   bool is_eq = false;
   if (rexpr_match(e, "=="))
      is_eq = true;
   else if (rexpr_match(e, "!="))
      is_eq = false;
   else
      return lhs;

   rval_t rhs = rexpr_parse_unary(e);
   bool eq;
   if (lhs.is_str && rhs.is_str)
      eq = str_ieq(lhs.sval, rhs.sval);
   else
      eq = (rval_truthy(&lhs) == rval_truthy(&rhs));

   rval_free(&lhs);
   rval_free(&rhs);
   return (rval_t){ .is_str = false, .bval = is_eq ? eq : !eq };
}

static rval_t rexpr_parse_and(rexpr_t *e)
{
   rval_t lhs = rexpr_parse_cmp(e);
   while (rexpr_match(e, "&&")) {
      rval_t rhs = rexpr_parse_cmp(e);
      bool b = rval_truthy(&lhs) && rval_truthy(&rhs);
      rval_free(&lhs);
      rval_free(&rhs);
      lhs = (rval_t){ .is_str = false, .bval = b };
   }
   return lhs;
}

static rval_t rexpr_parse_or(rexpr_t *e)
{
   rval_t lhs = rexpr_parse_and(e);
   while (rexpr_match(e, "||")) {
      rval_t rhs = rexpr_parse_and(e);
      bool b = rval_truthy(&lhs) || rval_truthy(&rhs);
      rval_free(&lhs);
      rval_free(&rhs);
      lhs = (rval_t){ .is_str = false, .bval = b };
   }
   return lhs;
}

static rval_t rexpr_eval(const char *s, size_t len, bool *ok)
{
   rexpr_t e = { .p = s, .end = s + len, .err = false };
   rval_t v = rexpr_parse_or(&e);
   rexpr_ws(&e);
   if (rexpr_match(&e, "?")) {
      bool cond = rval_truthy(&v);
      rval_free(&v);
      rval_t tval = rexpr_parse_or(&e);
      if (!rexpr_match(&e, ":")) {
         e.err = true;
         rval_free(&tval);
         *ok = false;
         return (rval_t){ 0 };
      }
      rval_t fval = rexpr_parse_or(&e);
      v = cond ? tval : fval;
      rval_free(cond ? &fval : &tval);
   }
   rexpr_ws(&e);
   if (e.p != e.end)
      e.err = true;
   *ok = !e.err;
   return v;
}

static void apply_vis_value(protect_rights_t *r, const char *val, bool is_child)
{
   if (val == NULL || val[0] == '\0')
      return;

   if (str_ieq(val, "true") || str_ieq(val, "all")) {
      if (is_child)
         r->flags |= PROT_R_CHILD_VISIBLE;
      else
         r->flags |= PROT_R_VIS_WAVES | PROT_R_VIS_VPI
            | PROT_R_VIS_DEBUG | PROT_R_VIS_COVER;
      return;
   }
   if (str_ieq(val, "false") || str_ieq(val, "none")) {
      if (is_child)
         r->flags &= ~PROT_R_CHILD_VISIBLE;
      else
         r->flags &= ~(PROT_R_VIS_WAVES | PROT_R_VIS_VPI
                       | PROT_R_VIS_DEBUG | PROT_R_VIS_COVER);
      return;
   }

   // Comma-separated tokens: "waves,vpi,debug,coverage"
   char *low = str_lower_dup(val);
   if (strstr(low, "wave"))  r->flags |= PROT_R_VIS_WAVES;
   if (strstr(low, "vpi") || strstr(low, "vhpi") || strstr(low, "hdl"))
      r->flags |= PROT_R_VIS_VPI;
   if (strstr(low, "debug") || strstr(low, "dap"))
      r->flags |= PROT_R_VIS_DEBUG;
   if (strstr(low, "cov"))   r->flags |= PROT_R_VIS_COVER;
   if (is_child && strstr(low, "child"))
      r->flags |= PROT_R_CHILD_VISIBLE;
   free(low);
}

// ---------------------------------------------------------------------------
// Envelope / directive lexer helpers
// ---------------------------------------------------------------------------

static bool strip_protect_prefix(const char *line, size_t len,
                                 const char **rest_out, size_t *rest_len_out)
{
   size_t i = 0;
   while (i < len && isspace((unsigned char)line[i]))
      i++;
   if (i >= len || line[i] != '`')
      return false;
   i++;
   while (i < len && isspace((unsigned char)line[i]))
      i++;

   if (len - i >= 6 && strncasecmp(line + i, "pragma", 6) == 0
       && (i + 6 == len || isspace((unsigned char)line[i + 6]))) {
      i += 6;
      while (i < len && isspace((unsigned char)line[i]))
         i++;
   }

   if (len - i >= 7 && strncasecmp(line + i, "protect", 7) == 0
       && (i + 7 == len || isspace((unsigned char)line[i + 7]))) {
      i += 7;
      while (i < len && isspace((unsigned char)line[i]))
         i++;
      *rest_out = line + i;
      *rest_len_out = len - i;
      return true;
   }

   return false;
}

static char *parse_ident(const char **pp, const char *end)
{
   const char *p = *pp;
   while (p < end && isspace((unsigned char)*p))
      p++;
   const char *start = p;
   while (p < end && (isalnum((unsigned char)*p) || *p == '_'))
      p++;
   if (p == start) {
      *pp = p;
      return NULL;
   }
   *pp = p;
   return str_dup_range(start, (size_t)(p - start));
}

static char *parse_value_token(const char **pp, const char *end)
{
   const char *p = *pp;
   while (p < end && isspace((unsigned char)*p))
      p++;
   if (p >= end) {
      *pp = p;
      return xstrdup("");
   }
   if (*p == '"') {
      p++;
      char *buf = xmalloc((size_t)(end - p) + 1);
      size_t n = 0;
      while (p < end && *p != '"') {
         if (*p == '\\' && p + 1 < end) {
            p++;
            buf[n++] = *p++;
         }
         else {
            buf[n++] = *p++;
         }
      }
      buf[n] = '\0';
      if (p < end && *p == '"')
         p++;
      *pp = p;
      return buf;
   }
   const char *start = p;
   while (p < end && *p != ',' && *p != ')' && !isspace((unsigned char)*p))
      p++;
   *pp = p;
   return str_dup_range(start, (size_t)(p - start));
}

static void parse_encoding_spec(const char *p, const char *end,
                                char **enctype, size_t *bytes_out)
{
   while (p < end && isspace((unsigned char)*p))
      p++;
   if (p >= end || *p != '(')
      return;
   p++;

   while (p < end) {
      while (p < end && (isspace((unsigned char)*p) || *p == ','))
         p++;
      if (p >= end || *p == ')')
         break;
      char *k = parse_ident(&p, end);
      if (k == NULL)
         break;
      while (p < end && isspace((unsigned char)*p))
         p++;
      if (p < end && *p == '=') {
         p++;
         char *v = parse_value_token(&p, end);
         if (str_ieq(k, "enctype")) {
            free(*enctype);
            *enctype = v;
         }
         else if (str_ieq(k, "bytes")) {
            *bytes_out = (size_t)strtoull(v, NULL, 10);
            free(v);
         }
         else {
            free(v);
         }
      }
      free(k);
   }
}

static void parse_viewport_spec(const char *p, const char *end,
                                protect_rights_t *rights)
{
   while (p < end && isspace((unsigned char)*p))
      p++;
   if (p >= end || *p != '(')
      return;
   p++;

   char *obj = NULL, *acc = NULL;
   while (p < end) {
      while (p < end && (isspace((unsigned char)*p) || *p == ','))
         p++;
      if (p >= end || *p == ')')
         break;
      char *k = parse_ident(&p, end);
      if (k == NULL)
         break;
      while (p < end && isspace((unsigned char)*p))
         p++;
      if (p < end && *p == '=') {
         p++;
         char *v = parse_value_token(&p, end);
         if (str_ieq(k, "object")) {
            free(obj);
            obj = v;
         }
         else if (str_ieq(k, "access")) {
            free(acc);
            acc = v;
         }
         else {
            free(v);
         }
      }
      free(k);
   }
   if (obj != NULL)
      rights_add_viewport(rights, obj, acc);
   free(obj);
   free(acc);
}

static bool apply_control_directive(const char *sub_kw, const char *rhs,
                                    size_t rhs_len, bool in_toolblock,
                                    bool *toolblock_matches,
                                    protect_rights_t *rights,
                                    bool *decrypt_denied)
{
   if (str_ieq(sub_kw, "tool_name") && in_toolblock) {
      bool ok = false;
      rval_t v = rexpr_eval(rhs, rhs_len, &ok);
      if (!ok) {
         rval_free(&v);
         return false;
      }
      if (v.is_str && !str_ieq(v.sval, "nvc-sv")
          && !str_ieq(v.sval, "nvc") && strcmp(v.sval, "*") != 0)
         *toolblock_matches = false;
      rval_free(&v);
      return true;
   }

   if (in_toolblock && !*toolblock_matches)
      return true;

   bool ok = false;
   rval_t v = rexpr_eval(rhs, rhs_len, &ok);
   if (!ok) {
      rval_free(&v);
      return false;
   }

   if (str_ieq(sub_kw, "decryption") || str_ieq(sub_kw, "simulation")) {
      bool allow = rval_truthy(&v);
      if (!allow) {
         rights->flags &= ~PROT_R_DECRYPT;
         *decrypt_denied = true;
      }
      else {
         rights->flags |= PROT_R_DECRYPT;
      }
   }
   else if (str_ieq(sub_kw, "error_handling")) {
      if (v.is_str && str_ieq(v.sval, "delegated"))
         rights->flags |= PROT_R_ERROR_DELEGATED;
      else
         rights->flags &= ~PROT_R_ERROR_DELEGATED;
   }
   else if (str_ieq(sub_kw, "runtime_visibility")) {
      if (v.is_str)
         apply_vis_value(rights, v.sval, false);
      else
         apply_vis_value(rights, v.bval ? "all" : "none", false);
   }
   else if (str_ieq(sub_kw, "child_visibility")) {
      if (v.is_str)
         apply_vis_value(rights, v.sval, true);
      else
         apply_vis_value(rights, v.bval ? "all" : "none", true);
   }

   rval_free(&v);
   return true;
}

protect_status_t protect_eval_rights(const char *text, size_t len,
                                     protect_rights_t *rights, char **err_out)
{
   bool in_toolblock = false;
   bool toolblock_matches = true;
   bool decrypt_denied = false;

   size_t pos = 0;
   while (pos < len) {
      size_t eol = pos;
      while (eol < len && text[eol] != '\n' && text[eol] != '\r')
         eol++;
      const char *line = text + pos;
      size_t line_len = eol - pos;
      pos = eol;
      while (pos < len && (text[pos] == '\n' || text[pos] == '\r'))
         pos++;

      // Strip optional `protect / `pragma protect prefix
      const char *p = line;
      size_t plen = line_len;
      const char *rest = NULL;
      size_t rlen = 0;
      if (strip_protect_prefix(line, line_len, &rest, &rlen)) {
         p = rest;
         plen = rlen;
      }

      const char *end = p + plen;
      while (p < end && isspace((unsigned char)*p))
         p++;
      if (p >= end || *p == '#' || (p + 1 < end && p[0] == '-' && p[1] == '-')
          || (p + 1 < end && p[0] == '/' && p[1] == '/'))
         continue;

      while (p < end) {
         while (p < end && (isspace((unsigned char)*p) || *p == ','))
            p++;
         if (p >= end)
            break;

         char *kw = parse_ident(&p, end);
         if (kw == NULL)
            break;

         if (str_ieq(kw, "begin_commonblock")) {
            rights->has_rights = true;
            in_toolblock = false;
            toolblock_matches = true;
         }
         else if (str_ieq(kw, "end_commonblock")) {
            in_toolblock = false;
            toolblock_matches = true;
         }
         else if (str_ieq(kw, "begin_toolblock")) {
            rights->has_rights = true;
            in_toolblock = true;
            toolblock_matches = true;
         }
         else if (str_ieq(kw, "end_toolblock")) {
            in_toolblock = false;
            toolblock_matches = true;
         }
         else if (str_ieq(kw, "control")) {
            rights->has_rights = true;
            char *sub = parse_ident(&p, end);
            while (p < end && isspace((unsigned char)*p))
               p++;
            if (sub != NULL && p < end && *p == '=') {
               p++;
               const char *rhs = p;
               const char *rend = end;
               char quote = '\0';
               for (const char *q = rhs; q < end; q++) {
                  if (quote != '\0') {
                     if (*q == quote)
                        quote = '\0';
                  }
                  else if (*q == '"' || *q == '\'')
                     quote = *q;
                  else if (q + 1 < end
                           && ((q[0] == '-' && q[1] == '-')
                               || (q[0] == '/' && q[1] == '/'))) {
                     rend = q;
                     break;
                  }
               }
               // Take rest of line (up to any inline comment) as expression
               size_t rhs_len = (size_t)(rend - rhs);
               p = end;
               if (!apply_control_directive(sub, rhs, rhs_len, in_toolblock,
                                            &toolblock_matches, rights,
                                            &decrypt_denied)) {
                  set_error(err_out,
                            "invalid IEEE 1735 control expression for '%s'",
                            sub);
                  free(sub);
                  free(kw);
                  return PROTECT_ERR_SYNTAX;
               }
            }
            else {
               set_error(err_out, "invalid IEEE 1735 control directive syntax");
               free(sub);
               free(kw);
               return PROTECT_ERR_SYNTAX;
            }
            free(sub);
         }
         else if (str_ieq(kw, "viewport")) {
            rights->has_rights = true;
            while (p < end && isspace((unsigned char)*p))
               p++;
            if (p < end && *p == '=') {
               p++;
               const char *spec = p;
               while (p < end && *p != ')')
                  p++;
               if (p < end)
                  p++;
               if (!in_toolblock || toolblock_matches)
                  parse_viewport_spec(spec, p, rights);
            }
         }
         else if (str_ieq(kw, "license")) {
            free(kw);
            set_error(err_out,
                      "sorry, IEEE 1735 external license checks are not supported");
            return PROTECT_ERR_UNSUPPORTED;
         }
         free(kw);
      }
   }

   if (decrypt_denied && !(rights->flags & PROT_R_DECRYPT)) {
      set_error(err_out,
                "IEEE 1735 rights deny decryption for simulation");
      return PROTECT_ERR_RIGHTS_DENIED;
   }

   return PROTECT_OK;
}

// ---------------------------------------------------------------------------
// Envelope representation & parser
// ---------------------------------------------------------------------------

typedef struct {
   char   *owner;
   char   *name;
   char   *method;
   char   *enctype;
   size_t  expected_bytes;
   char   *payload;
   size_t  payload_len;
} env_key_block_t;

typedef struct {
   int              version;
   char            *cur_enctype;
   size_t           cur_bytes;

   env_key_block_t *key_blocks;
   unsigned         nkey_blocks;

   char            *data_owner;
   char            *data_name;
   char            *data_method;
   char            *data_enctype;
   size_t           data_bytes;
   char            *data_payload;
   size_t           data_payload_len;

   char            *digest_method;
   char            *digest_enctype;
   size_t           digest_bytes;
   char            *digest_payload;
   size_t           digest_payload_len;

   char            *rights_digest_method;
   char            *rights_digest_enctype;
   size_t           rights_digest_bytes;
   char            *rights_digest_payload;
   size_t           rights_digest_payload_len;

   text_buf_t      *rights_tb;
   bool             has_inline_rights;
} env_parsed_t;

static void env_free(env_parsed_t *e)
{
   free(e->cur_enctype);
   for (unsigned i = 0; i < e->nkey_blocks; i++) {
      free(e->key_blocks[i].owner);
      free(e->key_blocks[i].name);
      free(e->key_blocks[i].method);
      free(e->key_blocks[i].enctype);
      free(e->key_blocks[i].payload);
   }
   free(e->key_blocks);
   free(e->data_owner);
   free(e->data_name);
   free(e->data_method);
   free(e->data_enctype);
   free(e->data_payload);
   free(e->digest_method);
   free(e->digest_enctype);
   free(e->digest_payload);
   free(e->rights_digest_method);
   free(e->rights_digest_enctype);
   free(e->rights_digest_payload);
   if (e->rights_tb != NULL)
      tb_free(e->rights_tb);
   memset(e, 0, sizeof(*e));
}

static void append_payload(char **dst, size_t *dst_len, const char *line,
                           size_t line_len)
{
   size_t n = *dst_len + line_len + 1;
   *dst = xrealloc(*dst, n + 1);
   memcpy(*dst + *dst_len, line, line_len);
   (*dst)[*dst_len + line_len] = '\n';
   (*dst)[n] = '\0';
   *dst_len = n;
}

typedef enum {
   BLK_NONE = 0,
   BLK_KEY,
   BLK_DATA,
   BLK_DIGEST,
   BLK_RIGHTS_DIGEST,
   BLK_RIGHTS_TEXT,
} env_block_t;

static protect_status_t parse_envelope(const char *env_text, size_t len,
                                       env_parsed_t *env, char **err_out)
{
   memset(env, 0, sizeof(*env));
   env->cur_enctype = xstrdup("base64");
   env->rights_tb = tb_new();

   bool seen_begin = false;
   bool seen_end = false;
   env_block_t block = BLK_NONE;
   bool in_rights_block = false;

   char *pend_k_owner = NULL, *pend_k_name = NULL, *pend_k_method = NULL;
   env_key_block_t *cur_kb = NULL;

   size_t pos = 0;
   while (pos < len) {
      size_t eol = pos;
      while (eol < len && env_text[eol] != '\n' && env_text[eol] != '\r')
         eol++;
      const char *line = env_text + pos;
      size_t line_len = eol - pos;
      pos = eol;
      while (pos < len && (env_text[pos] == '\n' || env_text[pos] == '\r'))
         pos++;

      const char *rest = NULL;
      size_t rest_len = 0;
      if (!strip_protect_prefix(line, line_len, &rest, &rest_len)) {
         // Payload line belonging to the current block
         switch (block) {
         case BLK_KEY:
            if (cur_kb != NULL)
               append_payload(&cur_kb->payload, &cur_kb->payload_len,
                              line, line_len);
            break;
         case BLK_DATA:
            append_payload(&env->data_payload, &env->data_payload_len,
                           line, line_len);
            break;
         case BLK_DIGEST:
            append_payload(&env->digest_payload, &env->digest_payload_len,
                           line, line_len);
            break;
         case BLK_RIGHTS_DIGEST:
            append_payload(&env->rights_digest_payload,
                           &env->rights_digest_payload_len,
                           line, line_len);
            break;
         case BLK_RIGHTS_TEXT:
            tb_catn(env->rights_tb, line, line_len);
            tb_append(env->rights_tb, '\n');
            break;
         case BLK_NONE:
            break;
         }
         continue;
      }

      // Check if we're inside a plain rights block / commonblock / toolblock
      // and preserve the raw directive text for digest + evaluation.
      const char *p = rest;
      const char *end = rest + rest_len;

      // Peek first keyword to decide whether it closes the current block
      const char *peek = p;
      char *first_kw = parse_ident(&peek, end);
      if (first_kw == NULL)
         continue;

      if (in_rights_block) {
         if (str_ieq(first_kw, "end_rights_block")) {
            in_rights_block = false;
            block = BLK_NONE;
            free(first_kw);
            continue;
         }
         if (!str_ieq(first_kw, "rights_digest_block")
             && !str_ieq(first_kw, "end_protected")
             && !str_ieq(first_kw, "data_block")
             && !str_ieq(first_kw, "key_block")) {
            tb_catn(env->rights_tb, rest, rest_len);
            tb_append(env->rights_tb, '\n');
            free(first_kw);
            continue;
         }
         in_rights_block = false;
      }

      free(first_kw);
      block = BLK_NONE;

      while (p < end) {
         while (p < end && (isspace((unsigned char)*p) || *p == ','))
            p++;
         if (p >= end)
            break;

         char *kw = parse_ident(&p, end);
         if (kw == NULL)
            break;

         if (str_ieq(kw, "begin_protected")) {
            seen_begin = true;
         }
         else if (str_ieq(kw, "end_protected")) {
            seen_end = true;
            block = BLK_NONE;
         }
         else if (str_ieq(kw, "version")) {
            while (p < end && isspace((unsigned char)*p)) p++;
            if (p < end && *p == '=') {
               p++;
               char *v = parse_value_token(&p, end);
               env->version = atoi(v);
               free(v);
            }
         }
         else if (str_ieq(kw, "encoding")) {
            while (p < end && isspace((unsigned char)*p)) p++;
            if (p < end && *p == '=') {
               p++;
               const char *spec = p;
               while (p < end && *p != ')') p++;
               if (p < end) p++;
               env->cur_bytes = 0;
               parse_encoding_spec(spec, p, &env->cur_enctype, &env->cur_bytes);
            }
         }
         else if (str_ieq(kw, "key_keyowner")) {
            while (p < end && isspace((unsigned char)*p)) p++;
            if (p < end && *p == '=') {
               p++;
               free(pend_k_owner);
               pend_k_owner = parse_value_token(&p, end);
            }
         }
         else if (str_ieq(kw, "key_keyname")) {
            while (p < end && isspace((unsigned char)*p)) p++;
            if (p < end && *p == '=') {
               p++;
               free(pend_k_name);
               pend_k_name = parse_value_token(&p, end);
            }
         }
         else if (str_ieq(kw, "key_method")) {
            while (p < end && isspace((unsigned char)*p)) p++;
            if (p < end && *p == '=') {
               p++;
               free(pend_k_method);
               pend_k_method = parse_value_token(&p, end);
            }
         }
         else if (str_ieq(kw, "key_block")) {
            env->key_blocks = xrealloc_array(env->key_blocks,
                                             env->nkey_blocks + 1,
                                             sizeof(env_key_block_t));
            cur_kb = &env->key_blocks[env->nkey_blocks++];
            memset(cur_kb, 0, sizeof(*cur_kb));
            cur_kb->owner = pend_k_owner; pend_k_owner = NULL;
            cur_kb->name = pend_k_name; pend_k_name = NULL;
            cur_kb->method = pend_k_method; pend_k_method = NULL;
            cur_kb->enctype = xstrdup(env->cur_enctype);
            cur_kb->expected_bytes = env->cur_bytes;
            env->cur_bytes = 0;
            block = BLK_KEY;
         }
         else if (str_ieq(kw, "data_keyowner")) {
            while (p < end && isspace((unsigned char)*p)) p++;
            if (p < end && *p == '=') {
               p++;
               free(env->data_owner);
               env->data_owner = parse_value_token(&p, end);
            }
         }
         else if (str_ieq(kw, "data_keyname")) {
            while (p < end && isspace((unsigned char)*p)) p++;
            if (p < end && *p == '=') {
               p++;
               free(env->data_name);
               env->data_name = parse_value_token(&p, end);
            }
         }
         else if (str_ieq(kw, "data_method")) {
            while (p < end && isspace((unsigned char)*p)) p++;
            if (p < end && *p == '=') {
               p++;
               free(env->data_method);
               env->data_method = parse_value_token(&p, end);
            }
         }
         else if (str_ieq(kw, "data_block")) {
            free(env->data_enctype);
            env->data_enctype = xstrdup(env->cur_enctype);
            env->data_bytes = env->cur_bytes;
            env->cur_bytes = 0;
            free(env->data_payload);
            env->data_payload = NULL;
            env->data_payload_len = 0;
            block = BLK_DATA;
         }
         else if (str_ieq(kw, "digest_method")) {
            while (p < end && isspace((unsigned char)*p)) p++;
            if (p < end && *p == '=') {
               p++;
               free(env->digest_method);
               env->digest_method = parse_value_token(&p, end);
            }
         }
         else if (str_ieq(kw, "digest_block")) {
            free(env->digest_enctype);
            env->digest_enctype = xstrdup(env->cur_enctype);
            env->digest_bytes = env->cur_bytes;
            env->cur_bytes = 0;
            free(env->digest_payload);
            env->digest_payload = NULL;
            env->digest_payload_len = 0;
            block = BLK_DIGEST;
         }
         else if (str_ieq(kw, "rights_digest_method")) {
            while (p < end && isspace((unsigned char)*p)) p++;
            if (p < end && *p == '=') {
               p++;
               free(env->rights_digest_method);
               env->rights_digest_method = parse_value_token(&p, end);
            }
         }
         else if (str_ieq(kw, "rights_digest_block")) {
            free(env->rights_digest_enctype);
            env->rights_digest_enctype = xstrdup(env->cur_enctype);
            env->rights_digest_bytes = env->cur_bytes;
            env->cur_bytes = 0;
            free(env->rights_digest_payload);
            env->rights_digest_payload = NULL;
            env->rights_digest_payload_len = 0;
            block = BLK_RIGHTS_DIGEST;
         }
         else if (str_ieq(kw, "rights_block")) {
            env->has_inline_rights = true;
            in_rights_block = true;
            block = BLK_RIGHTS_TEXT;
         }
         else if (str_ieq(kw, "begin_commonblock")
                  || str_ieq(kw, "end_commonblock")
                  || str_ieq(kw, "begin_toolblock")
                  || str_ieq(kw, "end_toolblock")
                  || str_ieq(kw, "control")
                  || str_ieq(kw, "viewport")) {
            env->has_inline_rights = true;
            tb_catn(env->rights_tb, rest, rest_len);
            tb_append(env->rights_tb, '\n');
            p = end;
         }
         else {
            // Skip value if present (author, author_info, encrypt_agent, ...)
            while (p < end && isspace((unsigned char)*p)) p++;
            if (p < end && *p == '=') {
               p++;
               while (p < end && isspace((unsigned char)*p)) p++;
               if (p < end && *p == '(') {
                  int depth = 1;
                  p++;
                  while (p < end && depth > 0) {
                     if (*p == '(') depth++;
                     else if (*p == ')') depth--;
                     p++;
                  }
               }
               else {
                  char *v = parse_value_token(&p, end);
                  free(v);
               }
            }
         }

         free(kw);
      }
   }

   free(pend_k_owner);
   free(pend_k_name);
   free(pend_k_method);

   if (!seen_begin || !seen_end) {
      set_error(err_out, "unterminated IEEE 1735 protected envelope");
      return PROTECT_ERR_SYNTAX;
   }
   if (env->data_payload == NULL || env->data_method == NULL) {
      set_error(err_out, "IEEE 1735 protected envelope is missing data_block");
      return PROTECT_ERR_SYNTAX;
   }
   return PROTECT_OK;
}

// ---------------------------------------------------------------------------
// Main decryption entry point
// ---------------------------------------------------------------------------

static void emit_protect_diag(diag_level_t lvl, loc_t loc, const char *msg)
{
   diag_t *d = diag_new(lvl, loc_invalid_p(&loc) ? NULL : &loc);
   diag_show_source(d, false);
   diag_printf(d, "%s", msg);
   diag_emit(d);
}

static char *format_missing_keys_error(const env_parsed_t *env)
{
   text_buf_t *tb = tb_new();
   tb_cat(tb, "no matching key for IEEE 1735 protected envelope");
   if (env->nkey_blocks > 0) {
      tb_cat(tb, " (envelope accepts: ");
      for (unsigned i = 0; i < env->nkey_blocks; i++) {
         if (i > 0) tb_cat(tb, ", ");
         tb_printf(tb, "(keyowner=\"%s\", keyname=\"%s\")",
                   env->key_blocks[i].owner ? env->key_blocks[i].owner : "",
                   env->key_blocks[i].name ? env->key_blocks[i].name : "");
      }
      tb_cat(tb, ")");
   }
   else if (env->data_owner != NULL || env->data_name != NULL) {
      tb_printf(tb, " (requires symmetric key owner=\"%s\", name=\"%s\")",
                env->data_owner ? env->data_owner : "",
                env->data_name ? env->data_name : "");
   }
   tb_cat(tb, "; supply a key with --protect-key or NVC_PROTECT_KEYS");
   return tb_claim(tb);
}

protect_status_t protect_decrypt_envelope(const char *env_text, size_t len,
                                          bool is_vhdl, loc_t env_loc,
                                          bool emit_diag,
                                          protect_result_t *out)
{
   (void)is_vhdl;
   memset(out, 0, sizeof(*out));
   // Strict black-box default (owner decision §10.4)
   out->rights.flags = PROT_R_DECRYPT;

#ifndef HAVE_MBEDTLS
   (void)env_text;
   (void)len;
   out->status = PROTECT_ERR_NO_CRYPTO;
   out->error = xstrdup("sorry, IEEE 1735 decryption requires a build with mbedTLS");
   if (emit_diag)
      emit_protect_diag(DIAG_ERROR, env_loc, out->error);
   return out->status;
#else
   env_parsed_t env;
   protect_status_t st = parse_envelope(env_text, len, &env, &out->error);
   if (st != PROTECT_OK) {
      env_free(&env);
      out->status = st;
      if (emit_diag)
         emit_protect_diag(DIAG_ERROR, env_loc, out->error);
      return st;
   }

   // Check rights_digest_block (if present) over inline rights text
   if (env.rights_digest_payload != NULL && env.rights_digest_method != NULL) {
      size_t rd_len = 0;
      unsigned char *rd_raw = protect_decode_data(
         env.rights_digest_enctype, env.rights_digest_payload,
         env.rights_digest_payload_len, env.rights_digest_bytes,
         &rd_len, &out->error);
      if (rd_raw == NULL) {
         env_free(&env);
         out->status = PROTECT_ERR_DIGEST;
         if (emit_diag)
            emit_protect_diag(DIAG_ERROR, env_loc, out->error);
         return out->status;
      }
      const char *rt = tb_get(env.rights_tb);
      bool ok = verify_digest(env.rights_digest_method,
                              (const unsigned char *)rt, strlen(rt),
                              rd_raw, rd_len, &out->error);
      protect_wipe(rd_raw, rd_len);
      free(rd_raw);
      if (!ok) {
         env_free(&env);
         out->status = PROTECT_ERR_DIGEST;
         if (emit_diag)
            emit_protect_diag(DIAG_ERROR, env_loc, out->error);
         return out->status;
      }
   }

   // Evaluate inline rights block before decrypting
   if (env.has_inline_rights) {
      const char *rt = tb_get(env.rights_tb);
      st = protect_eval_rights(rt, strlen(rt), &out->rights, &out->error);
      if (st != PROTECT_OK) {
         env_free(&env);
         out->status = st;
         if (emit_diag)
            emit_protect_diag(DIAG_ERROR, env_loc, out->error);
         return st;
      }
   }

   // Validate symmetric cipher
   size_t sym_key_len = 0, block_len = 0;
   sym_cipher_t sym = parse_sym_cipher(env.data_method, &sym_key_len, &block_len);
   if (sym == SYM_UNKNOWN) {
      out->error = xasprintf_local(
         "sorry, IEEE 1735 cipher '%s' is not supported", env.data_method);
      env_free(&env);
      out->status = PROTECT_ERR_UNSUPPORTED;
      if (emit_diag)
         emit_protect_diag(DIAG_ERROR, env_loc, out->error);
      return out->status;
   }
   if (sym == SYM_DES_CBC && !des_warned && emit_diag) {
      des_warned = true;
      emit_protect_diag(DIAG_NOTE, env_loc,
                        "IEEE 1735 envelope uses deprecated des-cbc cipher");
   }

   // Validate key_block methods upfront (unless a different supported one matches)
   ensure_keys_loaded();

   unsigned char session_key[64];
   memset(session_key, 0, sizeof(session_key));
   bool have_session_key = false;
   bool matched_any_key = false;

   if (env.nkey_blocks > 0) {
      // Pass 1: exact (keyowner, keyname) match
      for (unsigned bi = 0; bi < env.nkey_blocks && !have_session_key; bi++) {
         env_key_block_t *kb = &env.key_blocks[bi];
         key_method_t km = parse_key_method(kb->method);
         if (km == KEYM_UNKNOWN)
            continue;

         size_t kb_len = 0;
         unsigned char *kb_raw = protect_decode_data(
            kb->enctype, kb->payload ? kb->payload : "", kb->payload_len,
            kb->expected_bytes, &kb_len, NULL);
         if (kb_raw == NULL)
            continue;

         for (unsigned ki = 0; ki < nkeys && !have_session_key; ki++) {
            prot_key_t *k = &keys[ki];
            if (k->is_sym || k->owner == NULL || k->name == NULL)
               continue;
            if (!str_ieq(k->owner, kb->owner) || !str_ieq(k->name, kb->name))
               continue;
            matched_any_key = true;
            size_t unwrapped_len = 0;
            if (rsa_unwrap_one(&k->pk, km, kb_raw, kb_len,
                               session_key, sizeof(session_key), &unwrapped_len)
                && unwrapped_len == sym_key_len) {
               have_session_key = true;
            }
         }
         protect_wipe(kb_raw, kb_len);
         free(kb_raw);
      }

      // Pass 2: bare PEM fallback (keys without owner/name metadata)
      for (unsigned bi = 0; bi < env.nkey_blocks && !have_session_key; bi++) {
         env_key_block_t *kb = &env.key_blocks[bi];
         key_method_t km = parse_key_method(kb->method);
         if (km == KEYM_UNKNOWN)
            continue;

         size_t kb_len = 0;
         unsigned char *kb_raw = protect_decode_data(
            kb->enctype, kb->payload ? kb->payload : "", kb->payload_len,
            kb->expected_bytes, &kb_len, NULL);
         if (kb_raw == NULL)
            continue;

         for (unsigned ki = 0; ki < nkeys && !have_session_key; ki++) {
            prot_key_t *k = &keys[ki];
            if (k->is_sym || k->owner != NULL || k->name != NULL)
               continue;
            mbedtls_rsa_context *rsa = mbedtls_pk_rsa(k->pk);
            if (rsa == NULL || mbedtls_rsa_get_len(rsa) != kb_len)
               continue;
            matched_any_key = true;
            size_t unwrapped_len = 0;
            if (rsa_unwrap_one(&k->pk, km, kb_raw, kb_len,
                               session_key, sizeof(session_key), &unwrapped_len)
                && unwrapped_len == sym_key_len) {
               have_session_key = true;
            }
         }
         protect_wipe(kb_raw, kb_len);
         free(kb_raw);
      }

      // Check if failure was solely an unsupported key_method
      if (!have_session_key && !matched_any_key) {
         bool any_supported = false;
         for (unsigned bi = 0; bi < env.nkey_blocks; bi++) {
            if (parse_key_method(env.key_blocks[bi].method) != KEYM_UNKNOWN)
               any_supported = true;
         }
         if (!any_supported && env.key_blocks[0].method != NULL) {
            out->error = xasprintf_local(
               "sorry, IEEE 1735 key method '%s' is not supported",
               env.key_blocks[0].method);
            env_free(&env);
            out->status = PROTECT_ERR_UNSUPPORTED;
            if (emit_diag)
               emit_protect_diag(DIAG_ERROR, env_loc, out->error);
            return out->status;
         }
      }
   }
   else {
      // Direct symmetric key (v1 self-encrypted envelope without key_block)
      for (unsigned ki = 0; ki < nkeys; ki++) {
         prot_key_t *k = &keys[ki];
         if (!k->is_sym || k->sym_len != sym_key_len)
            continue;
         if (env.data_owner != NULL && k->owner != NULL
             && !str_ieq(k->owner, env.data_owner))
            continue;
         if (env.data_name != NULL && k->name != NULL
             && !str_ieq(k->name, env.data_name))
            continue;
         memcpy(session_key, k->sym_key, sym_key_len);
         have_session_key = true;
         matched_any_key = true;
         break;
      }
   }

   if (!have_session_key) {
      protect_wipe(session_key, sizeof(session_key));
      if (!matched_any_key) {
         out->error = format_missing_keys_error(&env);
         out->status = PROTECT_ERR_NO_KEY;
      }
      else {
         out->error = xstrdup("failed to decrypt IEEE 1735 envelope");
         out->status = PROTECT_ERR_DECRYPT;
      }
      env_free(&env);
      if (emit_diag)
         emit_protect_diag(DIAG_ERROR, env_loc, out->error);
      return out->status;
   }

   // Decode data_block payload
   size_t ct_len = 0;
   unsigned char *ct = protect_decode_data(env.data_enctype, env.data_payload,
                                           env.data_payload_len, env.data_bytes,
                                           &ct_len, &out->error);
   if (ct == NULL) {
      protect_wipe(session_key, sizeof(session_key));
      env_free(&env);
      out->status = PROTECT_ERR_DECRYPT;
      if (emit_diag)
         emit_protect_diag(DIAG_ERROR, env_loc, out->error);
      return out->status;
   }

   // Decrypt data_block (constant-time PKCS#7 padding check)
   unsigned char *pt = NULL;
   size_t pt_len = 0;
   bool dec_ok = decrypt_cbc_block(sym, session_key, sym_key_len,
                                   ct, ct_len, &pt, &pt_len, &out->error);
   protect_wipe(session_key, sizeof(session_key));
   protect_wipe(ct, ct_len);
   free(ct);

   if (!dec_ok) {
      env_free(&env);
      out->status = PROTECT_ERR_DECRYPT;
      if (emit_diag)
         emit_protect_diag(DIAG_ERROR, env_loc, out->error);
      return out->status;
   }

   // Verify digest_block over decrypted plaintext (when present)
   if (env.digest_payload != NULL && env.digest_method != NULL) {
      size_t dg_len = 0;
      unsigned char *dg_raw = protect_decode_data(
         env.digest_enctype, env.digest_payload, env.digest_payload_len,
         env.digest_bytes, &dg_len, &out->error);
      if (dg_raw == NULL) {
         protect_wipe(pt, pt_len + 1);
         free(pt);
         env_free(&env);
         out->status = PROTECT_ERR_DIGEST;
         if (emit_diag)
            emit_protect_diag(DIAG_ERROR, env_loc, out->error);
         return out->status;
      }
      bool ok = verify_digest(env.digest_method, pt, pt_len,
                              dg_raw, dg_len, &out->error);
      protect_wipe(dg_raw, dg_len);
      free(dg_raw);
      if (!ok) {
         protect_wipe(pt, pt_len + 1);
         free(pt);
         env_free(&env);
         out->status = PROTECT_ERR_DIGEST;
         if (emit_diag)
            emit_protect_diag(DIAG_ERROR, env_loc, out->error);
         return out->status;
      }
   }

   env_free(&env);
   out->plaintext = (char *)pt;
   out->plaintext_len = pt_len;
   out->status = PROTECT_OK;
   return PROTECT_OK;
#endif
}
