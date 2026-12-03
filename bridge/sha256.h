/*
 * ps5-lightgun - SHA-256 (FIPS 180-4), for the Sinden handshake.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef REAPERD_SHA256_H
#define REAPERD_SHA256_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t h[8];
    uint64_t len;
    uint8_t buf[64];
    size_t n;
} Sha256;

void sha256_init(Sha256 *s);
void sha256_update(Sha256 *s, const void *data, size_t len);
void sha256_final(Sha256 *s, uint8_t out[32]);

#endif
