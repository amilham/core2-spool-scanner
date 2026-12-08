// SPDX-License-Identifier: GPL-3.0-only
// Host adapter uses real P-256 public-key and DER-signature verification.
#pragma once
#include <openssl/ec.h>
#include <openssl/ecdsa.h>
#include <openssl/obj_mac.h>
#include <array>
#include <cstring>
constexpr int MBEDTLS_ECP_DP_SECP256R1 = 3;
struct mbedtls_ecp_group { int id = 0; };
struct mbedtls_ecp_point { std::array<unsigned char, 65> bytes{}; };
struct mbedtls_ecdsa_context { mbedtls_ecp_group grp; mbedtls_ecp_point Q; };
inline void mbedtls_ecdsa_init(mbedtls_ecdsa_context*) {}
inline void mbedtls_ecdsa_free(mbedtls_ecdsa_context*) {}
inline int mbedtls_ecp_group_load(mbedtls_ecp_group* group, int id) { group->id = id; return id == 3 ? 0 : -1; }
inline EC_KEY* hostPublicKey(const mbedtls_ecp_point* point) {
    EC_KEY* key = EC_KEY_new_by_curve_name(NID_X9_62_prime256v1);
    const unsigned char* bytes = point->bytes.data();
    if (!o2i_ECPublicKey(&key, &bytes, point->bytes.size())) { EC_KEY_free(key); return nullptr; }
    return key;
}
inline int mbedtls_ecp_point_read_binary(const mbedtls_ecp_group*, mbedtls_ecp_point* point,
                                        const unsigned char* bytes, size_t length) {
    if (length != point->bytes.size() || bytes[0] != 4) return -1;
    std::memcpy(point->bytes.data(), bytes, length);
    EC_KEY* key = hostPublicKey(point);
    if (!key) return -1;
    EC_KEY_free(key); return 0;
}
inline int mbedtls_ecp_check_pubkey(const mbedtls_ecp_group*, const mbedtls_ecp_point* point) {
    EC_KEY* key = hostPublicKey(point);
    const bool valid = key && EC_KEY_check_key(key) == 1;
    EC_KEY_free(key); return valid ? 0 : -1;
}
inline int mbedtls_ecdsa_read_signature(mbedtls_ecdsa_context* context, const unsigned char* digest,
                                       size_t length, const unsigned char* signature, size_t size) {
    EC_KEY* key = hostPublicKey(&context->Q);
    const bool valid = key && ECDSA_verify(0, digest, length, signature, size, key) == 1;
    EC_KEY_free(key); return valid ? 0 : -1;
}
