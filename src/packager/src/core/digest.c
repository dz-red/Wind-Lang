// SPDX-License-Identifier: GPL-3.0-only
#include "internal.h"
#include "wndpkg/ffi.h"
#include <stdint.h>
#include <string.h>

/* SHA-256 (FIPS 180-4): офлайн-ядро не линкуется с libcrypto менеджера. */
static uint32_t rotate(uint32_t x, unsigned n) { return (x >> n) | (x << (32 - n)); }

static void block(uint32_t h[8], const unsigned char *p) {
    static const uint32_t k[] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    uint32_t w[64], a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], z = h[7];
    for (int i = 0; i < 16; i++, p += 4)
        w[i] = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
    for (int i = 16; i < 64; i++) {
        uint32_t x = w[i - 15], y = w[i - 2];
        w[i] = w[i - 16] + (rotate(x, 7) ^ rotate(x, 18) ^ (x >> 3)) + w[i - 7] +
               (rotate(y, 17) ^ rotate(y, 19) ^ (y >> 10));
    }
    for (int i = 0; i < 64; i++) {
        uint32_t t = z + (rotate(e, 6) ^ rotate(e, 11) ^ rotate(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
        uint32_t u = (rotate(a, 2) ^ rotate(a, 13) ^ rotate(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        z = g;
        g = f;
        f = e;
        e = d + t;
        d = c;
        c = b;
        b = a;
        a = t + u;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
    h[5] += f;
    h[6] += g;
    h[7] += z;
}

void wpk_sha256_init(WpkSha256 *hash) {
    *hash = (WpkSha256){.state = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19}};
}

void wpk_sha256_update(WpkSha256 *hash, const void *data, size_t size) {
    if (!size) return;
    const unsigned char *p = data;
    size_t used = hash->bytes % 64;
    hash->bytes += size;
    if (used) {
        size_t room = 64 - used;
        size_t n = size < room ? size : room;
        memcpy(hash->pending + used, p, n);
        if (n < room) return;
        block(hash->state, hash->pending);
        p += n;
        size -= n;
    }
    while (size >= 64) {
        block(hash->state, p);
        p += 64;
        size -= 64;
    }
    if (size) memcpy(hash->pending, p, size);
}

void wpk_sha256_finish(WpkSha256 *hash, unsigned char digest[32]) {
    size_t used = hash->bytes % 64;
    hash->pending[used++] = 0x80;
    memset(hash->pending + used, 0, 64 - used);
    if (used > 56) {
        block(hash->state, hash->pending);
        memset(hash->pending, 0, 64);
    }
    for (int i = 0; i < 8; i++)
        hash->pending[63 - i] = (unsigned char)((hash->bytes * 8) >> (8 * i));
    block(hash->state, hash->pending);
    for (int i = 0; i < 32; ++i)
        digest[i] = (unsigned char)(hash->state[i / 4] >> (8 * (3 - i % 4)));
}

void wpk_sha256_hex(const unsigned char bytes[32], char digest[WPK_SHA256]) {
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < 32; ++i) {
        digest[2 * i] = digits[bytes[i] >> 4];
        digest[2 * i + 1] = digits[bytes[i] & 15];
    }
    digest[64] = '\0';
}

int wpk_digest(FILE *file, const char *text, char digest[WPK_SHA256]) {
    const size_t limit = 256u * 1024 * 1024;
    WpkSha256 hash;
    wpk_sha256_init(&hash);
    if (file) {
        unsigned char buf[16384];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, file))) {
            if (n > limit - hash.bytes) return 0;
            wpk_sha256_update(&hash, buf, n);
        }
        if (ferror(file) || fseek(file, 0, SEEK_SET)) return 0;
    } else {
        size_t n = text ? strlen(text) : 0;
        if (n > limit) return 0;
        wpk_sha256_update(&hash, text, n);
    }
    unsigned char bytes[32];
    wpk_sha256_finish(&hash, bytes);
    wpk_sha256_hex(bytes, digest);
    return 1;
}

int wpk_check_digest(FILE *file, const char *expected) {
    char digest[WPK_SHA256];
    return wpk_digest(file, NULL, digest) && !strcmp(digest, expected);
}
