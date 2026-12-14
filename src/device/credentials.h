#ifndef HOME_SIM_CREDENTIALS_H
#define HOME_SIM_CREDENTIALS_H

#define CREDENTIAL_SALT_BYTES 16
#define CREDENTIAL_HASH_BYTES 32

typedef struct {
    unsigned char salt[CREDENTIAL_SALT_BYTES];
    unsigned char hash[CREDENTIAL_HASH_BYTES];
} PasswordVerifier;

/* Returns 1 on success, 0 if OpenSSL fails. */
int password_create(const char *password, PasswordVerifier *verifier);
int password_check(const char *password, const PasswordVerifier *verifier);
int token_create(char token[65]);
int token_hash(const char *token, char hash[65]);

#endif
