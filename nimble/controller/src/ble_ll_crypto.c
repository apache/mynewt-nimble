/*
 * Licensed to the Apache Software Foundation (ASF) under one
 * or more contributor license agreements.  See the NOTICE file
 * distributed with this work for additional information
 * regarding copyright ownership.  The ASF licenses this file
 * to you under the Apache License, Version 2.0 (the
 * "License"); you may not use this file except in compliance
 * with the License.  You may obtain a copy of the License at
 *
 *  http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing,
 * software distributed under the License is distributed on an
 * "AS IS" BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY
 * KIND, either express or implied.  See the License for the
 * specific language governing permissions and limitations
 * under the License.
 */

#include <stdint.h>
#include <string.h>
#include <nimble/ble.h>
#include <controller/ble_ll.h>
#include <controller/ble_ll_crypto.h>
#include <controller/ble_hw.h>
#include <mbedtls/aes.h>
#include <mbedtls/cmac.h>
#include <os/os_mbuf.h>

int
ble_ll_crypto_cmac(const uint8_t *key, const uint8_t *in, int len,
                   uint8_t *out)
{
    if (mbedtls_cipher_cmac(mbedtls_cipher_info_from_type(MBEDTLS_CIPHER_AES_128_ECB),
                            key, 128, in, len, out)) {
        return -1;
    }

    return 0;
}

int
ble_ll_crypto_h8(const uint8_t *k, const uint8_t *s, const uint8_t *key_id,
                 uint8_t *out)
{
    uint8_t ik[16];
    int rc;

    rc = ble_ll_crypto_cmac(s, k, 16, ik);
    if (rc) {
        return rc;
    }

    return ble_ll_crypto_cmac(ik, key_id, 4, out);
}

int
ble_ll_crypto_mic_check(const uint8_t *key, uint64_t pkt_counter,
                        uint8_t dir_bit, const uint8_t *iv, uint8_t hdr_byte,
                        const struct os_mbuf *om, uint16_t off, uint8_t len)
{
    /* Not on the stack: the LL task stack is small */
    static mbedtls_aes_context aes;
    uint8_t nonce[13];
    uint8_t blk[16];
    uint8_t x[16];
    uint8_t mic[BLE_LL_DATA_MIC_LEN];
    uint8_t pos;
    uint8_t n;
    int rc;
    int i;

    /* Core 6.0, Vol 6, Part E, 2.1: CCM with M = 4, L = 2 */
    put_le32(&nonce[0], pkt_counter);
    nonce[4] = ((pkt_counter >> 32) & 0x7f) | (dir_bit ? 0x80 : 0);
    memcpy(&nonce[5], iv, 8);

    mbedtls_aes_init(&aes);
    rc = mbedtls_aes_setkey_enc(&aes, key, 128);
    if (rc != 0) {
        goto done;
    }

    /* B0 */
    x[0] = 0x49;
    memcpy(&x[1], nonce, sizeof(nonce));
    x[14] = 0;
    x[15] = len;
    rc = mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_ENCRYPT, x, x);
    if (rc != 0) {
        goto done;
    }

    /* B1: the masked header octet is the only additional data */
    memset(blk, 0, sizeof(blk));
    blk[1] = 1;
    blk[2] = hdr_byte;
    for (i = 0; i < 16; i++) {
        x[i] ^= blk[i];
    }
    rc = mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_ENCRYPT, x, x);
    if (rc != 0) {
        goto done;
    }

    for (pos = 0; pos < len; pos += n) {
        n = min(16, len - pos);
        memset(blk, 0, sizeof(blk));
        rc = os_mbuf_copydata(om, off + pos, n, blk);
        if (rc != 0) {
            goto done;
        }
        for (i = 0; i < 16; i++) {
            x[i] ^= blk[i];
        }
        rc = mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_ENCRYPT, x, x);
        if (rc != 0) {
            goto done;
        }
    }

    /* The MIC is encrypted with the key stream block A0 */
    blk[0] = 0x01;
    memcpy(&blk[1], nonce, sizeof(nonce));
    blk[14] = 0;
    blk[15] = 0;
    rc = mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_ENCRYPT, blk, blk);
    if (rc != 0) {
        goto done;
    }

    rc = os_mbuf_copydata(om, off + len, sizeof(mic), mic);
    if (rc != 0) {
        goto done;
    }

    for (i = 0; i < BLE_LL_DATA_MIC_LEN; i++) {
        if ((x[i] ^ blk[i]) != mic[i]) {
            rc = -1;
            break;
        }
    }

done:
    mbedtls_aes_free(&aes);

    return rc == 0 ? 0 : -1;
}
