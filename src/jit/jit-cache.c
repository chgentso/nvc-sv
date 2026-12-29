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
#include "array.h"
#include "hash.h"
#include "ident.h"
#include "jit/jit-cache.h"
#include "jit/jit-exits.h"
#include "jit/jit-priv.h"
#include "option.h"
#include "rt/structs.h"
#include "sha256.h"
#include "svsim/svsim.h"
#include "thread.h"

#include <assert.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#if defined(__linux__) || defined(__FreeBSD__)
#include <elf.h>
#include <link.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#endif

#ifdef __MINGW32__
#define WIN32_LEAN_AND_MEAN
#include <direct.h>
#include <io.h>
#include <windows.h>
#ifndef O_BINARY
#define O_BINARY _O_BINARY
#endif
typedef CRITICAL_SECTION   cache_mutex_t;
typedef CONDITION_VARIABLE cache_cond_t;
static inline void cache_mutex_init(cache_mutex_t *m)    { InitializeCriticalSection(m); }
static inline void cache_mutex_destroy(cache_mutex_t *m) { DeleteCriticalSection(m); }
static inline void cache_mutex_lock(cache_mutex_t *m)    { EnterCriticalSection(m); }
static inline void cache_mutex_unlock(cache_mutex_t *m)  { LeaveCriticalSection(m); }
static inline void cache_cond_init(cache_cond_t *c)      { InitializeConditionVariable(c); }
static inline void cache_cond_destroy(cache_cond_t *c)   { (void)c; }
static inline void cache_cond_broadcast(cache_cond_t *c) { WakeAllConditionVariable(c); }
static inline void cache_cond_wait(cache_cond_t *c, cache_mutex_t *m) {
   SleepConditionVariableCS(c, m, INFINITE);
}
static SRWLOCK cache_publish_lock = SRWLOCK_INIT;
static inline void cache_publish_acquire(void) { AcquireSRWLockExclusive(&cache_publish_lock); }
static inline void cache_publish_release(void) { ReleaseSRWLockExclusive(&cache_publish_lock); }
#else
#include <pthread.h>
#ifndef O_BINARY
#define O_BINARY 0
#endif
typedef pthread_mutex_t cache_mutex_t;
typedef pthread_cond_t  cache_cond_t;
static inline void cache_mutex_init(cache_mutex_t *m)    { pthread_mutex_init(m, NULL); }
static inline void cache_mutex_destroy(cache_mutex_t *m) { pthread_mutex_destroy(m); }
static inline void cache_mutex_lock(cache_mutex_t *m)    { pthread_mutex_lock(m); }
static inline void cache_mutex_unlock(cache_mutex_t *m)  { pthread_mutex_unlock(m); }
static inline void cache_cond_init(cache_cond_t *c)      { pthread_cond_init(c, NULL); }
static inline void cache_cond_destroy(cache_cond_t *c)   { pthread_cond_destroy(c); }
static inline void cache_cond_broadcast(cache_cond_t *c) { pthread_cond_broadcast(c); }
static inline void cache_cond_wait(cache_cond_t *c, cache_mutex_t *m) {
   pthread_cond_wait(c, m);
}
static pthread_mutex_t cache_publish_lock = PTHREAD_MUTEX_INITIALIZER;
static inline void cache_publish_acquire(void) { pthread_mutex_lock(&cache_publish_lock); }
static inline void cache_publish_release(void) { pthread_mutex_unlock(&cache_publish_lock); }
#endif

#define JIT_CACHE_MAGIC     UINT32_C(0x4e56434a)   // "NVCJ"
#define JIT_CACHE_MAX_SIZE  (256u * 1024u * 1024u)
#define JIT_CACHE_STALE_SEC 3600

#define JIT_HINT_MAGIC      UINT32_C(0x4e564348)   // "NVCH"
#define JIT_HINT_VERSION    3
#define JIT_HINT_MAX        (1u << 18)
#define JIT_HINT_FILE       "hints"

typedef struct {
   uint32_t magic;
   uint16_t abi_version;
   uint16_t header_size;
   uint8_t  key_hash[32];
   uint64_t payload_size;
   uint8_t  payload_hash[32];
} jit_cache_hdr_t;

STATIC_ASSERT(sizeof(jit_cache_hdr_t) == 80);

struct _jit_cache {
   nvc_lock_t         lock;
   char              *dir;
   char              *opt_dir_snap;
   bool               enabled;
   char              *triple;
   char              *cpu;
   char              *features;
   char              *build_fp;
   jit_cache_cfg_t    cfg;
   uint64_t           writes;
   uint64_t           session_bytes;
   uint64_t           tmp_seq;
   int                evicting;
   cache_mutex_t      inflight_mtx;
   cache_cond_t       inflight_cv;
   A(jit_cache_key_t) inflight;
   bool               hints_loaded;
   uint64_t          *hint_tab;
   size_t             hint_tabsz;
   size_t             hint_count;
   A(uint64_t)        hint_new;
   bool               env_digest_ok;
   uint8_t            env_digest[32];
};

void jit_cache_sha256(const void *data, size_t len, uint8_t out[32])
{
   sha256_hash(data, len, out);
}

void jit_cache_hex(const jit_cache_key_t *key, char out[65])
{
   static const char hex[] = "0123456789abcdef";
   for (int i = 0; i < 32; i++) {
      out[i * 2 + 0] = hex[(key->bytes[i] >> 4) & 0xf];
      out[i * 2 + 1] = hex[key->bytes[i] & 0xf];
   }
   out[64] = '\0';
}

static char *format_hex_id(const char *prefix, const uint8_t *bytes, size_t len)
{
   static const char hex[] = "0123456789abcdef";
   const size_t plen = strlen(prefix);
   char *out = xmalloc(plen + len * 2 + 1);
   memcpy(out, prefix, plen);
   for (size_t i = 0; i < len; i++) {
      out[plen + i * 2 + 0] = hex[(bytes[i] >> 4) & 0xf];
      out[plen + i * 2 + 1] = hex[bytes[i] & 0xf];
   }
   out[plen + len * 2] = '\0';
   return out;
}

#if defined(__linux__) || defined(__FreeBSD__)
static int elf_build_id_cb(struct dl_phdr_info *info, size_t size, void *data)
{
   (void)size;
   if (info->dlpi_name != NULL && info->dlpi_name[0] != '\0')
      return 0;   // Main executable only

   char **out = data;
   for (ElfW(Half) i = 0; i < info->dlpi_phnum; i++) {
      const ElfW(Phdr) *ph = &(info->dlpi_phdr[i]);
      if (ph->p_type != PT_NOTE || ph->p_memsz == 0)
         continue;

      const uint8_t *base = (const uint8_t *)(info->dlpi_addr + ph->p_vaddr);
      const size_t align = (ph->p_align == 8) ? 8 : 4;
      size_t off = 0;
      while (off + sizeof(ElfW(Nhdr)) <= ph->p_memsz) {
         ElfW(Nhdr) nh;
         memcpy(&nh, base + off, sizeof(nh));
         off += sizeof(nh);

         const size_t name_off = off;
         const size_t name_step = (nh.n_namesz + align - 1) & ~(align - 1);
         if (name_step < nh.n_namesz || name_off + name_step > ph->p_memsz)
            break;

         const size_t desc_off = name_off + name_step;
         const size_t desc_step = (nh.n_descsz + align - 1) & ~(align - 1);
         if (desc_step < nh.n_descsz || desc_off + nh.n_descsz > ph->p_memsz)
            break;

         if (nh.n_type == NT_GNU_BUILD_ID && nh.n_namesz == 4
             && memcmp(base + name_off, "GNU\0", 4) == 0 && nh.n_descsz > 0) {
            *out = format_hex_id("elf-build-id:", base + desc_off, nh.n_descsz);
            return 1;
         }

         if (desc_off + desc_step > ph->p_memsz)
            break;
         off = desc_off + desc_step;
      }
   }

   return 1;
}
#endif

char *jit_cache_file_id(const char *path)
{
   if (path == NULL || *path == '\0')
      return NULL;

   int fd = open(path, O_RDONLY | O_BINARY);
   if (fd < 0)
      return NULL;

   sha256_t ctx;
   sha256_init(&ctx);

   uint8_t buf[65536];
   for (;;) {
      ssize_t n = read(fd, buf, sizeof(buf));
      if (n < 0) {
         if (errno == EINTR)
            continue;
         close(fd);
         return NULL;
      }
      if (n == 0)
         break;
      sha256_update(&ctx, buf, (size_t)n);
   }

   close(fd);

   uint8_t digest[32];
   sha256_final(&ctx, digest);
   return format_hex_id("file-sha256:", digest, sizeof(digest));
}

const char *jit_cache_binary_id(void)
{
   static char *cached = NULL;

   INIT_ONCE({
#if defined(__linux__) || defined(__FreeBSD__)
      dl_iterate_phdr(elf_build_id_cb, &cached);
#elif defined(__APPLE__)
      const struct mach_header_64 *hdr =
         (const struct mach_header_64 *)_dyld_get_image_header(0);
      if (hdr != NULL && hdr->magic == MH_MAGIC_64) {
         const uint8_t *p = (const uint8_t *)(hdr + 1);
         for (uint32_t i = 0; i < hdr->ncmds; i++) {
            const struct load_command *lc = (const struct load_command *)p;
            if (lc->cmd == LC_UUID && lc->cmdsize >= sizeof(struct uuid_command)) {
               const struct uuid_command *uc = (const struct uuid_command *)p;
               cached = format_hex_id("macho-uuid:", uc->uuid, sizeof(uc->uuid));
               break;
            }
            p += lc->cmdsize;
         }
      }
#elif defined(__MINGW32__)
      const uint8_t *base = (const uint8_t *)GetModuleHandleA(NULL);
      if (base != NULL) {
         const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)base;
         if (dos->e_magic == IMAGE_DOS_SIGNATURE) {
            const IMAGE_NT_HEADERS *nt =
               (const IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
            if (nt->Signature == IMAGE_NT_SIGNATURE) {
               cached = xasprintf("pe:%08lx-%08lx-%08lx",
                                  (unsigned long)nt->FileHeader.TimeDateStamp,
                                  (unsigned long)nt->OptionalHeader.SizeOfImage,
                                  (unsigned long)nt->OptionalHeader.CheckSum);
            }
         }
      }
#endif
      if (cached == NULL) {
         LOCAL_TEXT_BUF tb = tb_new();
         if (get_exe_path(tb))
            cached = jit_cache_file_id(tb_get(tb));
      }
      if (cached == NULL)
         cached = xstrdup("");
   });

   return cached;
}

static inline void hash_u8(sha256_t *ctx, uint8_t v)
{
   sha256_update(ctx, &v, sizeof(v));
}

static inline void hash_u32(sha256_t *ctx, uint32_t v)
{
   sha256_update(ctx, &v, sizeof(v));
}

static inline void hash_u64(sha256_t *ctx, uint64_t v)
{
   sha256_update(ctx, &v, sizeof(v));
}

static inline void hash_str(sha256_t *ctx, const char *s)
{
   const uint32_t len = s != NULL ? (uint32_t)strlen(s) : 0;
   hash_u32(ctx, len);
   if (len > 0)
      sha256_update(ctx, s, len);
}

////////////////////////////////////////////////////////////////////////////////
// Filesystem helpers

static bool cache_is_dir(const char *path)
{
   struct stat st;
   return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool cache_mkdir_one(const char *path)
{
#ifdef __MINGW32__
   if (_mkdir(path) == 0)
      return true;
#else
   if (mkdir(path, 0755) == 0)
      return true;
#endif
   return errno == EEXIST && cache_is_dir(path);
}

static bool cache_mkdir_p(const char *path)
{
   if (path == NULL || *path == '\0')
      return false;

   if (cache_is_dir(path))
      return true;

   char *tmp LOCAL = xstrdup(path);
   const size_t len = strlen(tmp);
   if (len > 1 && (tmp[len - 1] == '/' || tmp[len - 1] == '\\'))
      tmp[len - 1] = '\0';

   for (char *p = tmp + 1; *p != '\0'; p++) {
      if (*p == '/' || *p == '\\') {
#ifdef __MINGW32__
         if (p - tmp == 2 && tmp[1] == ':')
            continue;
#endif
         const char saved = *p;
         *p = '\0';
         if (!cache_mkdir_one(tmp))
            return false;
         *p = saved;
      }
   }

   return cache_mkdir_one(tmp);
}

static bool cache_dir_writable(const char *path)
{
   if (!cache_mkdir_p(path))
      return false;

#ifdef __MINGW32__
   return _access(path, 06) == 0;
#else
   return access(path, W_OK | X_OK) == 0;
#endif
}

static char *resolve_cache_dir(void)
{
   const char *opt_dir = opt_get_str(OPT_JIT_CACHE_DIR);
   if (opt_dir != NULL && *opt_dir != '\0')
      return xstrdup(opt_dir);

   const char *env_dir = getenv("NVC_JIT_CACHE_DIR");
   if (env_dir != NULL && *env_dir != '\0')
      return xstrdup(env_dir);

   const char *xdg = getenv("XDG_CACHE_HOME");
   if (xdg != NULL && *xdg != '\0')
      return xasprintf("%s/nvc-sv/jit", xdg);

#ifdef __MINGW32__
   const char *local_app = getenv("LOCALAPPDATA");
   if (local_app != NULL && *local_app != '\0')
      return xasprintf("%s\\nvc-sv\\jit", local_app);

   const char *profile = getenv("USERPROFILE");
   if (profile != NULL && *profile != '\0')
      return xasprintf("%s\\.cache\\nvc-sv\\jit", profile);
#endif

   const char *home = getenv("HOME");
   if (home != NULL && *home != '\0')
      return xasprintf("%s/.cache/nvc-sv/jit", home);

   return NULL;
}

static bool write_all(int fd, const void *buf, size_t len)
{
   const uint8_t *p = buf;
   while (len > 0) {
      ssize_t n = write(fd, p, len);
      if (n < 0) {
         if (errno == EINTR)
            continue;
         return false;
      }
      p += n;
      len -= (size_t)n;
   }
   return true;
}

static bool read_all(int fd, void *buf, size_t len)
{
   uint8_t *p = buf;
   while (len > 0) {
      ssize_t n = read(fd, p, len);
      if (n < 0) {
         if (errno == EINTR)
            continue;
         return false;
      }
      if (n == 0)
         return false;
      p += n;
      len -= (size_t)n;
   }
   return true;
}

static int cache_rename(const char *src, const char *dst)
{
#ifdef __MINGW32__
   if (MoveFileExA(src, dst, MOVEFILE_REPLACE_EXISTING))
      return 0;
   errno = EIO;
   return -1;
#else
   return rename(src, dst);
#endif
}

////////////////////////////////////////////////////////////////////////////////
// Cache lifecycle & configuration

static void refresh_cache_dir_locked(jit_cache_t *cache)
{
   assert_lock_held(&cache->lock);

   const char *opt_dir = opt_get_str(OPT_JIT_CACHE_DIR);
   if (cache->opt_dir_snap == NULL && opt_dir == NULL)
      return;
   if (cache->opt_dir_snap != NULL && opt_dir != NULL
       && strcmp(cache->opt_dir_snap, opt_dir) == 0)
      return;

   free(cache->opt_dir_snap);
   cache->opt_dir_snap = opt_dir ? xstrdup(opt_dir) : NULL;

   free(cache->dir);
   cache->dir = resolve_cache_dir();
   cache->enabled = (cache->dir != NULL) && cache_dir_writable(cache->dir);
}

static char *cache_dup_dir(jit_cache_t *cache, bool require_enabled)
{
   if (cache == NULL)
      return NULL;
   if (require_enabled && !opt_get_int(OPT_JIT_CACHE))
      return NULL;

   SCOPED_LOCK(cache->lock);
   refresh_cache_dir_locked(cache);

   if (require_enabled && !cache->enabled)
      return NULL;

   return cache->dir ? xstrdup(cache->dir) : NULL;
}

jit_cache_t *jit_cache_new(const char *triple, const char *cpu,
                           const char *features, const char *build_fp,
                           const jit_cache_cfg_t *cfg)
{
   jit_cache_t *cache = xcalloc(sizeof(jit_cache_t));
   cache->triple   = xstrdup(triple ?: "");
   cache->cpu      = xstrdup(cpu ?: "");
   cache->features = xstrdup(features ?: "");
   cache->build_fp = xstrdup(build_fp ?: "");
   if (cfg != NULL)
      cache->cfg = *cfg;

   cache_mutex_init(&cache->inflight_mtx);
   cache_cond_init(&cache->inflight_cv);

   const char *opt_dir = opt_get_str(OPT_JIT_CACHE_DIR);
   cache->opt_dir_snap = opt_dir ? xstrdup(opt_dir) : NULL;
   cache->dir = resolve_cache_dir();
   if (cache->dir != NULL && opt_get_int(OPT_JIT_CACHE))
      cache->enabled = cache_dir_writable(cache->dir);

   return cache;
}

void jit_cache_free(jit_cache_t *cache)
{
   if (cache == NULL)
      return;

   jit_cache_save_hints(cache);
   free(cache->hint_tab);
   ACLEAR(cache->hint_new);

   ACLEAR(cache->inflight);
   cache_cond_destroy(&cache->inflight_cv);
   cache_mutex_destroy(&cache->inflight_mtx);

   free(cache->dir);
   free(cache->opt_dir_snap);
   free(cache->triple);
   free(cache->cpu);
   free(cache->features);
   free(cache->build_fp);
   free(cache);
}

bool jit_cache_enabled(jit_cache_t *cache)
{
   if (cache == NULL || !opt_get_int(OPT_JIT_CACHE))
      return false;

   SCOPED_LOCK(cache->lock);
   refresh_cache_dir_locked(cache);
   return cache->enabled;
}

const char *jit_cache_dir(jit_cache_t *cache)
{
   if (cache == NULL)
      return NULL;

   SCOPED_LOCK(cache->lock);
   refresh_cache_dir_locked(cache);
   return cache->dir;
}

////////////////////////////////////////////////////////////////////////////////
// Hot-function hints
//
// The names of the functions that reached the tier-up threshold are kept
// next to the cached objects as 64-bit hashes, oldest first, so that a
// later run can install their code from the cache at the first call
// instead of interpreting them until they become hot again.  A hint is
// only a guess: the object is still found by its full key, and a missing
// object just means the function is interpreted as without a hint.

typedef struct {
   uint32_t magic;
   uint16_t version;
   uint16_t reserved;
   uint32_t count;
   uint32_t reserved2;
} jit_hint_hdr_t;

STATIC_ASSERT(sizeof(jit_hint_hdr_t) == 16);

static uint64_t hint_hash(const jit_func_t *f)
{
   // FNV-1a over the function name plus the persisted MIR digest (when
   // available) so identically named units from different designs (such as
   // _SVCORE_ partitions) never collide in a shared cache.
   uint64_t h = UINT64_C(0xcbf29ce484222325);
   for (const char *p = istr(f->name); *p; p++)
      h = (h ^ (uint8_t)*p) * UINT64_C(0x100000001b3);

   if (f->mir_hash_state == 0)
      (void)jit_func_stored_mir_hash((jit_func_t *)f);
   if (f->mir_hash_stored && f->mir_hash_state == 1) {
      for (int i = 0; i < 16; i++)
         h = (h ^ f->mir_digest[i]) * UINT64_C(0x100000001b3);
   }

   return h ?: 1;
}

static bool hint_tab_find(const jit_cache_t *cache, uint64_t h)
{
   if (cache->hint_tabsz == 0)
      return false;

   const size_t mask = cache->hint_tabsz - 1;
   for (size_t i = h & mask; cache->hint_tab[i] != 0; i = (i + 1) & mask) {
      if (cache->hint_tab[i] == h)
         return true;
   }
   return false;
}

static bool hint_tab_insert(jit_cache_t *cache, uint64_t h)
{
   if (2 * (cache->hint_count + 1) > cache->hint_tabsz) {
      const size_t newsz = MAX(1024, cache->hint_tabsz * 2);
      uint64_t *old = cache->hint_tab;
      const size_t oldsz = cache->hint_tabsz;
      cache->hint_tab = xcalloc_array(newsz, sizeof(uint64_t));
      cache->hint_tabsz = newsz;
      cache->hint_count = 0;
      for (size_t i = 0; i < oldsz; i++) {
         if (old[i] != 0)
            hint_tab_insert(cache, old[i]);
      }
      free(old);
   }

   const size_t mask = cache->hint_tabsz - 1;
   size_t i = h & mask;
   for (; cache->hint_tab[i] != 0; i = (i + 1) & mask) {
      if (cache->hint_tab[i] == h)
         return false;
   }

   cache->hint_tab[i] = h;
   cache->hint_count++;
   return true;
}

static uint64_t *hint_read_file(const char *path, uint32_t *count)
{
   *count = 0;

   int fd = open(path, O_RDONLY | O_BINARY);
   if (fd < 0)
      return NULL;

   jit_hint_hdr_t hdr;
   uint64_t *hashes = NULL;
   if (read_all(fd, &hdr, sizeof(hdr)) && hdr.magic == JIT_HINT_MAGIC
       && hdr.version == JIT_HINT_VERSION && hdr.count <= JIT_HINT_MAX) {
      hashes = xmalloc_array(MAX(hdr.count, 1), sizeof(uint64_t));
      if (read_all(fd, hashes, hdr.count * sizeof(uint64_t)))
         *count = hdr.count;
      else {
         free(hashes);
         hashes = NULL;
      }
   }

   close(fd);
   return hashes;
}

static void hint_load_locked(jit_cache_t *cache)
{
   assert_lock_held(&cache->lock);

   cache->hints_loaded = true;

   refresh_cache_dir_locked(cache);
   if (!cache->enabled || cache->dir == NULL)
      return;

   char *path LOCAL = xasprintf("%s/" JIT_HINT_FILE, cache->dir);
   uint32_t count;
   uint64_t *hashes = hint_read_file(path, &count);
   for (uint32_t i = 0; i < count; i++)
      hint_tab_insert(cache, hashes[i]);
   free(hashes);
}

bool jit_cache_was_hot_hash(jit_cache_t *cache, uint64_t h)
{
   if (cache == NULL || !opt_get_int(OPT_JIT_CACHE))
      return false;

   h = h ?: 1;
   SCOPED_LOCK(cache->lock);
   if (!cache->hints_loaded)
      hint_load_locked(cache);
   return hint_tab_find(cache, h);
}

void jit_cache_mark_hot_hash(jit_cache_t *cache, uint64_t h)
{
   if (cache == NULL || !opt_get_int(OPT_JIT_CACHE))
      return;

   h = h ?: 1;
   SCOPED_LOCK(cache->lock);
   if (!cache->hints_loaded)
      hint_load_locked(cache);
   if (cache->enabled && hint_tab_insert(cache, h))
      APUSH(cache->hint_new, h);
}

bool jit_cache_was_hot(jit_cache_t *cache, const jit_func_t *f)
{
   if (cache == NULL || f->name == NULL || !opt_get_int(OPT_JIT_CACHE))
      return false;

   const uint64_t h = hint_hash(f);

   SCOPED_LOCK(cache->lock);
   if (!cache->hints_loaded)
      hint_load_locked(cache);
   return hint_tab_find(cache, h);
}

void jit_cache_mark_hot(jit_cache_t *cache, const jit_func_t *f)
{
   if (cache == NULL || f->name == NULL || !opt_get_int(OPT_JIT_CACHE))
      return;

   const uint64_t h = hint_hash(f);

   SCOPED_LOCK(cache->lock);
   if (!cache->hints_loaded)
      hint_load_locked(cache);
   if (cache->enabled && hint_tab_insert(cache, h))
      APUSH(cache->hint_new, h);
}

void jit_cache_save_hints(jit_cache_t *cache)
{
   if (cache == NULL || cache->hint_new.count == 0)
      return;

   char *dir LOCAL = cache_dup_dir(cache, true);
   if (dir == NULL)
      return;

   // Other runs may have added hints since this one loaded the file: merge
   // ours at the end and drop the oldest past the limit
   char *path LOCAL = xasprintf("%s/" JIT_HINT_FILE, dir);
   uint32_t count;
   uint64_t *old = hint_read_file(path, &count);

   jit_cache_t merged = {};
   for (uint32_t i = 0; i < count; i++)
      hint_tab_insert(&merged, old[i]);

   uint64_t *all = xmalloc_array(count + cache->hint_new.count,
                                 sizeof(uint64_t));
   size_t nall = 0;
   for (uint32_t i = 0; i < count; i++)
      all[nall++] = old[i];
   for (unsigned i = 0; i < cache->hint_new.count; i++) {
      if (hint_tab_insert(&merged, cache->hint_new.items[i]))
         all[nall++] = cache->hint_new.items[i];
   }

   free(old);
   free(merged.hint_tab);
   ACLEAR(cache->hint_new);

   const size_t first = nall > JIT_HINT_MAX ? nall - JIT_HINT_MAX : 0;
   const jit_hint_hdr_t hdr = {
      .magic   = JIT_HINT_MAGIC,
      .version = JIT_HINT_VERSION,
      .count   = nall - first,
   };

   const uint64_t seq = atomic_fetch_add(&cache->tmp_seq, 1);
   char *tmp LOCAL = xasprintf("%s/.tmp." JIT_HINT_FILE ".%lu.%d.%" PRIu64,
                               dir, (unsigned long)getpid(), thread_id(), seq);

   int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_BINARY, 0644);
   if (fd >= 0) {
      const bool ok = write_all(fd, &hdr, sizeof(hdr))
         && write_all(fd, all + first, hdr.count * sizeof(uint64_t));
      if (close(fd) != 0 || !ok || cache_rename(tmp, path) != 0)
         (void)unlink(tmp);
   }

   free(all);
}

////////////////////////////////////////////////////////////////////////////////
// Relocations & 256-bit key computation

typedef enum {
   RELOC_ABS,
   RELOC_LOCUS,
   RELOC_HANDLE,
   RELOC_CALL,
   RELOC_PRIV,
} reloc_kind_t;

typedef struct {
   A(void *)   relocs;
   A(uint8_t)  kinds;
   A(uint32_t) handles;
   A(uint32_t) slot_map;
   bool        want_slots;
   bool        want_handles;
   uint32_t   *htab;
   size_t      mask;
} reloc_table_t;

static inline uint64_t reloc_hash(reloc_kind_t kind, const void *ptr)
{
   uint64_t x = ((uint64_t)(uintptr_t)ptr)
      ^ ((uint64_t)kind * UINT64_C(0x9e3779b97f4a7c15));
   x ^= x >> 30;
   x *= UINT64_C(0xbf58476d1ce4e5b9);
   x ^= x >> 27;
   return x;
}

static uint32_t reloc_intern(reloc_table_t *rt, reloc_kind_t kind, void *ptr,
                             jit_handle_t handle)
{
   // Linear scan for small tables; open-addressed hash table once larger
   uint32_t slot = UINT32_MAX;
   if (rt->htab == NULL && rt->relocs.count < 16) {
      for (unsigned i = 0; i < rt->relocs.count; i++) {
         if (rt->kinds.items[i] == (uint8_t)kind
             && rt->relocs.items[i] == ptr) {
            slot = i;
            break;
         }
      }
   }
   else {
      if (rt->htab == NULL) {
         const size_t cap = 64;
         rt->htab = xmalloc_array(cap, sizeof(uint32_t));
         memset(rt->htab, 0xff, cap * sizeof(uint32_t));
         rt->mask = cap - 1;
         for (unsigned i = 0; i < rt->relocs.count; i++) {
            size_t idx = reloc_hash(rt->kinds.items[i], rt->relocs.items[i])
               & rt->mask;
            while (rt->htab[idx] != UINT32_MAX)
               idx = (idx + 1) & rt->mask;
            rt->htab[idx] = i;
         }
      }
      else if ((rt->relocs.count + 1) * 2 > rt->mask + 1) {
         const size_t cap = (rt->mask + 1) * 2;
         uint32_t *nslots = xmalloc_array(cap, sizeof(uint32_t));
         memset(nslots, 0xff, cap * sizeof(uint32_t));
         const size_t nmask = cap - 1;
         for (unsigned i = 0; i < rt->relocs.count; i++) {
            size_t idx = reloc_hash(rt->kinds.items[i], rt->relocs.items[i])
               & nmask;
            while (nslots[idx] != UINT32_MAX)
               idx = (idx + 1) & nmask;
            nslots[idx] = i;
         }
         free(rt->htab);
         rt->htab = nslots;
         rt->mask = nmask;
      }

      size_t idx = reloc_hash(kind, ptr) & rt->mask;
      while (rt->htab[idx] != UINT32_MAX) {
         const uint32_t cand = rt->htab[idx];
         if (rt->kinds.items[cand] == (uint8_t)kind
             && rt->relocs.items[cand] == ptr) {
            slot = cand;
            break;
         }
         idx = (idx + 1) & rt->mask;
      }

      if (slot == UINT32_MAX) {
         slot = rt->relocs.count;
         rt->htab[idx] = slot;
      }
   }

   if (slot == UINT32_MAX || slot == rt->relocs.count) {
      slot = rt->relocs.count;
      APUSH(rt->relocs, ptr);
      APUSH(rt->kinds, (uint8_t)kind);
      if (rt->want_handles)
         APUSH(rt->handles, handle);
   }

   if (rt->want_slots)
      APUSH(rt->slot_map, slot);

   return slot;
}

static void hash_common_env(sha256_t *ctx, const jit_cache_t *cache)
{
   static const char magic[] = "NVC_JIT_CACHE_V1";
   sha256_update(ctx, magic, sizeof(magic) - 1);
   hash_u32(ctx, NVC_JIT_CACHE_ABI);
   hash_str(ctx, cache->build_fp);

   // ABI struct layout constants used by emitted IR
   hash_u64(ctx, sizeof(jit_func_t));
   hash_u64(ctx, offsetof(jit_func_t, entry));
   hash_u64(ctx, offsetof(jit_func_t, relocs));
   hash_u64(ctx, offsetof(jit_func_t, cpool));
   hash_u64(ctx, sizeof(jit_anchor_t));
   hash_u64(ctx, offsetof(jit_anchor_t, caller));
   hash_u64(ctx, offsetof(jit_anchor_t, func));
   hash_u64(ctx, offsetof(jit_anchor_t, irpos));
   hash_u64(ctx, offsetof(jit_anchor_t, watermark));
   hash_u64(ctx, sizeof(tlab_t));
   hash_u64(ctx, offsetof(tlab_t, alloc));
   hash_u64(ctx, offsetof(tlab_t, limit));
   hash_u64(ctx, offsetof(tlab_t, mem_dirty));
   hash_u64(ctx, offsetof(tlab_t, data));
   hash_u64(ctx, sizeof(sig_shared_t));
   hash_u64(ctx, sizeof(jit_ir_t));
   hash_u64(ctx, sizeof(jit_value_t));
   hash_u64(ctx, RT_ALIGN_MASK);

   // Inline test for zero-delay transactions (cgen_quiet_waveform)
   hash_u64(ctx, offsetof(tlab_t, quiet));
   hash_u64(ctx, sizeof(rt_quiet_t));
   hash_u64(ctx, offsetof(rt_quiet_t, budget));
   hash_u64(ctx, offsetof(rt_quiet_t, next_is_delta));
   hash_u64(ctx, (uint64_t)QUIET_WIDTH_OFFSET);
   hash_u64(ctx, (uint64_t)QUIET_SFLAGS_OFFSET);
   hash_u64(ctx, (uint64_t)QUIET_VALUE_OFFSET);
   hash_u32(ctx, quiet_source_mask(QUIET_FLAG_BUSY));
   hash_u32(ctx, quiet_source_mask(QUIET_FLAG_WAS_ACTIVE));

   // svsim ABI contract used by emitted fast-mark helpers and chunks
   hash_u32(ctx, SVSIM_ABI_VERSION);
   hash_u64(ctx, SVSIM_L0_HDR_OFF);
   hash_u64(ctx, sizeof(svsim_mtab_t));
   hash_u64(ctx, sizeof(svsim_l0_hdr_t));

   // Target & codegen configuration
   hash_str(ctx, cache->triple);
   hash_str(ctx, cache->cpu);
   hash_str(ctx, cache->features);
   hash_u32(ctx, cache->cfg.code_model);
   hash_u32(ctx, cache->cfg.reloc_mode);
   hash_u8(ctx, cache->cfg.preserve_fp);
   hash_u8(ctx, cache->cfg.debug_build);
   hash_u8(ctx, cache->cfg.enable_dwarf);
   hash_u8(ctx, cache->cfg.opaque_ptrs);
   hash_u8(ctx, cache->cfg.elf_relocs);
   hash_u32(ctx, cache->cfg.inline_limit);
   hash_u8(ctx, (uint8_t)opt_get_int(OPT_TWO_STATE));
   if (opt_get_int(OPT_ISLAND_SPEC))
      hash_u8(ctx, 0x5a);
   if (opt_get_int(OPT_TWO_STATE_TIME0)
       && opt_get_int(OPT_TWO_STATE) != TWO_STATE_OFF)
      hash_u8(ctx, 0x7b);
}

static inline void hash_value(sha256_t *ctx, jit_value_t val,
                              bool is_call, bool is_getpriv,
                              uint32_t slot, bool enable_dwarf,
                              uint32_t inline_limit)
{
   hash_u8(ctx, (uint8_t)val.kind);

   switch (val.kind) {
   case JIT_VALUE_INVALID:
      break;
   case JIT_VALUE_REG:
      hash_u32(ctx, val.reg);
      break;
   case JIT_VALUE_INT64:
   case JIT_ADDR_CPOOL:
      hash_u64(ctx, (uint64_t)val.int64);
      break;
   case JIT_VALUE_DOUBLE:
      {
         uint64_t bits = 0;
         memcpy(&bits, &val.dval, sizeof(bits));
         hash_u64(ctx, bits);
      }
      break;
   case JIT_ADDR_REG:
      hash_u32(ctx, val.reg);
      hash_u32(ctx, (uint32_t)val.disp);
      break;
   case JIT_ADDR_ABS:
      {
         const uint8_t is_null = (val.int64 == 0) ? 1 : 0;
         hash_u8(ctx, is_null);
         if (!is_null)
            hash_u32(ctx, slot);
      }
      break;
   case JIT_VALUE_LABEL:
      hash_u32(ctx, val.label);
      break;
   case JIT_VALUE_HANDLE:
      hash_u32(ctx, slot);
      if (is_call) {
         // INLINE_LIMIT == 0 never inlines; included explicitly for safety.
         hash_u8(ctx, (uint8_t)(inline_limit > 0 ? 1 : 0));
      }
      else if (is_getpriv) {
         hash_u8(ctx, 1);
      }
      break;
   case JIT_VALUE_EXIT:
      hash_u32(ctx, (uint32_t)val.exit);
      break;
   case JIT_VALUE_LOC:
      if (enable_dwarf) {
         hash_u32(ctx, val.loc.first_line);
         hash_u32(ctx, val.loc.first_column);
         hash_u32(ctx, val.loc.line_delta);
         hash_u32(ctx, val.loc.column_delta);
         hash_u32(ctx, val.loc.file_ref);
      }
      break;
   case JIT_VALUE_VPOS:
      hash_u32(ctx, val.vpos.block);
      hash_u32(ctx, val.vpos.op);
      break;
   case JIT_VALUE_LOCUS:
      hash_u32(ctx, slot);
      break;
   }
}

typedef struct {
   uint8_t *data;
   size_t   len;
   size_t   cap;
} sym_buf_t;

static void sym_buf_put(sym_buf_t *sb, const void *src, size_t n)
{
   if (sb->len + n > sb->cap) {
      size_t ncap = MAX(64, sb->cap * 2);
      while (ncap < sb->len + n)
         ncap *= 2;
      sb->data = xrealloc(sb->data, ncap);
      sb->cap = ncap;
   }
   memcpy(sb->data + sb->len, src, n);
   sb->len += n;
}

static inline void sym_buf_u8(sym_buf_t *sb, uint8_t v)
{
   sym_buf_put(sb, &v, sizeof(v));
}

static inline void sym_buf_u32(sym_buf_t *sb, uint32_t v)
{
   sym_buf_put(sb, &v, sizeof(v));
}

static bool sym_buf_ident(sym_buf_t *sb, sym_reloc_kind_t kind, ident_t name)
{
   if (name == NULL)
      return false;

   const char *s = istr(name);
   const uint32_t len = (uint32_t)strlen(s);
   if (len == 0)
      return false;

   sym_buf_u8(sb, (uint8_t)kind);
   sym_buf_u32(sb, len);
   sym_buf_put(sb, s, len);
   return true;
}

static bool sym_find_locus_node(const jit_func_t *f, const object_t *locus,
                                uint32_t *node_out)
{
   for (unsigned i = 0; i < f->nloci; i++) {
      if (f->loci_map[i].locus == locus) {
         *node_out = f->loci_map[i].node_id;
         return true;
      }
   }
   return false;
}

static bool encode_sym_relocs(const jit_func_t *f, const reloc_table_t *rt,
                              void **bytes_out, size_t *len_out)
{
   *bytes_out = NULL;
   *len_out = 0;

   if (rt->relocs.count == 0)
      return true;

   sym_buf_t sb = {};
   const uintptr_t armed_base = (uintptr_t)&jit_stmt_armed[0];
   const uintptr_t armed_end  = (uintptr_t)&jit_stmt_armed[JIT_STMT_SITES];

   for (unsigned i = 0; i < rt->relocs.count; i++) {
      const reloc_kind_t kind = (reloc_kind_t)rt->kinds.items[i];
      const jit_handle_t h = rt->handles.items[i];
      void *ptr = rt->relocs.items[i];

      switch (kind) {
      case RELOC_CALL:
         {
            if (h == JIT_HANDLE_INVALID)
               goto fail;
            jit_func_t *callee = jit_get_func(f->jit, h);
            if (!sym_buf_ident(&sb, SYM_RELOC_CALL_NAME, callee->name))
               goto fail;
         }
         break;

      case RELOC_PRIV:
         {
            if (h == JIT_HANDLE_INVALID)
               goto fail;
            jit_func_t *target = jit_get_func(f->jit, h);
            if (target == f)
               sym_buf_u8(&sb, SYM_RELOC_SELF_PRIV);
            else if (!sym_buf_ident(&sb, SYM_RELOC_PRIV_NAME, target->name))
               goto fail;
         }
         break;

      case RELOC_HANDLE:
         {
            if (h == JIT_HANDLE_INVALID)
               goto fail;
            jit_func_t *target = jit_get_func(f->jit, h);
            if (target == f)
               sym_buf_u8(&sb, SYM_RELOC_SELF_HANDLE);
            else if (!sym_buf_ident(&sb, SYM_RELOC_HANDLE_NAME, target->name))
               goto fail;
         }
         break;

      case RELOC_ABS:
         {
            const uintptr_t addr = (uintptr_t)ptr;
            if (addr < armed_base || addr >= armed_end
                || ((addr - armed_base) % sizeof(jit_stmt_armed[0])) != 0)
               goto fail;

            const uint32_t site =
               (uint32_t)((addr - armed_base) / sizeof(jit_stmt_armed[0]));
            sym_buf_u8(&sb, SYM_RELOC_STMT_SITE);
            sym_buf_u32(&sb, site);
         }
         break;

      case RELOC_LOCUS:
         {
            uint32_t node_id = 0;
            if (!sym_find_locus_node(f, ptr, &node_id))
               goto fail;
            sym_buf_u8(&sb, SYM_RELOC_MIR_LOCUS);
            sym_buf_u32(&sb, node_id);
         }
         break;

      default:
         goto fail;
      }
   }

   *bytes_out = sb.data;
   *len_out = sb.len;
   return true;

 fail:
   free(sb.data);
   return false;
}

void jit_cache_prepare_slots_sym(jit_cache_t *cache, jit_func_t *f, bool huge,
                                 uint8_t opt_level, jit_cache_key_t *key_out,
                                 void ***relocs_out, unsigned *nrelocs_out,
                                 uint32_t **slot_map_out, unsigned *nslots_out,
                                 bool *uses_cpool_out, void **sym_relocs_out,
                                 size_t *sym_bytes_out, bool *sym_ok_out)
{
   const bool compute_key = (key_out != NULL) && jit_cache_enabled(cache);
   const bool want_sym = (sym_ok_out != NULL);

   sha256_t ctx;
   if (compute_key) {
      sha256_init(&ctx);
      hash_common_env(&ctx, cache);
      if (cache->cfg.host_cpu)
         hash_u8(&ctx, 0x63);
      hash_u8(&ctx, huge ? 1 : 0);
      hash_u8(&ctx, opt_level);

      // Canonical function metadata & constant pool
      hash_u32(&ctx, f->nirs);
      hash_u32(&ctx, f->nregs);
      hash_u32(&ctx, f->framesz);
      hash_u32(&ctx, f->cpoolsz);
      if (f->cpoolsz > 0)
         sha256_update(&ctx, f->cpool, f->cpoolsz);
   }

   reloc_table_t rt = {
      .relocs       = AINIT,
      .kinds        = AINIT,
      .handles      = AINIT,
      .slot_map     = AINIT,
      .want_slots   = (slot_map_out != NULL),
      .want_handles = want_sym,
   };

   bool uses_cpool = false;
   const bool enable_dwarf = cache ? (cache->cfg.enable_dwarf != 0) : false;
   const uint32_t inline_limit = cache ? cache->cfg.inline_limit : 0;

   for (unsigned i = 0; i < f->nirs; i++) {
      const jit_ir_t *ir = &(f->irbuf[i]);
      uint32_t arg_slots[2] = { 0, 0 };

      uint32_t call_tag = 0;
      if (ir->op == J_CALL) {
         assert(ir->arg1.kind == JIT_VALUE_HANDLE);
         jit_func_t *callee = jit_get_func(f->jit, ir->arg1.handle);
         arg_slots[0] = reloc_intern(&rt, RELOC_CALL, callee, ir->arg1.handle);
         if (compute_key && callee->name != NULL) {
            static ident_t svsim_mark_i = NULL;
            INIT_ONCE(svsim_mark_i = ident_new("__svsim_mark"));
            call_tag = (uint32_t)jit_classify_direct_intrinsic(callee->name);
            if (callee->name == svsim_mark_i)
               call_tag |= (1u << 16);
         }
      }
      else if (ir->op == MACRO_GETPRIV) {
         assert(ir->arg1.kind == JIT_VALUE_HANDLE);
         jit_func_t *target = jit_get_func(f->jit, ir->arg1.handle);
         arg_slots[0] = reloc_intern(
            &rt, RELOC_PRIV, jit_get_privdata_ptr(target->jit, target),
            ir->arg1.handle);
      }
      else {
         const jit_value_t args[2] = { ir->arg1, ir->arg2 };
         for (int a = 0; a < 2; a++) {
            switch (args[a].kind) {
            case JIT_ADDR_CPOOL:
               uses_cpool = true;
               break;
            case JIT_ADDR_ABS:
               if (args[a].int64 != 0)
                  arg_slots[a] = reloc_intern(&rt, RELOC_ABS,
                                              (void *)(intptr_t)args[a].int64,
                                              JIT_HANDLE_INVALID);
               break;
            case JIT_VALUE_LOCUS:
               arg_slots[a] = reloc_intern(&rt, RELOC_LOCUS, args[a].locus,
                                           JIT_HANDLE_INVALID);
               break;
            case JIT_VALUE_HANDLE:
               arg_slots[a] = reloc_intern(&rt, RELOC_HANDLE,
                                           (void *)(uintptr_t)args[a].handle,
                                           args[a].handle);
               break;
            default:
               break;
            }
         }
      }

      if (compute_key) {
         hash_u8(&ctx, (uint8_t)ir->op);
         hash_u8(&ctx, (uint8_t)ir->size);
         hash_u8(&ctx, (uint8_t)ir->target);
         hash_u8(&ctx, (uint8_t)ir->cc);
         hash_u32(&ctx, ir->result);
         hash_value(&ctx, ir->arg1, ir->op == J_CALL,
                    ir->op == MACRO_GETPRIV, arg_slots[0],
                    enable_dwarf, inline_limit);
         if (ir->op == J_CALL)
            hash_u32(&ctx, call_tag);
         hash_value(&ctx, ir->arg2, false, false, arg_slots[1],
                    enable_dwarf, inline_limit);
      }
   }

   if (want_sym) {
      *sym_ok_out = encode_sym_relocs(f, &rt, sym_relocs_out, sym_bytes_out);
   }
   else {
      if (sym_relocs_out != NULL)
         *sym_relocs_out = NULL;
      if (sym_bytes_out != NULL)
         *sym_bytes_out = 0;
   }

   free(rt.htab);
   ACLEAR(rt.kinds);
   ACLEAR(rt.handles);

   if (compute_key)
      sha256_final(&ctx, key_out->bytes);

   *nrelocs_out = rt.relocs.count;
   *relocs_out = rt.relocs.items;
   if (slot_map_out != NULL) {
      *slot_map_out = rt.slot_map.items;
      if (nslots_out != NULL)
         *nslots_out = rt.slot_map.count;
   }
   if (uses_cpool_out != NULL)
      *uses_cpool_out = uses_cpool;
}

void jit_cache_prepare_slots(jit_cache_t *cache, jit_func_t *f, bool huge,
                             uint8_t opt_level, jit_cache_key_t *key_out,
                             void ***relocs_out, unsigned *nrelocs_out,
                             uint32_t **slot_map_out, unsigned *nslots_out,
                             bool *uses_cpool_out)
{
   jit_cache_prepare_slots_sym(cache, f, huge, opt_level, key_out, relocs_out,
                               nrelocs_out, slot_map_out, nslots_out,
                               uses_cpool_out, NULL, NULL, NULL);
}

void jit_cache_mir_key(jit_cache_t *cache, bool is_island,
                       const uint8_t mir_digest[32], jit_cache_key_t *key_out)
{
   sha256_t ctx;
   sha256_init(&ctx);
   hash_common_env(&ctx, cache);
   if (cache->cfg.host_cpu)
      hash_u8(&ctx, 0x63);

   static const char domain[] = "MIR_V5";
   sha256_update(&ctx, domain, sizeof(domain) - 1);
   hash_u8(&ctx, is_island ? 1 : 0);
   hash_u8(&ctx, opt_get_int(OPT_JIT_INTRINSICS) ? 1 : 0);
   hash_u8(&ctx, opt_get_int(OPT_VECTOR_INTRINSICS) ? 1 : 0);
   hash_u8(&ctx, opt_get_int(OPT_DEBUG_STMTS) ? 1 : 0);
   sha256_update(&ctx, mir_digest, 32);

   sha256_final(&ctx, key_out->bytes);
}

void jit_cache_target_info(const jit_cache_t *cache, const char **triple_out,
                           const char **cpu_out, const char **features_out)
{
   if (triple_out != NULL)   *triple_out   = cache ? cache->triple : NULL;
   if (cpu_out != NULL)      *cpu_out      = cache ? cache->cpu : NULL;
   if (features_out != NULL) *features_out = cache ? cache->features : NULL;
}

static void cache_ensure_env_digest(jit_cache_t *cache)
{
   if (likely(load_acquire(&cache->env_digest_ok)))
      return;
   SCOPED_LOCK(cache->lock);
   if (cache->env_digest_ok)
      return;
   sha256_t ctx;
   sha256_init(&ctx);
   hash_common_env(&ctx, cache);
   sha256_final(&ctx, cache->env_digest);
   store_release(&cache->env_digest_ok, true);
}

void jit_cache_svcore_key(jit_cache_t *cache, uint32_t abi_ver,
                          uint32_t code_model, uint32_t reloc_mode,
                          uint8_t preserve_fp, const char *pipeline,
                          uint8_t spec_byte, uint8_t kind,
                          const uint8_t digest[32], jit_cache_key_t *key_out)
{
   cache_ensure_env_digest(cache);
   sha256_t ctx;
   sha256_init(&ctx);
   static const char domain[] = "NVC_SVCORE_LLVM_V2";
   sha256_update(&ctx, domain, sizeof(domain) - 1);
   sha256_update(&ctx, cache->env_digest, 32);
   hash_u32(&ctx, abi_ver);
   hash_u32(&ctx, code_model);
   hash_u32(&ctx, reloc_mode);
   hash_u8(&ctx, preserve_fp);
   hash_str(&ctx, pipeline);
   hash_u8(&ctx, spec_byte);
   hash_u8(&ctx, kind);
   sha256_update(&ctx, digest, 32);
   sha256_final(&ctx, key_out->bytes);
}

void jit_cache_svcore_sb_key(jit_cache_t *cache, uint32_t abi_ver,
                             uint32_t code_model, uint32_t reloc_mode,
                             uint8_t preserve_fp, const char *pipeline,
                             const uint8_t desc_digest[32],
                             jit_cache_key_t *key_out)
{
   cache_ensure_env_digest(cache);
   sha256_t ctx;
   sha256_init(&ctx);
   static const char domain[] = "NVC_SVCORE_T2SB_V1";
   sha256_update(&ctx, domain, sizeof(domain) - 1);
   sha256_update(&ctx, cache->env_digest, 32);
   hash_u32(&ctx, abi_ver);
   hash_u32(&ctx, code_model);
   hash_u32(&ctx, reloc_mode);
   hash_u8(&ctx, preserve_fp);
   hash_str(&ctx, pipeline);
   sha256_update(&ctx, desc_digest, 32);
   sha256_final(&ctx, key_out->bytes);
}

void *jit_cache_pack_mir(const jit_func_t *f, uint32_t extra_flags,
                         const void *sym_relocs, size_t sym_bytes,
                         unsigned nrelocs, const void *elf, size_t elf_size,
                         size_t *out_size)
{
   const void *spec_ptr = NULL;
   uint32_t spec_len = 0;
   if (ffi_spec_valid(f->spec)) {
      if (f->spec.count > 0) {
         assert(f->spec.count <= 7);
         spec_ptr = f->spec.embed;
         spec_len = f->spec.count;
      }
      else if (f->spec.ext != NULL) {
         spec_ptr = f->spec.ext;
         spec_len = (uint32_t)strlen(f->spec.ext);
      }
   }

   uint32_t flags = JIT_MIR_F_HAS_MIR_RELOCS | extra_flags;
   if (f->signal_only)
      flags |= JIT_MIR_F_SIGNAL_ONLY;
   if (f->mir_has_loci)
      flags |= JIT_MIR_F_HAS_LOCI;

   const jit_cache_mir_hdr_t hdr = {
      .magic       = JIT_CACHE_MIR_MAGIC,
      .flags       = flags,
      .nirs        = f->nirs,
      .cpool_size  = f->cpoolsz,
      .nrelocs     = nrelocs,
      .spec_len    = spec_len,
      .reloc_bytes = (uint32_t)sym_bytes,
      .elf_size    = (uint32_t)elf_size,
   };

   const size_t total = sizeof(hdr) + spec_len + f->cpoolsz + sym_bytes + elf_size;
   uint8_t *buf = xmalloc(total);
   size_t off = 0;

   memcpy(buf + off, &hdr, sizeof(hdr));
   off += sizeof(hdr);
   if (spec_len > 0) {
      memcpy(buf + off, spec_ptr, spec_len);
      off += spec_len;
   }
   if (f->cpoolsz > 0) {
      memcpy(buf + off, f->cpool, f->cpoolsz);
      off += f->cpoolsz;
   }
   if (sym_bytes > 0) {
      memcpy(buf + off, sym_relocs, sym_bytes);
      off += sym_bytes;
   }
   if (elf_size > 0) {
      memcpy(buf + off, elf, elf_size);
      off += elf_size;
   }
   assert(off == total);

   *out_size = total;
   return buf;
}

bool jit_cache_unpack_mir(const void *buf, size_t len,
                          jit_cache_mir_hdr_t *hdr_out,
                          const uint8_t **spec_out, const uint8_t **cpool_out,
                          const uint8_t **sym_relocs_out, const void **elf_out)
{
   if (buf == NULL || len < sizeof(jit_cache_mir_hdr_t))
      return false;

   jit_cache_mir_hdr_t hdr;
   memcpy(&hdr, buf, sizeof(hdr));

   if (hdr.magic != JIT_CACHE_MIR_MAGIC || hdr.elf_size == 0
       || (hdr.flags & JIT_MIR_F_HAS_MIR_RELOCS) == 0)
      return false;

   if ((hdr.nrelocs == 0 && hdr.reloc_bytes != 0)
       || (hdr.nrelocs > 0 && hdr.reloc_bytes < hdr.nrelocs))
      return false;

   const uint64_t total = (uint64_t)sizeof(hdr) + hdr.spec_len
      + hdr.cpool_size + hdr.reloc_bytes + hdr.elf_size;
   if (total != (uint64_t)len)
      return false;

   const uint8_t *base = (const uint8_t *)buf + sizeof(hdr);
   const uint8_t *spec = hdr.spec_len > 0 ? base : NULL;
   for (uint32_t i = 0; i < hdr.spec_len; i++) {
      if (!isalnum(spec[i]))
         return false;
   }

   const uint8_t *cpool = hdr.cpool_size > 0 ? (base + hdr.spec_len) : NULL;
   const uint8_t *sym_relocs =
      hdr.reloc_bytes > 0 ? (base + hdr.spec_len + hdr.cpool_size) : NULL;
   const void *elf = base + hdr.spec_len + hdr.cpool_size + hdr.reloc_bytes;

   *hdr_out = hdr;
   if (spec_out != NULL)
      *spec_out = spec;
   if (cpool_out != NULL)
      *cpool_out = cpool;
   if (sym_relocs_out != NULL)
      *sym_relocs_out = sym_relocs;
   if (elf_out != NULL)
      *elf_out = elf;
   return true;
}

void jit_cache_derive_key(const jit_cache_key_t *base, const char *tag,
                          jit_cache_key_t *key_out)
{
   // A second key for other code of the same function without hashing its
   // IR again
   sha256_t ctx;
   sha256_init(&ctx);
   sha256_update(&ctx, base->bytes, sizeof(base->bytes));
   hash_str(&ctx, tag);
   sha256_final(&ctx, key_out->bytes);
}

void jit_cache_prepare(jit_cache_t *cache, jit_func_t *f, bool huge,
                       uint8_t opt_level, jit_cache_key_t *key_out,
                       void ***relocs_out, unsigned *nrelocs_out,
                       bool *uses_cpool_out)
{
   jit_cache_prepare_slots(cache, f, huge, opt_level, key_out, relocs_out,
                           nrelocs_out, NULL, NULL, uses_cpool_out);
}

////////////////////////////////////////////////////////////////////////////////
// Lookup, atomic store, eviction, and clear

typedef struct {
   char     *path;
   size_t    size;
   uint64_t  mtime_ns;
} cache_entry_t;

static uint64_t stat_mtime_ns(const struct stat *st)
{
#ifdef HAVE_STRUCT_STAT_ST_MTIM_TV_NSEC
   return (uint64_t)st->st_mtim.tv_sec * UINT64_C(1000000000)
      + (uint64_t)st->st_mtim.tv_nsec;
#elif defined HAVE_STRUCT_STAT_ST_MTIMESPEC_TV_NSEC
   return (uint64_t)st->st_mtimespec.tv_sec * UINT64_C(1000000000)
      + (uint64_t)st->st_mtimespec.tv_nsec;
#else
   return (uint64_t)st->st_mtime * UINT64_C(1000000000);
#endif
}

static int cmp_cache_entry_mtime(const void *a, const void *b)
{
   const cache_entry_t *ea = a;
   const cache_entry_t *eb = b;
   if (ea->mtime_ns < eb->mtime_ns)
      return -1;
   if (ea->mtime_ns > eb->mtime_ns)
      return 1;
   return 0;
}

static bool is_cache_shard_dir(const char *name)
{
   return name[0] != '\0' && name[1] != '\0' && name[2] == '\0'
      && isxdigit((unsigned char)name[0]) && isxdigit((unsigned char)name[1]);
}

static void cache_evict_if_needed(jit_cache_t *cache)
{
   const size_t limit = opt_get_size(OPT_JIT_CACHE_LIMIT);
   if (limit == 0)
      return;

   char *dir LOCAL = cache_dup_dir(cache, false);
   if (dir == NULL)
      return;

   if (!atomic_cas(&cache->evicting, 0, 1))
      return;

   const time_t now = time(NULL);
   DIR *root = opendir(dir);
   if (root == NULL) {
      atomic_store(&cache->evicting, 0);
      return;
   }

   A(cache_entry_t) entries = AINIT;
   size_t total = 0;

   struct dirent *de;
   while ((de = readdir(root)) != NULL) {
      if (!is_cache_shard_dir(de->d_name))
         continue;

      char *subdir LOCAL = xasprintf("%s/%s", dir, de->d_name);
      DIR *sd = opendir(subdir);
      if (sd == NULL)
         continue;

      struct dirent *fe;
      while ((fe = readdir(sd)) != NULL) {
         if (fe->d_name[0] == '.') {
            if (strncmp(fe->d_name, ".tmp.", 5) == 0) {
               char *tpath LOCAL = xasprintf("%s/%s", subdir, fe->d_name);
               struct stat tst;
               if (stat(tpath, &tst) == 0
                   && now - tst.st_mtime > JIT_CACHE_STALE_SEC)
                  (void)unlink(tpath);
            }
            continue;
         }

         const size_t nlen = strlen(fe->d_name);
         if (nlen < 3 || strcmp(fe->d_name + nlen - 2, ".o") != 0)
            continue;

         char *fpath = xasprintf("%s/%s", subdir, fe->d_name);
         struct stat st;
         if (stat(fpath, &st) == 0 && S_ISREG(st.st_mode)) {
            cache_entry_t ent = {
               .path     = fpath,
               .size     = (size_t)st.st_size,
               .mtime_ns = stat_mtime_ns(&st),
            };
            total += ent.size;
            APUSH(entries, ent);
         }
         else
            free(fpath);
      }

      closedir(sd);
   }

   closedir(root);

   if (total > limit && entries.count > 0) {
      qsort(entries.items, entries.count, sizeof(cache_entry_t),
            cmp_cache_entry_mtime);

      const size_t target = (limit * 3) / 4;
      for (unsigned i = 0; i < entries.count && total > target; i++) {
         if (unlink(entries.items[i].path) == 0)
            total -= entries.items[i].size;
      }
   }

   for (unsigned i = 0; i < entries.count; i++)
      free(entries.items[i].path);
   ACLEAR(entries);

   {
      SCOPED_LOCK(cache->lock);
      cache->session_bytes = 0;
   }

   atomic_store(&cache->evicting, 0);
}

static int cache_inflight_find(const jit_cache_t *cache,
                               const jit_cache_key_t *key)
{
   for (unsigned i = 0; i < cache->inflight.count; i++) {
      if (memcmp(cache->inflight.items[i].bytes, key->bytes,
                 sizeof(key->bytes)) == 0)
         return (int)i;
   }
   return -1;
}

bool jit_cache_exists(jit_cache_t *cache, const jit_cache_key_t *key)
{
   char *dir LOCAL = cache_dup_dir(cache, true);
   if (dir == NULL)
      return false;

   char hex[65];
   jit_cache_hex(key, hex);

   char path_buf[1024];
   char *heap_path = NULL;
   const size_t dlen = strlen(dir);
   const char *path;
   if (dlen + 72 < sizeof(path_buf)) {
      memcpy(path_buf, dir, dlen);
      path_buf[dlen] = '/';
      path_buf[dlen + 1] = hex[0];
      path_buf[dlen + 2] = hex[1];
      path_buf[dlen + 3] = '/';
      memcpy(path_buf + dlen + 4, hex, 64);
      path_buf[dlen + 68] = '.';
      path_buf[dlen + 69] = 'o';
      path_buf[dlen + 70] = '\0';
      path = path_buf;
   }
   else {
      heap_path = xasprintf("%s/%c%c/%s.o", dir, hex[0], hex[1], hex);
      path = heap_path;
   }

#ifdef __MINGW32__
   const bool ok = (_access(path, 0) == 0);
#else
   const bool ok = (faccessat(AT_FDCWD, path, F_OK, 0) == 0);
#endif
   free(heap_path);
   return ok;
}

bool jit_cache_lookup(jit_cache_t *cache, const jit_cache_key_t *key,
                      void **data_out, size_t *size_out)
{
   *data_out = NULL;
   *size_out = 0;

   char *dir LOCAL = cache_dup_dir(cache, true);
   if (dir == NULL)
      return false;

   char hex[65];
   jit_cache_hex(key, hex);

   char path_buf[1024];
   char *heap_path = NULL;
   const size_t dlen = strlen(dir);
   const char *path;
   if (dlen + 72 < sizeof(path_buf)) {
      memcpy(path_buf, dir, dlen);
      path_buf[dlen] = '/';
      path_buf[dlen + 1] = hex[0];
      path_buf[dlen + 2] = hex[1];
      path_buf[dlen + 3] = '/';
      memcpy(path_buf + dlen + 4, hex, 64);
      path_buf[dlen + 68] = '.';
      path_buf[dlen + 69] = 'o';
      path_buf[dlen + 70] = '\0';
      path = path_buf;
   }
   else {
      heap_path = xasprintf("%s/%c%c/%s.o", dir, hex[0], hex[1], hex);
      path = heap_path;
   }
   int fd = open(path, O_RDONLY | O_BINARY);
   if (fd < 0) {
      free(heap_path);
      return false;
   }

   struct stat st;
   if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)
       || st.st_size <= (off_t)sizeof(jit_cache_hdr_t)
       || (uint64_t)st.st_size > sizeof(jit_cache_hdr_t) + JIT_CACHE_MAX_SIZE) {
      close(fd);
      (void)unlink(path);
      free(heap_path);
      return false;
   }

   jit_cache_hdr_t hdr;
   if (!read_all(fd, &hdr, sizeof(hdr))) {
      close(fd);
      (void)unlink(path);
      free(heap_path);
      return false;
   }

   const uint64_t fsize = (uint64_t)st.st_size;
   if (hdr.magic != JIT_CACHE_MAGIC
       || hdr.abi_version != NVC_JIT_CACHE_ABI
       || hdr.header_size != sizeof(jit_cache_hdr_t)
       || hdr.payload_size == 0
       || hdr.payload_size != fsize - sizeof(jit_cache_hdr_t)
       || memcmp(hdr.key_hash, key->bytes, 32) != 0) {
      close(fd);
      (void)unlink(path);
      free(heap_path);
      return false;
   }

   void *buf = xmalloc((size_t)hdr.payload_size);
   if (!read_all(fd, buf, (size_t)hdr.payload_size)) {
      free(buf);
      close(fd);
      (void)unlink(path);
      free(heap_path);
      return false;
   }

   close(fd);

   uint8_t digest[32];
   jit_cache_sha256(buf, (size_t)hdr.payload_size, digest);
   if (memcmp(digest, hdr.payload_hash, 32) != 0) {
      free(buf);
      (void)unlink(path);
      free(heap_path);
      return false;
   }

#ifndef __MINGW32__
   const time_t now = time(NULL);
   if (now > st.st_mtime && (now - st.st_mtime) > 3600)
      (void)utimensat(AT_FDCWD, path, NULL, 0);
#endif
   free(heap_path);

   *data_out = buf;
   *size_out = (size_t)hdr.payload_size;
   return true;
}

bool jit_cache_lookup_or_claim(jit_cache_t *cache, const jit_cache_key_t *key,
                               jit_t *jit, void **data_out, size_t *size_out,
                               bool *claimed_out)
{
   *data_out = NULL;
   *size_out = 0;
   *claimed_out = false;

   for (;;) {
      if (jit_cache_lookup(cache, key, data_out, size_out))
         return true;

      if (!jit_cache_enabled(cache) || (jit != NULL && jit_is_shutdown(jit)))
         return false;

      cache_mutex_lock(&cache->inflight_mtx);
      if (cache_inflight_find(cache, key) < 0) {
         APUSH(cache->inflight, *key);
         cache_mutex_unlock(&cache->inflight_mtx);
         *claimed_out = true;
         return false;
      }

      bool waited = false;
      while (cache_inflight_find(cache, key) >= 0
             && !(jit != NULL && jit_is_shutdown(jit))) {
         waited = true;
         cache_cond_wait(&cache->inflight_cv, &cache->inflight_mtx);
      }
      cache_mutex_unlock(&cache->inflight_mtx);

      if (jit != NULL && jit_is_shutdown(jit))
         return false;

      if (waited) {
         if (jit_cache_lookup(cache, key, data_out, size_out))
            return true;
         return false;
      }
   }
}

void jit_cache_release_claim(jit_cache_t *cache, const jit_cache_key_t *key)
{
   if (cache == NULL || key == NULL)
      return;

   cache_mutex_lock(&cache->inflight_mtx);
   const int idx = cache_inflight_find(cache, key);
   if (idx >= 0) {
      const unsigned last = cache->inflight.count - 1;
      if ((unsigned)idx != last)
         cache->inflight.items[idx] = cache->inflight.items[last];
      cache->inflight.count = last;
   }
   cache_cond_broadcast(&cache->inflight_cv);
   cache_mutex_unlock(&cache->inflight_mtx);
}

static void cache_disable_locked(jit_cache_t *cache)
{
   SCOPED_LOCK(cache->lock);
   cache->enabled = false;
}

void jit_cache_store(jit_cache_t *cache, const jit_cache_key_t *key,
                     const void *data, size_t size, jit_t *jit)
{
   if (data == NULL || size == 0 || size > JIT_CACHE_MAX_SIZE)
      return;
   if (jit != NULL && jit_is_shutdown(jit))
      return;

   char *dir LOCAL = cache_dup_dir(cache, true);
   if (dir == NULL)
      return;

   char hex[65];
   jit_cache_hex(key, hex);

   char *subdir LOCAL = xasprintf("%s/%c%c", dir, hex[0], hex[1]);
   if (!cache_mkdir_p(subdir)) {
      if (errno == EACCES || errno == EROFS)
         cache_disable_locked(cache);
      return;
   }

   const uint64_t seq = atomic_fetch_add(&cache->tmp_seq, 1);
   char *tmp LOCAL = xasprintf("%s/.tmp.%s.%lu.%d.%" PRIu64, subdir, hex,
                               (unsigned long)getpid(), thread_id(), seq);
   char *dst LOCAL = xasprintf("%s/%s.o", subdir, hex);

   int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_BINARY, 0644);
   if (fd < 0) {
      if (errno == EACCES || errno == EROFS)
         cache_disable_locked(cache);
      return;
   }

   jit_cache_hdr_t hdr = {
      .magic        = JIT_CACHE_MAGIC,
      .abi_version  = NVC_JIT_CACHE_ABI,
      .header_size  = sizeof(jit_cache_hdr_t),
      .payload_size = size,
   };
   memcpy(hdr.key_hash, key->bytes, 32);
   jit_cache_sha256(data, size, hdr.payload_hash);

   const bool ok = write_all(fd, &hdr, sizeof(hdr)) && write_all(fd, data, size);
   bool published = false;
   if (close(fd) == 0 && ok) {
      cache_publish_acquire();
      const bool live = opt_get_int(OPT_JIT_CACHE)
         && (jit == NULL || !jit_is_shutdown(jit));
      if (live && cache_rename(tmp, dst) == 0)
         published = true;
      cache_publish_release();
   }
   if (!published) {
      (void)unlink(tmp);
      return;
   }

   bool need_evict = false;
   {
      SCOPED_LOCK(cache->lock);
      cache->writes++;
      cache->session_bytes += sizeof(hdr) + size;
      const size_t limit = opt_get_size(OPT_JIT_CACHE_LIMIT);
      if (limit > 0) {
         if (cache->session_bytes > limit
             || (cache->writes >= 16 && ((cache->writes - 16) % 64) == 0))
            need_evict = true;
      }
   }

   if (need_evict)
      cache_evict_if_needed(cache);
}

void jit_cache_clear(void)
{
   char *dir LOCAL = resolve_cache_dir();
   if (dir == NULL)
      return;

   cache_publish_acquire();

   char *hints LOCAL = xasprintf("%s/" JIT_HINT_FILE, dir);
   (void)unlink(hints);

   DIR *root = opendir(dir);
   if (root == NULL) {
      cache_publish_release();
      return;
   }

   struct dirent *de;
   while ((de = readdir(root)) != NULL) {
      if (!is_cache_shard_dir(de->d_name))
         continue;

      char *subdir LOCAL = xasprintf("%s/%s", dir, de->d_name);
      DIR *sd = opendir(subdir);
      if (sd == NULL)
         continue;

      struct dirent *fe;
      while ((fe = readdir(sd)) != NULL) {
         if (strcmp(fe->d_name, ".") == 0 || strcmp(fe->d_name, "..") == 0)
            continue;

         const size_t nlen = strlen(fe->d_name);
         if ((nlen >= 3 && strcmp(fe->d_name + nlen - 2, ".o") == 0)
             || strncmp(fe->d_name, ".tmp.", 5) == 0) {
            char *fpath LOCAL = xasprintf("%s/%s", subdir, fe->d_name);
            (void)unlink(fpath);
         }
      }

      closedir(sd);
   }

   closedir(root);
   cache_publish_release();
}
