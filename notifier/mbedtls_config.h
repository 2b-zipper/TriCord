// mbedTLS 2.28 configuration for TriCord Notifier: a TLS 1.2 client and nothing else, to stay small in
// the memory region the system modules share (portlibs' build brings ~300 KB of code we never call).
// Enough for discord.com (Cloudflare): ECDHE (P-256, P-384, X25519) with AES-GCM, ECDSA or RSA certificates.
#ifndef NOTIFIER_MBEDTLS_CONFIG_H
#define NOTIFIER_MBEDTLS_CONFIG_H

// System
#define MBEDTLS_HAVE_TIME
#define MBEDTLS_HAVE_TIME_DATE          // certificate validity dates (the 3DS clock)
#define MBEDTLS_NO_PLATFORM_ENTROPY     // the notifier adds the console's generator (ps:ps)
#define MBEDTLS_DEPRECATED_REMOVED

// Crypto
#define MBEDTLS_AES_C
#define MBEDTLS_AES_ROM_TABLES
#define MBEDTLS_AES_FEWER_TABLES
#define MBEDTLS_GCM_C
#define MBEDTLS_CIPHER_C
#define MBEDTLS_MD_C
#define MBEDTLS_SHA256_C
#define MBEDTLS_SHA256_SMALLER
#define MBEDTLS_SHA512_C                // SHA-384, and the entropy pool
#define MBEDTLS_SHA512_SMALLER
#define MBEDTLS_ENTROPY_C
#define MBEDTLS_CTR_DRBG_C
#define MBEDTLS_BIGNUM_C
#define MBEDTLS_ECP_C
#define MBEDTLS_ECP_NIST_OPTIM
#define MBEDTLS_ECP_WINDOW_SIZE         2
#define MBEDTLS_ECP_FIXED_POINT_OPTIM   0
#define MBEDTLS_ECP_DP_SECP256R1_ENABLED
#define MBEDTLS_ECP_DP_SECP384R1_ENABLED
#define MBEDTLS_ECP_DP_CURVE25519_ENABLED
#define MBEDTLS_ECDH_C
#define MBEDTLS_ECDSA_C
#define MBEDTLS_RSA_C
#define MBEDTLS_PKCS1_V15
#define MBEDTLS_PKCS1_V21               // RSA-PSS signatures in certificates
#define MBEDTLS_ASN1_PARSE_C
#define MBEDTLS_ASN1_WRITE_C
#define MBEDTLS_OID_C
#define MBEDTLS_PK_C
#define MBEDTLS_PK_PARSE_C
#define MBEDTLS_BASE64_C
#define MBEDTLS_PEM_PARSE_C

// Certificates
#define MBEDTLS_X509_USE_C
#define MBEDTLS_X509_CRT_PARSE_C
#define MBEDTLS_X509_RSASSA_PSS_SUPPORT

// TLS client
#define MBEDTLS_SSL_TLS_C
#define MBEDTLS_SSL_CLI_C
#define MBEDTLS_SSL_PROTO_TLS1_2
#define MBEDTLS_KEY_EXCHANGE_ECDHE_ECDSA_ENABLED
#define MBEDTLS_KEY_EXCHANGE_ECDHE_RSA_ENABLED
#define MBEDTLS_SSL_SERVER_NAME_INDICATION
#define MBEDTLS_SSL_EXTENDED_MASTER_SECRET
#define MBEDTLS_SSL_SESSION_TICKETS     // client side: a resumed handshake (no key exchange, no certificates)
#define MBEDTLS_SSL_ENCRYPT_THEN_MAC
#define MBEDTLS_SSL_IN_CONTENT_LEN      16384   // a server may send full-size records
#define MBEDTLS_SSL_OUT_CONTENT_LEN     2048    // we only send small GET requests

#include "mbedtls/check_config.h"

#endif
