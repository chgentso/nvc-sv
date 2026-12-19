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

// Synthetic IEEE 1735 v2 envelope generator for regression tests only.
// Generates throwaway RSA keys and envelopes using libmbedcrypto so shell
// tests have no external crypto dependencies.

#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef HAVE_MBEDTLS
int main(void)
{
   fprintf(stderr, "mk_1735: built without mbedTLS\n");
   return 77;  // Automake SKIP
}
#else
#include <mbedtls/aes.h>
#include <mbedtls/base64.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/des.h>
#include <mbedtls/entropy.h>
#include <mbedtls/md.h>
#include <mbedtls/pk.h>
#include <mbedtls/rsa.h>

static void die(const char *msg)
{
   fprintf(stderr, "mk_1735: %s\n", msg);
   exit(1);
}

static unsigned char *read_all(const char *path, size_t *len_out)
{
   FILE *f = fopen(path, "rb");
   if (f == NULL) {
      fprintf(stderr, "mk_1735: cannot open %s\n", path);
      exit(1);
   }
   fseek(f, 0, SEEK_END);
   long sz = ftell(f);
   fseek(f, 0, SEEK_SET);
   if (sz < 0) die("ftell failed");
   unsigned char *buf = malloc((size_t)sz + 1);
   if (buf == NULL) die("out of memory");
   size_t got = sz > 0 ? fread(buf, 1, (size_t)sz, f) : 0;
   fclose(f);
   buf[got] = '\0';
   *len_out = got;
   return buf;
}

static void write_b64_wrapped(FILE *f, const unsigned char *in, size_t len)
{
   size_t cap = ((len + 2) / 3) * 4 + 4;
   unsigned char *b64 = malloc(cap);
   size_t olen = 0;
   if (b64 == NULL || mbedtls_base64_encode(b64, cap, &olen, in, len) != 0)
      die("base64 encode failed");
   for (size_t i = 0; i < olen; i += 76) {
      size_t n = olen - i;
      if (n > 76) n = 76;
      fwrite(b64 + i, 1, n, f);
      fputc('\n', f);
   }
   free(b64);
}

static void write_uu(FILE *f, const unsigned char *in, size_t len)
{
   size_t pos = 0;
   while (pos < len) {
      size_t n = len - pos;
      if (n > 45) n = 45;
      fputc((char)(0x20 + n), f);
      for (size_t i = 0; i < n; i += 3) {
         unsigned a = in[pos + i];
         unsigned b = (i + 1 < n) ? in[pos + i + 1] : 0;
         unsigned c = (i + 2 < n) ? in[pos + i + 2] : 0;
         unsigned v = (a << 16) | (b << 8) | c;
         unsigned g[4] = { (v >> 18) & 63, (v >> 12) & 63,
                           (v >> 6) & 63, v & 63 };
         for (int j = 0; j < 4; j++)
            fputc(g[j] == 0 ? '`' : (char)(0x20 + g[j]), f);
      }
      fputc('\n', f);
      pos += n;
   }
   fputs("`\n", f);
}

static int cmd_keygen(mbedtls_ctr_drbg_context *drbg, const char *out_path,
                      unsigned bits)
{
   mbedtls_pk_context pk;
   mbedtls_pk_init(&pk);
   if (mbedtls_pk_setup(&pk, mbedtls_pk_info_from_type(MBEDTLS_PK_RSA)) != 0)
      die("pk_setup failed");
   if (mbedtls_rsa_gen_key(mbedtls_pk_rsa(pk), mbedtls_ctr_drbg_random, drbg,
                           bits, 65537) != 0)
      die("rsa_gen_key failed");

   unsigned char pem[8192];
   if (mbedtls_pk_write_key_pem(&pk, pem, sizeof(pem)) != 0)
      die("write_key_pem failed");

   FILE *f = fopen(out_path, "wb");
   if (f == NULL) die("cannot create key file");
   fputs((const char *)pem, f);
   fclose(f);
   mbedtls_pk_free(&pk);
   return 0;
}

static int cmd_encrypt(mbedtls_ctr_drbg_context *drbg, int argc, char **argv)
{
   const char *key_path = NULL, *lang = "sv", *in_path = NULL, *out_path = NULL;
   const char *cipher = "aes256-cbc", *key_method = "rsa";
   const char *enctype = "base64", *digest = "sha256";
   const char *owner = "TestIP", *name = "test-key-1";
   const char *rights_file = NULL;

   for (int i = 0; i < argc; i++) {
      if (strcmp(argv[i], "--key") == 0 && i + 1 < argc) key_path = argv[++i];
      else if (strcmp(argv[i], "--lang") == 0 && i + 1 < argc) lang = argv[++i];
      else if (strcmp(argv[i], "--in") == 0 && i + 1 < argc) in_path = argv[++i];
      else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) out_path = argv[++i];
      else if (strcmp(argv[i], "--cipher") == 0 && i + 1 < argc) cipher = argv[++i];
      else if (strcmp(argv[i], "--key-method") == 0 && i + 1 < argc) key_method = argv[++i];
      else if (strcmp(argv[i], "--encoding") == 0 && i + 1 < argc) enctype = argv[++i];
      else if (strcmp(argv[i], "--digest") == 0 && i + 1 < argc) digest = argv[++i];
      else if (strcmp(argv[i], "--owner") == 0 && i + 1 < argc) owner = argv[++i];
      else if (strcmp(argv[i], "--name") == 0 && i + 1 < argc) name = argv[++i];
      else if (strcmp(argv[i], "--rights-file") == 0 && i + 1 < argc) rights_file = argv[++i];
      else {
         fprintf(stderr, "mk_1735: unknown option %s\n", argv[i]);
         return 1;
      }
   }
   if (!key_path || !in_path || !out_path)
      die("encrypt requires --key, --in, --out");

   mbedtls_pk_context pk;
   mbedtls_pk_init(&pk);
   if (mbedtls_pk_parse_keyfile(&pk, key_path, NULL,
                                mbedtls_ctr_drbg_random, drbg) != 0)
      die("failed to load key");

   size_t pt_len = 0;
   unsigned char *pt = read_all(in_path, &pt_len);

   size_t skey_len = 32, block = 16;
   if (strcmp(cipher, "aes128-cbc") == 0) { skey_len = 16; block = 16; }
   else if (strcmp(cipher, "aes192-cbc") == 0) { skey_len = 24; block = 16; }
   else if (strcmp(cipher, "aes256-cbc") == 0) { skey_len = 32; block = 16; }
   else if (strcmp(cipher, "3des-cbc") == 0) { skey_len = 24; block = 8; }
   else if (strcmp(cipher, "des-cbc") == 0) { skey_len = 8; block = 8; }
   else die("unsupported cipher");

   unsigned char skey[32];
   if (mbedtls_ctr_drbg_random(drbg, skey, skey_len) != 0)
      die("rng failed");

   mbedtls_rsa_context *rsa = mbedtls_pk_rsa(pk);
   if (strcmp(key_method, "rsa-oaep-sha256") == 0)
      mbedtls_rsa_set_padding(rsa, MBEDTLS_RSA_PKCS_V21, MBEDTLS_MD_SHA256);
   else if (strcmp(key_method, "rsa-oaep-sha1") == 0)
      mbedtls_rsa_set_padding(rsa, MBEDTLS_RSA_PKCS_V21, MBEDTLS_MD_SHA1);
   else
      mbedtls_rsa_set_padding(rsa, MBEDTLS_RSA_PKCS_V15, MBEDTLS_MD_NONE);

   size_t wlen = mbedtls_rsa_get_len(rsa);
   unsigned char *wrapped = malloc(wlen);
   if (mbedtls_rsa_pkcs1_encrypt(rsa, mbedtls_ctr_drbg_random, drbg,
                                 skey_len, skey, wrapped) != 0)
      die("rsa wrap failed");

   size_t pad = block - (pt_len % block);
   size_t ct_len = pt_len + pad;
   unsigned char *padded = malloc(ct_len);
   memcpy(padded, pt, pt_len);
   memset(padded + pt_len, (int)pad, pad);

   unsigned char iv[16];
   if (mbedtls_ctr_drbg_random(drbg, iv, block) != 0)
      die("iv rng failed");
   unsigned char *ct = malloc(block + ct_len);
   memcpy(ct, iv, block);

   if (block == 16) {
      mbedtls_aes_context aes;
      mbedtls_aes_init(&aes);
      mbedtls_aes_setkey_enc(&aes, skey, (unsigned)(skey_len * 8));
      mbedtls_aes_crypt_cbc(&aes, MBEDTLS_AES_ENCRYPT, ct_len, iv, padded,
                            ct + block);
      mbedtls_aes_free(&aes);
   }
   else if (skey_len == 24) {
      mbedtls_des3_context d3;
      mbedtls_des3_init(&d3);
      mbedtls_des3_set3key_enc(&d3, skey);
      mbedtls_des3_crypt_cbc(&d3, MBEDTLS_DES_ENCRYPT, ct_len, iv, padded,
                             ct + block);
      mbedtls_des3_free(&d3);
   }
   else {
      mbedtls_des_context d;
      mbedtls_des_init(&d);
      mbedtls_des_setkey_enc(&d, skey);
      mbedtls_des_crypt_cbc(&d, MBEDTLS_DES_ENCRYPT, ct_len, iv, padded,
                            ct + block);
      mbedtls_des_free(&d);
   }
   free(padded);

   const char *prefix = (strcmp(lang, "vhdl") == 0) ? "`protect" : "`pragma protect";
   FILE *f = fopen(out_path, "wb");
   if (f == NULL) die("cannot create output file");

   fprintf(f, "%s begin_protected\n", prefix);
   fprintf(f, "%s version = 2\n", prefix);
   fprintf(f, "%s encrypt_agent = \"nvc-sv-test\"\n", prefix);
   fprintf(f, "%s encoding = (enctype = \"base64\", bytes = %zu)\n", prefix, wlen);
   fprintf(f, "%s key_keyowner = \"%s\"\n", prefix, owner);
   fprintf(f, "%s key_keyname = \"%s\"\n", prefix, name);
   fprintf(f, "%s key_method = \"%s\"\n", prefix, key_method);
   fprintf(f, "%s key_block\n", prefix);
   write_b64_wrapped(f, wrapped, wlen);

   if (rights_file != NULL) {
      size_t rlen = 0;
      unsigned char *rt = read_all(rights_file, &rlen);
      fprintf(f, "%s rights_block\n", prefix);
      const char *p = (const char *)rt;
      while (*p != '\0') {
         const char *nl = strchr(p, '\n');
         size_t l = nl ? (size_t)(nl - p) : strlen(p);
         if (l > 0) {
            fprintf(f, "%s %.*s\n", prefix, (int)l, p);
         }
         if (!nl) break;
         p = nl + 1;
      }
      fprintf(f, "%s end_rights_block\n", prefix);
      free(rt);
   }

   fprintf(f, "%s encoding = (enctype = \"%s\", bytes = %zu)\n",
           prefix, enctype, block + ct_len);
   fprintf(f, "%s data_method = \"%s\"\n", prefix, cipher);
   fprintf(f, "%s data_block\n", prefix);
   if (strcmp(enctype, "uuencode") == 0)
      write_uu(f, ct, block + ct_len);
   else
      write_b64_wrapped(f, ct, block + ct_len);

   if (strcmp(digest, "none") != 0) {
      mbedtls_md_type_t mt = MBEDTLS_MD_SHA256;
      if (strcmp(digest, "sha512") == 0) mt = MBEDTLS_MD_SHA512;
      else if (strcmp(digest, "sha1") == 0) mt = MBEDTLS_MD_SHA1;
      else if (strcmp(digest, "md5") == 0) mt = MBEDTLS_MD_MD5;
      const mbedtls_md_info_t *info = mbedtls_md_info_from_type(mt);
      unsigned char md[64];
      mbedtls_md(info, pt, pt_len, md);
      fprintf(f, "%s encoding = (enctype = \"base64\")\n", prefix);
      fprintf(f, "%s digest_method = \"%s\"\n", prefix, digest);
      fprintf(f, "%s digest_block\n", prefix);
      write_b64_wrapped(f, md, mbedtls_md_get_size(info));
   }

   fprintf(f, "%s end_protected\n", prefix);
   fclose(f);

   free(wrapped);
   free(ct);
   free(pt);
   mbedtls_pk_free(&pk);
   return 0;
}

int main(int argc, char **argv)
{
   if (argc < 2) {
      fprintf(stderr, "usage: mk_1735 keygen <out.pem> [bits] | encrypt ...\n");
      return 1;
   }

   mbedtls_entropy_context entropy;
   mbedtls_ctr_drbg_context drbg;
   mbedtls_entropy_init(&entropy);
   mbedtls_ctr_drbg_init(&drbg);
   static const unsigned char pers[] = "nvc-sv-mk1735";
   if (mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy,
                             pers, sizeof(pers) - 1) != 0)
      die("drbg seed failed");

   int rc = 1;
   if (strcmp(argv[1], "keygen") == 0 && argc >= 3) {
      unsigned bits = (argc >= 4) ? (unsigned)atoi(argv[3]) : 2048;
      rc = cmd_keygen(&drbg, argv[2], bits);
   }
   else if (strcmp(argv[1], "encrypt") == 0) {
      rc = cmd_encrypt(&drbg, argc - 2, argv + 2);
   }
   else {
      fprintf(stderr, "mk_1735: bad arguments\n");
   }

   mbedtls_ctr_drbg_free(&drbg);
   mbedtls_entropy_free(&entropy);
   return rc;
}
#endif
