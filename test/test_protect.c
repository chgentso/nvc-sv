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

#include <string.h>

#ifdef HAVE_MBEDTLS
#include <mbedtls/aes.h>
#include <mbedtls/pk.h>
#include <mbedtls/version.h>
#endif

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

#ifdef HAVE_MBEDTLS
START_TEST(test_mbedtls_smoke)
{
   // FIPS-197 appendix C.1 AES-128 known answer
   static const unsigned char key[16] = {
      0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
      0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f
   };
   static const unsigned char plain[16] = {
      0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
      0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff
   };
   static const unsigned char cipher[16] = {
      0x69, 0xc4, 0xe0, 0xd8, 0x6a, 0x7b, 0x04, 0x30,
      0xd8, 0xcd, 0xb7, 0x80, 0x70, 0xb4, 0xc5, 0x5a
   };

   mbedtls_aes_context aes;
   mbedtls_aes_init(&aes);

   unsigned char out[16];
   ck_assert_int_eq(mbedtls_aes_setkey_dec(&aes, key, 128), 0);
   ck_assert_int_eq(mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_DECRYPT,
                                          cipher, out), 0);
   ck_assert_mem_eq(out, plain, sizeof(plain));

   mbedtls_aes_free(&aes);

   mbedtls_pk_context pk;
   mbedtls_pk_init(&pk);
   ck_assert_int_eq(mbedtls_pk_get_type(&pk), MBEDTLS_PK_NONE);
   mbedtls_pk_free(&pk);
}
END_TEST
#endif

Suite *get_protect_tests(void)
{
   Suite *s = suite_create("protect");

   TCase *tc = nvc_unit_test();
   tcase_add_test(tc, test_available);
   tcase_add_test(tc, test_key_paths);
#ifdef HAVE_MBEDTLS
   tcase_add_test(tc, test_mbedtls_smoke);
#endif
   suite_add_tcase(s, tc);

   return s;
}
