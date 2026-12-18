#ifndef HOME_SIM_COMMON_H
#define HOME_SIM_COMMON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define DEVICE_PORT 45001
#define DEFAULT_DEVICE_PASSWORD "1"
#define NAME_SIZE 385
#define TEXT_SIZE (3 * NAME_SIZE)
#define UUID_SIZE 37
#define TOKEN_SIZE 65

int64_t now_ms(void);
bool number(const char *text, uint64_t *value);
bool valid_id(const char *text);
bool valid_uuid(const char *text);
bool valid_password(const char *text);
bool valid_login_password(const char *text);
bool uuid_create(char result[UUID_SIZE]);
void encode_text(const char *text, char out[TEXT_SIZE]);
bool decode_text(const char *text, char *out, size_t size);
int words(char *line, char **fields, size_t size);



// dùng để  ghép nội dung response trước khi server gửi cho client
typedef struct {
    char *data;
    size_t size;
    size_t capacity;
    bool failed;
} Buffer;

void append(Buffer *buffer, const char *format, ...)
    __attribute__((format(printf, 2, 3)));

typedef bool (*FileWriter)(FILE *, const void *);
bool save_file(const char *path, FileWriter write_data, const void *data);
void *add_record(void **records, size_t *count, size_t size);

#endif
