// SPDX-License-Identifier: GPL-3.0-only
// Host adapter uses real OpenSSL SHA-256 to exercise production hash checks.
#pragma once
#include <openssl/evp.h>
struct mbedtls_sha256_context { EVP_MD_CTX* context = nullptr; };
inline void mbedtls_sha256_init(mbedtls_sha256_context* c) { c->context = EVP_MD_CTX_new(); }
inline void mbedtls_sha256_free(mbedtls_sha256_context* c) { EVP_MD_CTX_free(c->context); c->context = nullptr; }
inline int mbedtls_sha256_starts_ret(mbedtls_sha256_context* c, int) {
    return EVP_DigestInit_ex(c->context, EVP_sha256(), nullptr) == 1 ? 0 : -1;
}
inline int mbedtls_sha256_update_ret(mbedtls_sha256_context* c, const unsigned char* p, size_t n) {
    return EVP_DigestUpdate(c->context, p, n) == 1 ? 0 : -1;
}
inline int mbedtls_sha256_finish_ret(mbedtls_sha256_context* c, unsigned char* p) {
    unsigned length = 0;
    return EVP_DigestFinal_ex(c->context, p, &length) == 1 && length == 32 ? 0 : -1;
}
inline int mbedtls_sha256_ret(const unsigned char* p, size_t n, unsigned char* output, int) {
    unsigned length = 0;
    return EVP_Digest(p, n, output, &length, EVP_sha256(), nullptr) == 1 && length == 32 ? 0 : -1;
}
