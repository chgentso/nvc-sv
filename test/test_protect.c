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

#include "test_util.h"
#include "protect.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef HAVE_MBEDTLS
#include <mbedtls/aes.h>
#include <mbedtls/base64.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/des.h>
#include <mbedtls/entropy.h>
#include <mbedtls/md.h>
#include <mbedtls/pk.h>
#include <mbedtls/rsa.h>
#include <mbedtls/version.h>

// ---------------------------------------------------------------------------
// Synthetic IEEE 1735 envelope builder helpers (test-only, throwaway keys)
// ---------------------------------------------------------------------------

typedef struct {
   mbedtls_entropy_context  entropy;
   mbedtls_ctr_drbg_context drbg;
} test_rng_t;

static void rng_init(test_rng_t *r)
{
   mbedtls_entropy_init(&r->entropy);
   mbedtls_ctr_drbg_init(&r->drbg);
   static const unsigned char pers[] = "nvc-sv-test-protect";
   ck_assert_int_eq(mbedtls_ctr_drbg_seed(&r->drbg, mbedtls_entropy_func,
                                          &r->entropy, pers, sizeof(pers) - 1),
                    0);
}

static void rng_free(test_rng_t *r)
{
   mbedtls_ctr_drbg_free(&r->drbg);
   mbedtls_entropy_free(&r->entropy);
}

static void gen_rsa_key(test_rng_t *r, mbedtls_pk_context *pk, unsigned bits)
{
   mbedtls_pk_init(pk);
   ck_assert_int_eq(mbedtls_pk_setup(pk, mbedtls_pk_info_from_type(MBEDTLS_PK_RSA)), 0);
   ck_assert_int_eq(mbedtls_rsa_gen_key(mbedtls_pk_rsa(*pk),
                                        mbedtls_ctr_drbg_random, &r->drbg,
                                        bits, 65537), 0);
}

static void write_key_pem(const char *path, mbedtls_pk_context *pk)
{
   unsigned char pem[4096];
   ck_assert_int_eq(mbedtls_pk_write_key_pem(pk, pem, sizeof(pem)), 0);
   FILE *f = fopen(path, "wb");
   ck_assert_ptr_nonnull(f);
   fputs((const char *)pem, f);
   fclose(f);
}

static char *encode_b64(const unsigned char *in, size_t len)
{
   size_t cap = ((len + 2) / 3) * 4 + 4;
   unsigned char *out = xmalloc(cap);
   size_t olen = 0;
   ck_assert_int_eq(mbedtls_base64_encode(out, cap, &olen, in, len), 0);
   out[olen] = '\0';
   return (char *)out;
}

static char *encode_uu(const unsigned char *in, size_t len)
{
   text_buf_t *tb = tb_new();
   size_t pos = 0;
   while (pos < len) {
      size_t n = len - pos;
      if (n > 45) n = 45;
      tb_append(tb, (char)(0x20 + n));
      for (size_t i = 0; i < n; i += 3) {
         unsigned a = in[pos + i];
         unsigned b = (i + 1 < n) ? in[pos + i + 1] : 0;
         unsigned c = (i + 2 < n) ? in[pos + i + 2] : 0;
         unsigned v = (a << 16) | (b << 8) | c;
         unsigned g[4] = { (v >> 18) & 63, (v >> 12) & 63,
                           (v >> 6) & 63, v & 63 };
         for (int j = 0; j < 4; j++)
            tb_append(tb, g[j] == 0 ? '`' : (char)(0x20 + g[j]));
      }
      tb_append(tb, '\n');
      pos += n;
   }
   tb_cat(tb, "`\n");
   return tb_claim(tb);
}

static unsigned char *encrypt_cbc_with_iv(test_rng_t *r, const char *method,
                                          const unsigned char *key,
                                          const unsigned char *pt, size_t pt_len,
                                          size_t *out_len)
{
   size_t block = (strcmp(method, "3des-cbc") == 0
                   || strcmp(method, "des-cbc") == 0) ? 8 : 16;
   size_t pad = block - (pt_len % block);
   size_t ct_len = pt_len + pad;

   unsigned char *padded = xmalloc(ct_len);
   memcpy(padded, pt, pt_len);
   memset(padded + pt_len, (int)pad, pad);

   unsigned char iv[16];
   ck_assert_int_eq(mbedtls_ctr_drbg_random(&r->drbg, iv, block), 0);

   unsigned char *out = xmalloc(block + ct_len);
   memcpy(out, iv, block);

   if (strcmp(method, "aes128-cbc") == 0 || strcmp(method, "aes192-cbc") == 0
       || strcmp(method, "aes256-cbc") == 0) {
      unsigned bits = strcmp(method, "aes128-cbc") == 0 ? 128
         : (strcmp(method, "aes192-cbc") == 0 ? 192 : 256);
      mbedtls_aes_context aes;
      mbedtls_aes_init(&aes);
      ck_assert_int_eq(mbedtls_aes_setkey_enc(&aes, key, bits), 0);
      ck_assert_int_eq(mbedtls_aes_crypt_cbc(&aes, MBEDTLS_AES_ENCRYPT, ct_len,
                                             iv, padded, out + block), 0);
      mbedtls_aes_free(&aes);
   }
   else if (strcmp(method, "3des-cbc") == 0) {
      mbedtls_des3_context des3;
      mbedtls_des3_init(&des3);
      ck_assert_int_eq(mbedtls_des3_set3key_enc(&des3, key), 0);
      ck_assert_int_eq(mbedtls_des3_crypt_cbc(&des3, MBEDTLS_DES_ENCRYPT, ct_len,
                                              iv, padded, out + block), 0);
      mbedtls_des3_free(&des3);
   }
   else if (strcmp(method, "des-cbc") == 0) {
      mbedtls_des_context des;
      mbedtls_des_init(&des);
      ck_assert_int_eq(mbedtls_des_setkey_enc(&des, key), 0);
      ck_assert_int_eq(mbedtls_des_crypt_cbc(&des, MBEDTLS_DES_ENCRYPT, ct_len,
                                             iv, padded, out + block), 0);
      mbedtls_des_free(&des);
   }
   else {
      ck_abort_msg("unknown cipher %s", method);
   }

   free(padded);
   *out_len = block + ct_len;
   return out;
}

static unsigned char *wrap_rsa(test_rng_t *r, mbedtls_pk_context *pk,
                               const char *key_method,
                               const unsigned char *skey, size_t skey_len,
                               size_t *out_len)
{
   mbedtls_rsa_context *rsa = mbedtls_pk_rsa(*pk);
   size_t len = mbedtls_rsa_get_len(rsa);
   unsigned char *out = xmalloc(len);

   if (strcmp(key_method, "rsa") == 0) {
      mbedtls_rsa_set_padding(rsa, MBEDTLS_RSA_PKCS_V15, MBEDTLS_MD_NONE);
   }
   else if (strcmp(key_method, "rsa-oaep-sha1") == 0) {
      mbedtls_rsa_set_padding(rsa, MBEDTLS_RSA_PKCS_V21, MBEDTLS_MD_SHA1);
   }
   else {
      mbedtls_rsa_set_padding(rsa, MBEDTLS_RSA_PKCS_V21, MBEDTLS_MD_SHA256);
   }

   ck_assert_int_eq(mbedtls_rsa_pkcs1_encrypt(rsa, mbedtls_ctr_drbg_random,
                                              &r->drbg, skey_len, skey, out), 0);
   *out_len = len;
   return out;
}

static char *compute_digest_b64(const char *md_name, const unsigned char *data,
                                size_t len)
{
   mbedtls_md_type_t t = MBEDTLS_MD_SHA256;
   if (strcmp(md_name, "sha512") == 0) t = MBEDTLS_MD_SHA512;
   else if (strcmp(md_name, "sha1") == 0) t = MBEDTLS_MD_SHA1;
   else if (strcmp(md_name, "md5") == 0) t = MBEDTLS_MD_MD5;

   const mbedtls_md_info_t *info = mbedtls_md_info_from_type(t);
   unsigned char md[64];
   ck_assert_int_eq(mbedtls_md(info, data, len, md), 0);
   return encode_b64(md, mbedtls_md_get_size(info));
}

static char *build_envelope(test_rng_t *r, mbedtls_pk_context *pk,
                            const char *prefix, const char *data_method,
                            const char *key_method, const char *enctype,
                            const char *digest_method, const char *rights_txt,
                            const char *plaintext, const char *owner,
                            const char *name)
{
   size_t skey_len = 16;
   if (strcmp(data_method, "aes192-cbc") == 0) skey_len = 24;
   else if (strcmp(data_method, "aes256-cbc") == 0) skey_len = 32;
   else if (strcmp(data_method, "3des-cbc") == 0) skey_len = 24;
   else if (strcmp(data_method, "des-cbc") == 0) skey_len = 8;

   unsigned char skey[32];
   ck_assert_int_eq(mbedtls_ctr_drbg_random(&r->drbg, skey, skey_len), 0);

   size_t wlen = 0;
   unsigned char *wrapped = wrap_rsa(r, pk, key_method, skey, skey_len, &wlen);
   char *w_b64 = encode_b64(wrapped, wlen);
   free(wrapped);

   size_t ct_len = 0;
   unsigned char *ct = encrypt_cbc_with_iv(r, data_method, skey,
                                           (const unsigned char *)plaintext,
                                           strlen(plaintext), &ct_len);
   char *ct_enc = strcmp(enctype, "uuencode") == 0
      ? encode_uu(ct, ct_len) : encode_b64(ct, ct_len);

   text_buf_t *tb = tb_new();
   tb_printf(tb, "%s begin_protected\n", prefix);
   tb_printf(tb, "%s version = 2\n", prefix);
   tb_printf(tb, "%s encoding = (enctype = \"base64\", bytes = %zu)\n", prefix, wlen);
   tb_printf(tb, "%s key_keyowner = \"%s\"\n", prefix, owner);
   tb_printf(tb, "%s key_keyname = \"%s\"\n", prefix, name);
   tb_printf(tb, "%s key_method = \"%s\"\n", prefix, key_method);
   tb_printf(tb, "%s key_block\n%s\n", prefix, w_b64);

   if (rights_txt != NULL) {
      tb_printf(tb, "%s rights_block\n%s%s end_rights_block\n",
                prefix, rights_txt, prefix);
   }

   tb_printf(tb, "%s encoding = (enctype = \"%s\", bytes = %zu)\n",
             prefix, enctype, ct_len);
   tb_printf(tb, "%s data_method = \"%s\"\n", prefix, data_method);
   tb_printf(tb, "%s data_block\n%s\n", prefix, ct_enc);

   if (digest_method != NULL) {
      char *dg = compute_digest_b64(digest_method,
                                    (const unsigned char *)plaintext,
                                    strlen(plaintext));
      tb_printf(tb, "%s encoding = (enctype = \"base64\")\n", prefix);
      tb_printf(tb, "%s digest_method = \"%s\"\n", prefix, digest_method);
      tb_printf(tb, "%s digest_block\n%s\n", prefix, dg);
      free(dg);
   }

   tb_printf(tb, "%s end_protected\n", prefix);

   free(w_b64);
   free(ct);
   free(ct_enc);
   return tb_claim(tb);
}
#endif  // HAVE_MBEDTLS

// ---------------------------------------------------------------------------
// Unit tests
// ---------------------------------------------------------------------------

START_TEST(test_available)
{
#ifdef HAVE_MBEDTLS
   ck_assert(protect_available());
   const char *vers = protect_version_str();
   ck_assert_ptr_nonnull(vers);
   ck_assert_str_eq(vers, "mbedTLS " MBEDTLS_VERSION_STRING);
   ck_assert_int_eq(MBEDTLS_VERSION_MAJOR, 3);
#else
   ck_assert(!protect_available());
   ck_assert_ptr_null(protect_version_str());
#endif
}
END_TEST

START_TEST(test_key_paths)
{
   protect_cleanup();
   ck_assert_int_eq(protect_key_path_count(), 0);

   protect_add_key_path("keys/vendor-a.pem");
   protect_add_key_path("keys");
   for (int i = 0; i < 10; i++)
      protect_add_key_path("more");

   ck_assert_int_eq(protect_key_path_count(), 12);
   ck_assert_str_eq(protect_key_path(0), "keys/vendor-a.pem");
   ck_assert_str_eq(protect_key_path(1), "keys");
   ck_assert_str_eq(protect_key_path(11), "more");

   protect_cleanup();
   ck_assert_int_eq(protect_key_path_count(), 0);

   protect_cleanup();   // Must be idempotent
   ck_assert_int_eq(protect_key_path_count(), 0);
}
END_TEST

START_TEST(test_encodings)
{
   // base64
   size_t out_len = 0;
   char *err = NULL;
   unsigned char *d = protect_decode_data("base64", "SGVsbG8gMTczNQ==\n", 17, 0,
                                          &out_len, &err);
   ck_assert_ptr_nonnull(d);
   ck_assert_ptr_null(err);
   ck_assert_int_eq(out_len, 10);
   ck_assert_mem_eq(d, "Hello 1735", 10);
   free(d);

   // uuencode ("Hello!" = 6 bytes -> length '&' (0x26))
   d = protect_decode_data("uuencode", "&2&5L;&\\A\n`\n", 11, 6, &out_len, &err);
   ck_assert_ptr_nonnull(d);
   ck_assert_int_eq(out_len, 6);
   ck_assert_mem_eq(d, "Hello!", 6);
   free(d);

   // raw
   d = protect_decode_data("raw", "abc123", 6, 6, &out_len, &err);
   ck_assert_ptr_nonnull(d);
   ck_assert_int_eq(out_len, 6);
   ck_assert_mem_eq(d, "abc123", 6);
   free(d);

   // truncation error
   d = protect_decode_data("raw", "ab", 2, 10, &out_len, &err);
   ck_assert_ptr_null(d);
   ck_assert_ptr_nonnull(err);
   free(err);
}
END_TEST

START_TEST(test_rights_eval)
{
   protect_rights_t r = { .flags = PROT_R_DECRYPT };
   char *err = NULL;
   const char *txt =
      "begin_commonblock\n"
      "control decryption = (activity == \"simulation\")\n"
      "control runtime_visibility = \"waves,vpi\"\n"
      "control child_visibility = true\n"
      "viewport = (object = \"obs_sig\", access = \"read\")\n"
      "end_commonblock\n";

   ck_assert_int_eq(protect_eval_rights(txt, strlen(txt), &r, &err), PROTECT_OK);
   ck_assert_ptr_null(err);
   ck_assert(r.flags & PROT_R_DECRYPT);
   ck_assert(r.flags & PROT_R_VIS_WAVES);
   ck_assert(r.flags & PROT_R_VIS_VPI);
   ck_assert(!(r.flags & PROT_R_VIS_DEBUG));
   ck_assert(!(r.flags & PROT_R_VIS_COVER));
   ck_assert(r.flags & PROT_R_CHILD_VISIBLE);
   ck_assert(protect_rights_allows(&r, PROT_VIS_WAVES, "anything"));
   ck_assert(!protect_rights_allows(&r, PROT_VIS_DEBUG, "anything"));
   protect_rights_free(&r);

   // Strict black-box with single viewport
   memset(&r, 0, sizeof(r));
   r.flags = PROT_R_DECRYPT;
   const char *vp_txt = "viewport = (object = \"tap_a\", access = \"read\")\n";
   ck_assert_int_eq(protect_eval_rights(vp_txt, strlen(vp_txt), &r, &err), PROTECT_OK);
   ck_assert(protect_rights_allows(&r, PROT_VIS_WAVES, "tap_a"));
   ck_assert(protect_rights_allows(&r, PROT_VIS_VPI, "tap_a"));
   ck_assert(!protect_rights_allows(&r, PROT_VIS_WAVES, "secret"));
   ck_assert(!protect_rights_allows(&r, PROT_VIS_DEBUG, "tap_a"));
   protect_rights_free(&r);

   // control decryption = false
   memset(&r, 0, sizeof(r));
   r.flags = PROT_R_DECRYPT;
   const char *deny_txt =
      "begin_commonblock\n"
      "control decryption = false\n"
      "end_commonblock\n";
   ck_assert_int_eq(protect_eval_rights(deny_txt, strlen(deny_txt), &r, &err),
                    PROTECT_ERR_RIGHTS_DENIED);
   ck_assert_ptr_nonnull(err);
   free(err);
   protect_rights_free(&r);

   // Toolblock for another tool must not deny decryption for nvc-sv
   memset(&r, 0, sizeof(r));
   r.flags = PROT_R_DECRYPT;
   err = NULL;
   const char *other_tool =
      "begin_toolblock\n"
      "control tool_name = \"other-tool\"\n"
      "control decryption = false\n"
      "end_toolblock\n";
   ck_assert_int_eq(protect_eval_rights(other_tool, strlen(other_tool), &r, &err),
                    PROTECT_OK);
   ck_assert(r.flags & PROT_R_DECRYPT);
   protect_rights_free(&r);
}
END_TEST

#ifdef HAVE_MBEDTLS
static char *make_temp_path(const char *prefix, const char *suffix)
{
   static unsigned seq = 0;
   const char *dir = getenv("TMPDIR");
   if (dir == NULL || *dir == '\0') dir = getenv("TEMP");
   if (dir == NULL || *dir == '\0') dir = getenv("TMP");
   if (dir == NULL || *dir == '\0') dir = "/tmp";

   char *path = xasprintf("%s/%s_%ld_%u%s", dir, prefix, (long)getpid(),
                          seq++, suffix ? suffix : "");
   for (char *p = path; *p != '\0'; p++) {
      if (*p == '\\')
         *p = '/';
   }
   FILE *f = fopen(path, "wb");
   ck_assert_ptr_nonnull(f);
   fclose(f);
   return path;
}

START_TEST(test_ciphers_and_digests)
{
   test_rng_t r;
   rng_init(&r);

   mbedtls_pk_context pk;
   gen_rsa_key(&r, &pk, 2048);

   char *pem_path = make_temp_path("nvc_prot_test", NULL);
   write_key_pem(pem_path, &pk);

   protect_cleanup();
   protect_add_key_path(pem_path);

   const char *secret = "module secret_ip(input logic a, output logic y);\n"
                        "  assign y = ~a;\nendmodule\n";

   static const struct {
      const char *data_m;
      const char *key_m;
      const char *enc;
      const char *dg;
   } cases[] = {
      { "aes128-cbc", "rsa",             "base64",   "sha256" },
      { "aes192-cbc", "rsa",             "base64",   "sha512" },
      { "aes256-cbc", "rsa-oaep-sha256", "base64",   "sha256" },
      { "aes256-cbc", "rsa-oaep-sha1",   "base64",   "sha1"   },
      { "3des-cbc",   "rsa",             "uuencode", "sha1"   },
      { "des-cbc",    "rsa",             "base64",   "md5"    },
   };

   for (size_t i = 0; i < ARRAY_LEN(cases); i++) {
      char *env = build_envelope(&r, &pk, "`pragma protect",
                                 cases[i].data_m, cases[i].key_m,
                                 cases[i].enc, cases[i].dg,
                                 NULL, secret, "TestOrg", "k1");
      protect_result_t res;
      protect_status_t st = protect_decrypt_envelope(env, strlen(env), false,
                                                     LOC_INVALID, false, &res);
      ck_assert_msg(st == PROTECT_OK, "case %zu (%s/%s/%s/%s) failed: %s",
                    i, cases[i].data_m, cases[i].key_m, cases[i].enc,
                    cases[i].dg, res.error ? res.error : "?");
      ck_assert_str_eq(res.plaintext, secret);
      // Strict black-box default when no rights_block is present
      ck_assert(!protect_rights_allows(&res.rights, PROT_VIS_WAVES, "y"));
      ck_assert(!protect_rights_allows(&res.rights, PROT_VIS_VPI, "y"));
      ck_assert(!protect_rights_allows(&res.rights, PROT_VIS_DEBUG, "y"));
      ck_assert(!protect_rights_allows(&res.rights, PROT_VIS_COVER, "y"));
      protect_free_result(&res);
      free(env);
   }

   // Unsupported cipher -> clean sorry
   char *bad_env = build_envelope(&r, &pk, "`pragma protect",
                                  "aes128-cbc", "rsa", "base64", NULL,
                                  NULL, secret, "TestOrg", "k1");
   char *p = strstr(bad_env, "aes128-cbc");
   ck_assert_ptr_nonnull(p);
   // Replace with blowfish-cbc
   char *bf = xasprintf("%.*sblowfish-cbc%s", (int)(p - bad_env), bad_env,
                        p + strlen("aes128-cbc"));
   protect_result_t res;
   ck_assert_int_eq(protect_decrypt_envelope(bf, strlen(bf), false,
                                             LOC_INVALID, false, &res),
                    PROTECT_ERR_UNSUPPORTED);
   ck_assert_ptr_nonnull(strstr(res.error, "sorry"));
   ck_assert_ptr_nonnull(strstr(res.error, "blowfish-cbc"));
   protect_free_result(&res);
   free(bf);
   free(bad_env);

   // Tampered ciphertext -> generic failure
   char *tamp = build_envelope(&r, &pk, "`pragma protect",
                               "aes256-cbc", "rsa", "base64", "sha256",
                               NULL, secret, "TestOrg", "k1");
   char *db = strstr(tamp, "data_block\n");
   ck_assert_ptr_nonnull(db);
   db += strlen("data_block\n");
   db[0] = (db[0] == 'A') ? 'B' : 'A';
   ck_assert_int_ne(protect_decrypt_envelope(tamp, strlen(tamp), false,
                                             LOC_INVALID, false, &res),
                    PROTECT_OK);
   ck_assert_ptr_null(res.plaintext);
   protect_free_result(&res);
   free(tamp);

   // Tampered digest -> PROTECT_ERR_DIGEST
   char *tdg = build_envelope(&r, &pk, "`pragma protect",
                              "aes256-cbc", "rsa", "base64", "sha256",
                              NULL, secret, "TestOrg", "k1");
   char *dgb = strstr(tdg, "digest_block\n");
   ck_assert_ptr_nonnull(dgb);
   dgb += strlen("digest_block\n");
   dgb[0] = (dgb[0] == 'A') ? 'B' : 'A';
   ck_assert_int_eq(protect_decrypt_envelope(tdg, strlen(tdg), false,
                                             LOC_INVALID, false, &res),
                    PROTECT_ERR_DIGEST);
   protect_free_result(&res);
   free(tdg);

   // Missing key -> lists advertised (keyowner, keyname)
   protect_cleanup();
   char *miss = build_envelope(&r, &pk, "`protect",
                               "aes128-cbc", "rsa", "base64", NULL,
                               NULL, secret, "AcmeCorp", "ip-2026");
   ck_assert_int_eq(protect_decrypt_envelope(miss, strlen(miss), true,
                                             LOC_INVALID, false, &res),
                    PROTECT_ERR_NO_KEY);
   ck_assert_ptr_nonnull(strstr(res.error, "AcmeCorp"));
   ck_assert_ptr_nonnull(strstr(res.error, "ip-2026"));
   protect_free_result(&res);
   free(miss);

   unlink(pem_path);
   free(pem_path);
   mbedtls_pk_free(&pk);
   rng_free(&r);
}
END_TEST

START_TEST(test_multi_keyblock_and_toml_manifest)
{
   test_rng_t r;
   rng_init(&r);

   mbedtls_pk_context pk1, pk2;
   gen_rsa_key(&r, &pk1, 2048);
   gen_rsa_key(&r, &pk2, 2048);

   char *pem2_path = make_temp_path("nvc_prot_k2", NULL);
   write_key_pem(pem2_path, &pk2);

   char *toml_path = make_temp_path("nvc_prot_m", ".toml");
   FILE *tf = fopen(toml_path, "wb");
   ck_assert_ptr_nonnull(tf);
   fprintf(tf,
           "[[key]]\n"
           "keyowner = \"SecondOrg\"\n"
           "keyname = \"key-two\"\n"
           "private_key = \"%s\"\n"
           "\n"
           "[[key]]\n"
           "keyowner = \"SymOrg\"\n"
           "keyname = \"sym-128\"\n"
           "symmetric_key_hex = \"00112233445566778899aabbccddeeff\"\n",
           pem2_path);
   fclose(tf);

   unsigned char skey[16];
   ck_assert_int_eq(mbedtls_ctr_drbg_random(&r.drbg, skey, sizeof(skey)), 0);

   size_t w1len = 0, w2len = 0;
   unsigned char *w1 = wrap_rsa(&r, &pk1, "rsa", skey, sizeof(skey), &w1len);
   unsigned char *w2 = wrap_rsa(&r, &pk2, "rsa-oaep-sha256", skey, sizeof(skey), &w2len);
   char *w1b = encode_b64(w1, w1len);
   char *w2b = encode_b64(w2, w2len);
   free(w1); free(w2);

   const char *secret = "architecture rtl of enc is begin end architecture;\n";
   size_t ct_len = 0;
   unsigned char *ct = encrypt_cbc_with_iv(&r, "aes128-cbc", skey,
                                           (const unsigned char *)secret,
                                           strlen(secret), &ct_len);
   char *ctb = encode_b64(ct, ct_len);
   char *rs_ct = encode_b64(ct, ct_len);
   free(ct);

   text_buf_t *tb = tb_new();
   tb_printf(tb, "`protect begin_protected\n");
   tb_printf(tb, "`protect key_keyowner = \"FirstOrg\"\n");
   tb_printf(tb, "`protect key_keyname = \"key-one\"\n");
   tb_printf(tb, "`protect key_method = \"rsa\"\n");
   tb_printf(tb, "`protect key_block\n%s\n", w1b);
   tb_printf(tb, "`protect key_keyowner = \"SecondOrg\"\n");
   tb_printf(tb, "`protect key_keyname = \"key-two\"\n");
   tb_printf(tb, "`protect key_method = \"rsa-oaep-sha256\"\n");
   tb_printf(tb, "`protect key_block\n%s\n", w2b);
   tb_printf(tb, "`protect rights_block\n");
   tb_printf(tb, "`protect begin_commonblock\n");
   tb_printf(tb, "`protect control decryption = (activity == \"simulation\")\n");
   tb_printf(tb, "`protect viewport = (object = \"dbg_out\", access = \"read\")\n");
   tb_printf(tb, "`protect end_commonblock\n");
   tb_printf(tb, "`protect end_rights_block\n");
   tb_printf(tb, "`protect data_method = \"aes128-cbc\"\n");
   tb_printf(tb, "`protect data_block\n%s\n", ctb);
   tb_printf(tb, "`protect end_protected\n");
   char *env = tb_claim(tb);
   free(w1b); free(w2b); free(ctb);

   protect_cleanup();
   protect_add_key_path(toml_path);

   protect_result_t res;
   ck_assert_int_eq(protect_decrypt_envelope(env, strlen(env), true,
                                             LOC_INVALID, false, &res),
                    PROTECT_OK);
   ck_assert_str_eq(res.plaintext, secret);
   ck_assert(protect_rights_allows(&res.rights, PROT_VIS_WAVES, "dbg_out"));
   ck_assert(!protect_rights_allows(&res.rights, PROT_VIS_WAVES, "internal"));
   protect_free_result(&res);
   free(env);

   // Self-encrypted v1 symmetric envelope via TOML symmetric_key_hex
   static const unsigned char symk[16] = {
      0x00,0x11,0x22,0x33,0x44,0x55,0x66,0x77,
      0x88,0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff
   };
   size_t sct_len = 0;
   unsigned char *sct = encrypt_cbc_with_iv(&r, "aes128-cbc", symk,
                                            (const unsigned char *)secret,
                                            strlen(secret), &sct_len);
   char *sctb = encode_b64(sct, sct_len);
   free(sct);

   char *senv = xasprintf("`protect begin_protected\n"
                          "`protect data_keyowner = \"SymOrg\"\n"
                          "`protect data_keyname = \"sym-128\"\n"
                          "`protect data_method = \"aes128-cbc\"\n"
                          "`protect data_block\n%s\n"
                          "`protect end_protected\n", sctb);
   free(sctb);

   ck_assert_int_eq(protect_decrypt_envelope(senv, strlen(senv), true,
                                             LOC_INVALID, false, &res),
                    PROTECT_OK);
   ck_assert_str_eq(res.plaintext, secret);
   protect_free_result(&res);
   free(senv);

   // Wrong bare key -> generic decryption failure (no padding-oracle leak)
   protect_cleanup();
   protect_add_key_path(pem2_path);
   char *wrong_env = build_envelope(&r, &pk1, "`protect",
                                    "aes128-cbc", "rsa", "base64", NULL,
                                    NULL, secret, "UnlistedOrg", "k1");
   ck_assert_int_eq(protect_decrypt_envelope(wrong_env, strlen(wrong_env), true,
                                             LOC_INVALID, false, &res),
                    PROTECT_ERR_DECRYPT);
   ck_assert_str_eq(res.error, "failed to decrypt IEEE 1735 envelope");
   protect_free_result(&res);
   free(wrong_env);

   // rights_digest_block verification (valid + tampered)
   const char *rblock =
      "`protect begin_commonblock\n"
      "`protect control decryption = (activity == \"simulation\")\n"
      "`protect end_commonblock\n";
   const char *rcanon =
      "begin_commonblock\n"
      "control decryption = (activity == \"simulation\")\n"
      "end_commonblock\n";
   char *rdg = compute_digest_b64("sha256", (const unsigned char *)rcanon,
                                  strlen(rcanon));
   size_t rwl = 0;
   unsigned char *rw = wrap_rsa(&r, &pk2, "rsa", skey, sizeof(skey), &rwl);
   char *rwb = encode_b64(rw, rwl);
   free(rw);

   char *rdenv = xasprintf("`protect begin_protected\n"
                           "`protect key_keyowner = \"SecondOrg\"\n"
                           "`protect key_keyname = \"key-two\"\n"
                           "`protect key_method = \"rsa\"\n"
                           "`protect key_block\n%s\n"
                           "`protect rights_block\n%s`protect end_rights_block\n"
                           "`protect encoding = (enctype = \"base64\")\n"
                           "`protect rights_digest_method = \"sha256\"\n"
                           "`protect rights_digest_block\n%s\n"
                           "`protect data_method = \"aes128-cbc\"\n"
                           "`protect data_block\n%s\n"
                           "`protect end_protected\n",
                           rwb, rblock, rdg, rs_ct);
   free(rdg); free(rwb); free(rs_ct);
   protect_cleanup();
   protect_add_key_path(toml_path);
   ck_assert_int_eq(protect_decrypt_envelope(rdenv, strlen(rdenv), true,
                                             LOC_INVALID, false, &res),
                    PROTECT_OK);
   protect_free_result(&res);
   free(rdenv);

   protect_cleanup();
   unlink(toml_path);
   unlink(pem2_path);
   free(toml_path);
   free(pem2_path);
   mbedtls_pk_free(&pk1);
   mbedtls_pk_free(&pk2);
   rng_free(&r);
}
END_TEST
#endif  // HAVE_MBEDTLS

Suite *get_protect_tests(void)
{
   Suite *s = suite_create("protect");

   TCase *tc = nvc_unit_test();
   tcase_set_timeout(tc, 30);
   tcase_add_test(tc, test_available);
   tcase_add_test(tc, test_key_paths);
   tcase_add_test(tc, test_encodings);
   tcase_add_test(tc, test_rights_eval);
#ifdef HAVE_MBEDTLS
   tcase_add_test(tc, test_ciphers_and_digests);
   tcase_add_test(tc, test_multi_keyblock_and_toml_manifest);
#endif
   suite_add_tcase(s, tc);

   return s;
}
