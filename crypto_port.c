/* SPDX-License-Identifier: Apache-2.0 */
#include <aes.h>
#include <psa/crypto.h>
#include <sha.h>
#include <string.h>

#include "port.h"

int32_t ck_platform_aes256(uint8_t encrypt, const uint8_t key[32], const uint8_t iv[16], uint8_t *data, size_t length) {
  return aes_crypt(AES_MODE_CBC, encrypt ? AES_OP_ENCRYPT : AES_OP_DECRYPT, AES_KEY_256, key, iv, data, data, length);
}

void ck_platform_sha384(const uint8_t *input, size_t n, uint8_t out[SHA384_DIGEST_LENGTH]) {
  size_t written = 0;
  if (psa_crypto_init() != PSA_SUCCESS ||
      psa_hash_compute(PSA_ALG_SHA_384, input, n, out, SHA384_DIGEST_LENGTH, &written) != PSA_SUCCESS ||
      written != SHA384_DIGEST_LENGTH) {
    memset(out, 0, SHA384_DIGEST_LENGTH);
  }
}

void ck_platform_sha384_init(sha512_ctx_t *ctx) {
  ctx->op = psa_hash_operation_init();
  psa_crypto_init();
  psa_hash_setup(&ctx->op, PSA_ALG_SHA_384);
}

void ck_platform_sha384_final(sha512_ctx_t *ctx, uint8_t digest[SHA384_DIGEST_LENGTH]) {
  size_t written = 0;
  psa_hash_finish(&ctx->op, digest, SHA384_DIGEST_LENGTH, &written);
}

void ck_platform_serial(uint8_t output[4]) { board_serial(output); }
