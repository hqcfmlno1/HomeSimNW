#include "credentials.h"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <stddef.h>
#include <string.h>

#define PASSWORD_ITERATIONS 210000

/* Chuyen mang byte thanh chuoi hex thuong de luu hoac truyen. */
static void hex_encode(const unsigned char *bytes, size_t length, char *out)
{
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < length; i++) {
        out[2 * i] = digits[bytes[i] >> 4];
        out[2 * i + 1] = digits[bytes[i] & 15];
    }
    out[2 * length] = '\0';
}

/* Dung PBKDF2-HMAC-SHA256 de tao gia tri bam mat khau voi salt. */
static int derive_password(const char *password, const unsigned char *salt,
                           unsigned char *hash)
{
    size_t length = strlen(password);
    if (length < 8 || length > 64)
        return 0;
    return PKCS5_PBKDF2_HMAC(password, (int)length, salt, CREDENTIAL_SALT_BYTES,
                             PASSWORD_ITERATIONS, EVP_sha256(),
                             CREDENTIAL_HASH_BYTES, hash) == 1;
}

/* Tao salt ngau nhien va gia tri bam de luu bo kiem chung mat khau. */
int password_create(const char *password, PasswordVerifier *verifier)
{
    PasswordVerifier result;
    if (RAND_bytes(result.salt, sizeof(result.salt)) != 1 ||
        !derive_password(password, result.salt, result.hash)) {
        OPENSSL_cleanse(&result, sizeof(result));
        return 0;
    }
    *verifier = result;
    OPENSSL_cleanse(&result, sizeof(result));
    return 1;
}

/*
 * Bam mat khau nhap voi salt da luu va so sanh voi gia tri bam trong bo kiem
 * chung.
 */
int password_check(const char *password, const PasswordVerifier *verifier)
{
    unsigned char candidate[CREDENTIAL_HASH_BYTES];
    int ok = derive_password(password, verifier->salt, candidate);
    int equal = ok && CRYPTO_memcmp(candidate, verifier->hash, sizeof(candidate)) == 0;
    OPENSSL_cleanse(candidate, sizeof(candidate));
    return equal;
}

/* Sinh token tu 32 byte ngau nhien va bieu dien bang 64 ky tu hex thuong. */
int token_create(char token[65])
{
    unsigned char bytes[32];
    if (RAND_bytes(bytes, sizeof(bytes)) != 1)
        return 0;
    hex_encode(bytes, sizeof(bytes), token);
    OPENSSL_cleanse(bytes, sizeof(bytes));
    return 1;
}

/* Kiem tra token dung dinh dang va tinh SHA-256 de doi chieu tren server. */
int token_hash(const char *token, char hash[65])
{
    if (strlen(token) != 64)
        return 0;
    for (size_t i = 0; i < 64; i++) {
        if (!((token[i] >= '0' && token[i] <= '9') ||
              (token[i] >= 'a' && token[i] <= 'f')))
            return 0;
    }
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int length = 0;
    if (EVP_Digest(token, 64, digest, &length, EVP_sha256(), NULL) != 1 || length != 32)
        return 0;
    hex_encode(digest, length, hash);
    OPENSSL_cleanse(digest, sizeof(digest));
    return 1;
}
