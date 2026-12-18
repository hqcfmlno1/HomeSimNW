#define _POSIX_C_SOURCE 200809L
#include "common.h"

#include <errno.h>
#include <openssl/rand.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* Lay thoi diem hien tai theo Unix epoch, tinh bang mili giay. */
int64_t now_ms(void)
{
    struct timespec time;
    clock_gettime(CLOCK_REALTIME, &time);
    return (int64_t)time.tv_sec * 1000 + time.tv_nsec / 1000000;
}

/* Doc mot so nguyen khong am he thap phan va phat hien tran so. */
bool number(const char *text, uint64_t *value)
{
    if (*text == '\0' || text[strspn(text, "0123456789")] != '\0')
        return false;
    errno = 0;
    unsigned long long result = strtoull(text, NULL, 10);
    if (errno == ERANGE)
        return false;
    *value = result;
    return true;
}

/* Kiem tra byte co the giu nguyen khi ma hoa van ban theo giao thuc. */
static bool unescaped(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
}

/* Kiem tra do dai va tap ky tu duoc chap nhan cho ID thiet bi. */
bool valid_id(const char *text)
{
    size_t length = strlen(text);
    if (length == 0 || length > 64)
        return false;
    for (size_t i = 0; i < length; ++i)
        if (!unescaped((unsigned char)text[i]) || text[i] == '.')
            return false;
    return true;
}

/*
 * Doi mot ky tu hex thanh gia tri tu 0 den 15, hoac tra -1 neu khong hop le.
 */
static int hex_value(unsigned char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

/* Kiem tra cau truc, phien ban va bien the cua UUID v4. */
bool valid_uuid(const char *text)
{
    if (strlen(text) != 36 || text[14] != '4' ||
        strchr("89abAB", text[19]) == NULL)
        return false;
    for (size_t i = 0; i < 36; ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (text[i] != '-')
                return false;
        } else if (hex_value((unsigned char)text[i]) < 0) {
            return false;
        }
    }
    return true;
}

/* Kiem tra mat khau dai 8-64 ky tu ASCII in duoc, khong co khoang trang. */
bool valid_password(const char *text)
{
    size_t length = strlen(text);
    if (length < 8 || length > 64)
        return false;
    for (size_t i = 0; i < length; ++i)
        if ((unsigned char)text[i] < 33 || (unsigned char)text[i] > 126)
            return false;
    return true;
}

/* Chấp nhận mật khẩu khởi tạo hoặc mật khẩu do người dùng đặt. */
bool valid_login_password(const char *text)
{
    return strcmp(text, DEFAULT_DEVICE_PASSWORD) == 0 || valid_password(text);
}

/* Sinh UUID v4 ngau nhien dung lam ID cho ung dung hoac lich hen. */
bool uuid_create(char result[UUID_SIZE])
{
    unsigned char bytes[16];
    if (RAND_bytes(bytes, sizeof(bytes)) != 1)
        return false;
    bytes[6] = (bytes[6] & 0x0f) | 0x40;
    bytes[8] = (bytes[8] & 0x3f) | 0x80;
    char *out = result;
    for (size_t i = 0; i < sizeof(bytes); ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10)
            *out++ = '-';
        snprintf(out, 3, "%02x", (unsigned int)bytes[i]);
        out += 2;
    }
    return true;
}

/*
 * Ma hoa van ban thanh mot truong bang %HH de truyen qua giao thuc hoac luu
 * vao tep.
 */
void encode_text(const char *text, char out[TEXT_SIZE])
{
    static const char hex[] = "0123456789ABCDEF";
    if (*text == '\0')
        *out++ = '~';
    for (size_t i = 0; text[i] != '\0' && i < NAME_SIZE - 1; ++i) {
        unsigned char c = (unsigned char)text[i];
        if (unescaped(c)) {
            *out++ = (char)c;
        } else {
            *out++ = '%';
            *out++ = hex[c >> 4];
            *out++ = hex[c & 15];
        }
    }
    *out = '\0';
}

/*
 * Giai ma %HH va tu choi du lieu sai dinh dang, ky tu dieu khien hoac vuot
 * kich thuoc dem.
 */
bool decode_text(const char *text, char *out, size_t size)
{
    if (strcmp(text, "~") == 0)
        text = "";
    size_t length = 0;
    while (*text) {
        unsigned char c = (unsigned char)*text++;
        if (c == '%' && text[0] && text[1]) {
            int high = hex_value((unsigned char)text[0]);
            int low = hex_value((unsigned char)text[1]);
            if (high < 0 || low < 0)
                return false;
            c = (unsigned char)(16 * high + low);
            text += 2;
        } else if (!unescaped(c)) {
            return false;
        }
        if (c < 32 || c == 127 || length + 1 >= size)
            return false;
        out[length++] = (char)c;
    }
    if (size == 0)
        return false;
    out[length] = '\0';
    return true;
}

/* Tach dong tai cho thanh cac truong va tra -1 neu so truong vuot suc chua. */
int words(char *line, char **fields, size_t size)
{
    char *save;
    int count = 0;
    for (char *word = strtok_r(line, " \t\n", &save); word;
         word = strtok_r(NULL, " \t\n", &save)) {
        if ((size_t)count == size)
            return -1;
        fields[count++] = word;
    }
    return count;
}

/*
 * Noi van ban da dinh dang vao bo dem dong. Danh dau loi neu khong the mo
 * rong dem.
 */
void append(Buffer *buffer, const char *format, ...)
{
    if (buffer->failed)
        return;
    va_list args;
    va_start(args, format);
    va_list measure;
    va_copy(measure, args);
    int length = vsnprintf(NULL, 0, format, measure);
    va_end(measure);
    if (length < 0 || (size_t)length >= SIZE_MAX - buffer->size) {
        buffer->failed = true;
    } else {
        size_t minimum = buffer->size + (size_t)length + 1;
        if (minimum > buffer->capacity) {
            size_t capacity = minimum <= SIZE_MAX / 2 ? 2 * minimum : minimum;
            char *data = realloc(buffer->data, capacity);
            if (!data) {
                buffer->failed = true;
            } else {
                buffer->data = data;
                buffer->capacity = capacity;
            }
        }
        if (!buffer->failed) {
            vsnprintf(buffer->data + buffer->size, buffer->capacity - buffer->size,
                      format, args);
            buffer->size += (size_t)length;
        }
    }
    va_end(args);
}

/* Ghi qua tep tam, dong bo du lieu va chi thay tep dich khi ghi thanh cong. */
bool save_file(const char *path, FileWriter write_data, const void *data)
{
    char temp[4096];
    int length = snprintf(temp, sizeof(temp), "%s.XXXXXX", path);
    if (length < 0 || (size_t)length >= sizeof(temp))
        return false;
    int fd = mkstemp(temp);
    if (fd < 0)
        return false;
    FILE *file = fdopen(fd, "w");
    bool ok = false;
    if (file) {
        ok = write_data(file, data) && fflush(file) == 0 && fsync(fd) == 0;
        if (fclose(file) != 0)
            ok = false;
    } else {
        close(fd);
    }
    if (ok && rename(temp, path) == 0)
        return true;
    unlink(temp);
    return false;
}

/*
 * Mo rong mang them mot ban ghi, khoi tao ban ghi bang 0 va tra con tro den
 * no.
 */
void *add_record(void **records, size_t *count, size_t size)
{
    if (*count >= SIZE_MAX / size)
        return NULL;
    void *data = realloc(*records, (*count + 1) * size);
    if (!data)
        return NULL;
    *records = data;
    void *item = (char *)data + *count * size;
    memset(item, 0, size);
    ++*count;
    return item;
}
