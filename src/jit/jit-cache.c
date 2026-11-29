//
//  Copyright (C) 2026  Nick Gasson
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
#include "ident.h"
#include "jit/jit-cache.h"
#include "jit/jit-priv.h"
#include "option.h"
#include "rt/structs.h"
#include "thread.h"

#include <assert.h>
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

#if defined __x86_64__ && (defined __GNUC__ || defined __clang__)
#include <cpuid.h>
#include <immintrin.h>
#endif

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
#endif

#define JIT_CACHE_MAGIC     UINT32_C(0x4e56434a)   // "NVCJ"
#define JIT_CACHE_MAX_SIZE  (256u * 1024u * 1024u)
#define JIT_CACHE_STALE_SEC 3600

#define JIT_HINT_MAGIC      UINT32_C(0x4e564348)   // "NVCH"
#define JIT_HINT_VERSION    1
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
};

////////////////////////////////////////////////////////////////////////////////
// Self-contained SHA-256

typedef struct {
   uint32_t state[8];
   uint64_t bitlen;
   uint8_t  buf[64];
   size_t   buflen;
} sha256_t;

static inline uint32_t rotr32(uint32_t x, unsigned n)
{
   return (x >> n) | (x << (32 - n));
}

static const uint32_t sha256_k[64] = {
   0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
   0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
   0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
   0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
   0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
   0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
   0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
   0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
   0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
   0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
   0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
   0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
   0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
   0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
   0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
   0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

static void sha256_transform_c(sha256_t *ctx, const uint8_t block[64])
{

   uint32_t w[64];
   for (int i = 0; i < 16; i++)
      w[i] = ((uint32_t)block[i * 4 + 0] << 24)
           | ((uint32_t)block[i * 4 + 1] << 16)
           | ((uint32_t)block[i * 4 + 2] << 8)
           | ((uint32_t)block[i * 4 + 3]);

   for (int i = 16; i < 64; i++) {
      const uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18)
         ^ (w[i - 15] >> 3);
      const uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19)
         ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
   }

   uint32_t a = ctx->state[0];
   uint32_t b = ctx->state[1];
   uint32_t c = ctx->state[2];
   uint32_t d = ctx->state[3];
   uint32_t e = ctx->state[4];
   uint32_t f = ctx->state[5];
   uint32_t g = ctx->state[6];
   uint32_t h = ctx->state[7];

   for (int i = 0; i < 64; i++) {
      const uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
      const uint32_t ch = (e & f) ^ ((~e) & g);
      const uint32_t t1 = h + S1 + ch + sha256_k[i] + w[i];
      const uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
      const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
      const uint32_t t2 = S0 + maj;

      h = g;
      g = f;
      f = e;
      e = d + t1;
      d = c;
      c = b;
      b = a;
      a = t1 + t2;
   }

   ctx->state[0] += a;
   ctx->state[1] += b;
   ctx->state[2] += c;
   ctx->state[3] += d;
   ctx->state[4] += e;
   ctx->state[5] += f;
   ctx->state[6] += g;
   ctx->state[7] += h;
}

#if defined __x86_64__ && (defined __GNUC__ || defined __clang__)
#define HAVE_SHA_NI 1

// The same compression function with the SHA extensions: computing cache
// keys hashes megabytes of IR for big functions while the simulation waits
__attribute__((target("sha,sse4.1,ssse3")))
static void sha256_transform_ni(sha256_t *ctx, const uint8_t block[64])
{
   const __m128i bswap =
      _mm_set_epi64x(0x0c0d0e0f08090a0bull, 0x0405060700010203ull);

   __m128i tmp = _mm_loadu_si128((const __m128i *)&ctx->state[0]);
   __m128i state1 = _mm_loadu_si128((const __m128i *)&ctx->state[4]);
   tmp = _mm_shuffle_epi32(tmp, 0xb1);                // CDAB
   state1 = _mm_shuffle_epi32(state1, 0x1b);          // EFGH
   __m128i state0 = _mm_alignr_epi8(tmp, state1, 8);  // ABEF
   state1 = _mm_blend_epi16(state1, tmp, 0xf0);       // CDGH

   const __m128i abef_save = state0;
   const __m128i cdgh_save = state1;

   __m128i w[4];
   for (int i = 0; i < 16; i++) {
      if (i < 4) {
         const __m128i m = _mm_loadu_si128((const __m128i *)(block + 16 * i));
         w[i] = _mm_shuffle_epi8(m, bswap);
      }
      else {
         // W[t] = s1(W[t-2]) + W[t-7] + s0(W[t-15]) + W[t-16]
         __m128i x = _mm_sha256msg1_epu32(w[i & 3], w[(i + 1) & 3]);
         x = _mm_add_epi32(x, _mm_alignr_epi8(w[(i + 3) & 3],
                                              w[(i + 2) & 3], 4));
         w[i & 3] = _mm_sha256msg2_epu32(x, w[(i + 3) & 3]);
      }

      __m128i msg = _mm_add_epi32(
         w[i & 3], _mm_loadu_si128((const __m128i *)&sha256_k[4 * i]));
      state1 = _mm_sha256rnds2_epu32(state1, state0, msg);
      msg = _mm_shuffle_epi32(msg, 0x0e);
      state0 = _mm_sha256rnds2_epu32(state0, state1, msg);
   }

   state0 = _mm_add_epi32(state0, abef_save);
   state1 = _mm_add_epi32(state1, cdgh_save);

   tmp = _mm_shuffle_epi32(state0, 0x1b);              // FEBA
   state1 = _mm_shuffle_epi32(state1, 0xb1);           // DCHG
   state0 = _mm_blend_epi16(tmp, state1, 0xf0);        // DCBA
   state1 = _mm_alignr_epi8(state1, tmp, 8);           // ABEF

   _mm_storeu_si128((__m128i *)&ctx->state[0], state0);
   _mm_storeu_si128((__m128i *)&ctx->state[4], state1);
}

static bool sha256_have_ni(void)
{
   unsigned a, b, c, d;
   if (!__get_cpuid(1, &a, &b, &c, &d))
      return false;
   else if (!(c & bit_SSE4_1) || !(c & bit_SSSE3))
      return false;
   else if (!__get_cpuid_count(7, 0, &a, &b, &c, &d))
      return false;
   else
      return (b & bit_SHA) != 0;
}
#endif

static void sha256_transform(sha256_t *ctx, const uint8_t block[64])
{
#ifdef HAVE_SHA_NI
   static int have_ni = -1;
   if (unlikely(relaxed_load(&have_ni) < 0))
      relaxed_store(&have_ni, sha256_have_ni());
   if (likely(have_ni)) {
      sha256_transform_ni(ctx, block);
      return;
   }
#endif
   sha256_transform_c(ctx, block);
}

static void sha256_init(sha256_t *ctx)
{
   ctx->state[0] = 0x6a09e667u;
   ctx->state[1] = 0xbb67ae85u;
   ctx->state[2] = 0x3c6ef372u;
   ctx->state[3] = 0xa54ff53au;
   ctx->state[4] = 0x510e527fu;
   ctx->state[5] = 0x9b05688cu;
   ctx->state[6] = 0x1f83d9abu;
   ctx->state[7] = 0x5be0cd19u;
   ctx->bitlen   = 0;
   ctx->buflen   = 0;
}

static void sha256_update_slow(sha256_t *ctx, const void *data, size_t len)
{
   const uint8_t *p = data;
   ctx->bitlen += (uint64_t)len * 8;

   if (ctx->buflen > 0) {
      const size_t take = MIN(len, sizeof(ctx->buf) - ctx->buflen);
      memcpy(ctx->buf + ctx->buflen, p, take);
      ctx->buflen += take;
      p += take;
      len -= take;

      if (ctx->buflen == sizeof(ctx->buf)) {
         sha256_transform(ctx, ctx->buf);
         ctx->buflen = 0;
      }
   }

   while (len >= sizeof(ctx->buf)) {
      sha256_transform(ctx, p);
      p += sizeof(ctx->buf);
      len -= sizeof(ctx->buf);
   }

   if (len > 0) {
      memcpy(ctx->buf, p, len);
      ctx->buflen = len;
   }
}

static inline void sha256_update(sha256_t *ctx, const void *data, size_t len)
{
   // Keys are built from many small fields: append those to the buffer
   if (likely(ctx->buflen + len < sizeof(ctx->buf))) {
      memcpy(ctx->buf + ctx->buflen, data, len);
      ctx->buflen += len;
      ctx->bitlen += (uint64_t)len * 8;
   }
   else
      sha256_update_slow(ctx, data, len);
}

static void sha256_final(sha256_t *ctx, uint8_t out[32])
{
   ctx->buf[ctx->buflen++] = 0x80;
   if (ctx->buflen > 56) {
      memset(ctx->buf + ctx->buflen, 0, sizeof(ctx->buf) - ctx->buflen);
      sha256_transform(ctx, ctx->buf);
      ctx->buflen = 0;
   }

   memset(ctx->buf + ctx->buflen, 0, 56 - ctx->buflen);
   for (int i = 0; i < 8; i++)
      ctx->buf[56 + i] = (uint8_t)(ctx->bitlen >> ((7 - i) * 8));

   sha256_transform(ctx, ctx->buf);

   for (int i = 0; i < 8; i++) {
      out[i * 4 + 0] = (uint8_t)(ctx->state[i] >> 24);
      out[i * 4 + 1] = (uint8_t)(ctx->state[i] >> 16);
      out[i * 4 + 2] = (uint8_t)(ctx->state[i] >> 8);
      out[i * 4 + 3] = (uint8_t)(ctx->state[i]);
   }
}

void jit_cache_sha256(const void *data, size_t len, uint8_t out[32])
{
   sha256_t ctx;
   sha256_init(&ctx);
   sha256_update(&ctx, data, len);
   sha256_final(&ctx, out);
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
   // FNV-1a over the name and the shape of the code, so a function with
   // the same name in another design rarely matches; zero marks an empty
   // slot in the table
   uint64_t h = UINT64_C(0xcbf29ce484222325);
   for (const char *p = istr(f->name); *p; p++)
      h = (h ^ (uint8_t)*p) * UINT64_C(0x100000001b3);

   const uint32_t shape[] = { f->nirs, f->nregs, f->framesz, f->cpoolsz };
   for (int i = 0; i < ARRAY_LEN(shape); i++)
      h = (h ^ shape[i]) * UINT64_C(0x100000001b3);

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
   A(uint32_t) slot_map;
   bool        want_slots;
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

static uint32_t reloc_intern(reloc_table_t *rt, reloc_kind_t kind, void *ptr)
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
   }

   if (rt->want_slots)
      APUSH(rt->slot_map, slot);

   return slot;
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

void jit_cache_prepare_slots(jit_cache_t *cache, jit_func_t *f, bool huge,
                             uint8_t opt_level, jit_cache_key_t *key_out,
                             void ***relocs_out, unsigned *nrelocs_out,
                             uint32_t **slot_map_out, unsigned *nslots_out,
                             bool *uses_cpool_out)
{
   const bool compute_key = (key_out != NULL) && jit_cache_enabled(cache);

   sha256_t ctx;
   if (compute_key) {
      sha256_init(&ctx);

      static const char magic[] = "NVC_JIT_CACHE_V1";
      sha256_update(&ctx, magic, sizeof(magic) - 1);
      hash_u32(&ctx, NVC_JIT_CACHE_ABI);
      hash_str(&ctx, cache->build_fp);

      // ABI struct layout constants used by emitted IR
      hash_u64(&ctx, sizeof(jit_func_t));
      hash_u64(&ctx, offsetof(jit_func_t, entry));
      hash_u64(&ctx, offsetof(jit_func_t, relocs));
      hash_u64(&ctx, offsetof(jit_func_t, cpool));
      hash_u64(&ctx, sizeof(jit_anchor_t));
      hash_u64(&ctx, offsetof(jit_anchor_t, caller));
      hash_u64(&ctx, offsetof(jit_anchor_t, func));
      hash_u64(&ctx, offsetof(jit_anchor_t, irpos));
      hash_u64(&ctx, offsetof(jit_anchor_t, watermark));
      hash_u64(&ctx, sizeof(tlab_t));
      hash_u64(&ctx, offsetof(tlab_t, alloc));
      hash_u64(&ctx, offsetof(tlab_t, limit));
      hash_u64(&ctx, offsetof(tlab_t, mem_dirty));
      hash_u64(&ctx, offsetof(tlab_t, data));
      hash_u64(&ctx, sizeof(sig_shared_t));
      hash_u64(&ctx, sizeof(jit_ir_t));
      hash_u64(&ctx, sizeof(jit_value_t));
      hash_u64(&ctx, RT_ALIGN_MASK);

      // Inline test for zero-delay transactions (cgen_quiet_waveform)
      hash_u64(&ctx, offsetof(tlab_t, quiet));
      hash_u64(&ctx, sizeof(rt_quiet_t));
      hash_u64(&ctx, offsetof(rt_quiet_t, budget));
      hash_u64(&ctx, offsetof(rt_quiet_t, next_is_delta));
      hash_u64(&ctx, (uint64_t)QUIET_WIDTH_OFFSET);
      hash_u64(&ctx, (uint64_t)QUIET_SFLAGS_OFFSET);
      hash_u64(&ctx, (uint64_t)QUIET_VALUE_OFFSET);
      hash_u32(&ctx, quiet_source_mask(QUIET_FLAG_BUSY));
      hash_u32(&ctx, quiet_source_mask(QUIET_FLAG_WAS_ACTIVE));

      // Target & codegen configuration
      hash_str(&ctx, cache->triple);
      hash_str(&ctx, cache->cpu);
      hash_str(&ctx, cache->features);
      hash_u32(&ctx, cache->cfg.code_model);
      hash_u32(&ctx, cache->cfg.reloc_mode);
      hash_u8(&ctx, cache->cfg.preserve_fp);
      hash_u8(&ctx, cache->cfg.debug_build);
      hash_u8(&ctx, cache->cfg.enable_dwarf);
      hash_u8(&ctx, cache->cfg.opaque_ptrs);
      hash_u8(&ctx, cache->cfg.elf_relocs);
      hash_u32(&ctx, cache->cfg.inline_limit);
      hash_u8(&ctx, huge ? 1 : 0);
      hash_u8(&ctx, opt_level);
      hash_u8(&ctx, (uint8_t)opt_get_int(OPT_TWO_STATE));
      if (opt_get_int(OPT_ISLAND_SPEC))
         hash_u8(&ctx, 0x5a);   // Keys without NVC_ISLAND_SPEC unchanged

      // Canonical function metadata & constant pool
      hash_u32(&ctx, f->nirs);
      hash_u32(&ctx, f->nregs);
      hash_u32(&ctx, f->framesz);
      hash_u32(&ctx, f->cpoolsz);
      if (f->cpoolsz > 0)
         sha256_update(&ctx, f->cpool, f->cpoolsz);
   }

   reloc_table_t rt = {
      .relocs     = AINIT,
      .kinds      = AINIT,
      .slot_map   = AINIT,
      .want_slots = (slot_map_out != NULL),
   };

   bool uses_cpool = false;
   const bool enable_dwarf = cache ? (cache->cfg.enable_dwarf != 0) : false;
   const uint32_t inline_limit = cache ? cache->cfg.inline_limit : 0;

   for (unsigned i = 0; i < f->nirs; i++) {
      const jit_ir_t *ir = &(f->irbuf[i]);
      uint32_t arg_slots[2] = { 0, 0 };

      if (ir->op == J_CALL) {
         assert(ir->arg1.kind == JIT_VALUE_HANDLE);
         jit_func_t *callee = jit_get_func(f->jit, ir->arg1.handle);
         arg_slots[0] = reloc_intern(&rt, RELOC_CALL, callee);
      }
      else if (ir->op == MACRO_GETPRIV) {
         assert(ir->arg1.kind == JIT_VALUE_HANDLE);
         jit_func_t *target = jit_get_func(f->jit, ir->arg1.handle);
         arg_slots[0] = reloc_intern(
            &rt, RELOC_PRIV, jit_get_privdata_ptr(target->jit, target));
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
                                              (void *)(intptr_t)args[a].int64);
               break;
            case JIT_VALUE_LOCUS:
               arg_slots[a] = reloc_intern(&rt, RELOC_LOCUS, args[a].locus);
               break;
            case JIT_VALUE_HANDLE:
               arg_slots[a] = reloc_intern(&rt, RELOC_HANDLE,
                                           (void *)(uintptr_t)args[a].handle);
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
         hash_value(&ctx, ir->arg2, false, false, arg_slots[1],
                    enable_dwarf, inline_limit);
      }
   }

   free(rt.htab);
   ACLEAR(rt.kinds);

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
      if (strlen(de->d_name) != 2)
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

   char *path LOCAL = xasprintf("%s/%c%c/%s.o", dir, hex[0], hex[1], hex);
   int fd = open(path, O_RDONLY | O_BINARY);
   if (fd < 0)
      return false;

   struct stat st;
   if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)
       || st.st_size <= (off_t)sizeof(jit_cache_hdr_t)
       || (uint64_t)st.st_size > sizeof(jit_cache_hdr_t) + JIT_CACHE_MAX_SIZE) {
      close(fd);
      (void)unlink(path);
      return false;
   }

   jit_cache_hdr_t hdr;
   if (!read_all(fd, &hdr, sizeof(hdr))) {
      close(fd);
      (void)unlink(path);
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
      return false;
   }

   void *buf = xmalloc((size_t)hdr.payload_size);
   if (!read_all(fd, buf, (size_t)hdr.payload_size)) {
      free(buf);
      close(fd);
      (void)unlink(path);
      return false;
   }

   close(fd);

   uint8_t digest[32];
   jit_cache_sha256(buf, (size_t)hdr.payload_size, digest);
   if (memcmp(digest, hdr.payload_hash, 32) != 0) {
      free(buf);
      (void)unlink(path);
      return false;
   }

#ifndef __MINGW32__
   const time_t now = time(NULL);
   if (now > st.st_mtime && (now - st.st_mtime) > 60)
      (void)utimensat(AT_FDCWD, path, NULL, 0);
#endif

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

      if (!jit_cache_enabled(cache) || jit_is_shutdown(jit))
         return false;

      cache_mutex_lock(&cache->inflight_mtx);
      if (cache_inflight_find(cache, key) < 0) {
         APUSH(cache->inflight, *key);
         cache_mutex_unlock(&cache->inflight_mtx);
         *claimed_out = true;
         return false;
      }

      bool waited = false;
      while (cache_inflight_find(cache, key) >= 0 && !jit_is_shutdown(jit)) {
         waited = true;
         cache_cond_wait(&cache->inflight_cv, &cache->inflight_mtx);
      }
      cache_mutex_unlock(&cache->inflight_mtx);

      if (jit_is_shutdown(jit))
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
                     const void *data, size_t size)
{
   if (data == NULL || size == 0 || size > JIT_CACHE_MAX_SIZE)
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
   if (close(fd) != 0 || !ok || cache_rename(tmp, dst) != 0) {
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

   char *hints LOCAL = xasprintf("%s/" JIT_HINT_FILE, dir);
   (void)unlink(hints);

   DIR *root = opendir(dir);
   if (root == NULL)
      return;

   struct dirent *de;
   while ((de = readdir(root)) != NULL) {
      if (strlen(de->d_name) != 2)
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
}
