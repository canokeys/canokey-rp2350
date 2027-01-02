/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Persist a per-device P-384 attestation key and self-signed certificate when
 * they are missing. Rust firmware 4 requires this material before makeCredential.
 * An already stored pair is left untouched so a later admin install survives.
 */
#include <ecc.h>
#include <memzero.h>
#include <stdio.h>
#include <string.h>

#include "attestation.h"
#include "pico/unique_id.h"
#include "port.h"

#define CTAP_ATTESTATION_KEY 0x6b
#define CTAP_CERTIFICATE 0x6c
#define CTAP_PRIVATE_KEY_BYTES 48
#define CTAP_CERT_LIMIT 1152
#define CERT_BUFFER_SIZE 1024

void ck_platform_sha384(const uint8_t *input, size_t n, uint8_t out[48]);

static bool attestation_present(void) {
  uint8_t key[CTAP_PRIVATE_KEY_BYTES];
  const int key_len = record_read(CTAP_ATTESTATION_KEY, 0, key, sizeof(key));
  const int cert_len = record_size(CTAP_CERTIFICATE);
  memzero(key, sizeof(key));
  return key_len == CTAP_PRIVATE_KEY_BYTES && cert_len > 0 && cert_len <= CTAP_CERT_LIMIT;
}

static size_t sign_tbs(const uint8_t *tbs, size_t tbs_len, uint8_t sig[ATTESTATION_MAX_SIGNATURE_LENGTH],
                       void *ctx) {
  uint8_t digest[48];
  uint8_t raw[96];
  ck_platform_sha384(tbs, tbs_len, digest);
  if (ecc_sign(SECP384R1, ctx, digest, sizeof(digest), raw) != 0) {
    memzero(digest, sizeof(digest));
    memzero(raw, sizeof(raw));
    return 0;
  }
  const size_t n = ecdsa_sig2ansi(48, raw, sig);
  memzero(digest, sizeof(digest));
  memzero(raw, sizeof(raw));
  return n;
}

int board_provision_attestation(void) {
  if (attestation_present()) return 0;

  static uint8_t certificate[CERT_BUFFER_SIZE];
  ecc_key_t key;
  uint8_t serial[ATTESTATION_SERIAL_LENGTH];
  char common_name[64];
  char id[PICO_UNIQUE_BOARD_ID_SIZE_BYTES * 2 + 1];

  pico_get_unique_board_id_string(id, sizeof(id));
  snprintf(common_name, sizeof(common_name), "CanoKey RP2350 %s", id);
  random_buffer(serial, sizeof(serial));

  int ret = -1;
  if (ecc_generate(SECP384R1, &key) != 0) goto cleanup;
  const size_t len =
      attestation_build_certificate(certificate, sizeof(certificate), key.pub, serial, common_name, sign_tbs, &key);
  if (len == 0 || len > CTAP_CERT_LIMIT) goto cleanup;
  // The key goes first: a certificate without it still counts as missing.
  if (record_replace(CTAP_ATTESTATION_KEY, key.pri, CTAP_PRIVATE_KEY_BYTES) != CTAP_PRIVATE_KEY_BYTES) goto cleanup;
  if (record_replace(CTAP_CERTIFICATE, certificate, len) != (int)len) goto cleanup;
  ret = 0;

cleanup:
  memzero(&key, sizeof(key));
  memzero(certificate, sizeof(certificate));
  memzero(serial, sizeof(serial));
  return ret;
}
