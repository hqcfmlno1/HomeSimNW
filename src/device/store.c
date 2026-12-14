#define _POSIX_C_SOURCE 200809L
#include "model.h"

#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

/* Giai phong cac mang du lieu dong va dat lai cau truc trang thai thiet bi. */
void free_device(DeviceData *data)
{
    free(data->tokens);
    free(data->timers);
    free(data->days);
    free(data->logs);
    *data = (DeviceData){0};
}

/* Cap phat va sao chep mot mang ban ghi de ban sao co bo nho rieng. */
static void *copy_records(const void *source, size_t count, size_t size)
{
    if (!count)
        return NULL;
    void *copy = malloc(count * size);
    if (copy)
        memcpy(copy, source, count * size);
    return copy;
}

/* Tao ban sao du lieu thiet bi de thu thay doi truoc khi luu vao tep. */
bool clone_device(DeviceData *copy, const DeviceData *source)
{
    *copy = *source;
    copy->tokens = copy_records(source->tokens, source->token_count, sizeof(*source->tokens));
    copy->timers = copy_records(source->timers, source->timer_count, sizeof(*source->timers));
    copy->days = copy_records(source->days, source->day_count, sizeof(*source->days));
    copy->logs = copy_records(source->logs, source->log_count, sizeof(*source->logs));
    if ((copy->token_count && !copy->tokens) || (copy->timer_count && !copy->timers) ||
        (copy->day_count && !copy->days) || (copy->log_count && !copy->logs)) {
        free_device(copy);
        return false;
    }
    return true;
}

/* Ghi mang byte ra tep thanh chuoi ky tu hex thuong. */
static void hex_write(FILE *file, const unsigned char *bytes, size_t length)
{
    for (size_t i = 0; i < length; ++i)
        fprintf(file, "%02x", (unsigned int)bytes[i]);
}

/* Doc chuoi hex thuong dung do dai va giai ma thanh mang byte. */
static bool hex_read(const char *text, unsigned char *bytes, size_t length)
{
    const char *hex = "0123456789abcdef";
    if (strlen(text) != 2 * length)
        return false;
    for (size_t i = 0; i < length; ++i) {
        const char *high = strchr(hex, text[2 * i]);
        const char *low = strchr(hex, text[2 * i + 1]);
        if (!high || !low)
            return false;
        bytes[i] = (unsigned char)((high - hex) * 16 + (low - hex));
    }
    return true;
}

typedef struct {
    const DeviceData *data;
    DeviceType type;
} Snapshot;

/*
 * Xuat bo kiem chung, trang thai, token, lich, thong ke va nhat ky vao tep
 * thiet bi.
 */
static bool write_device(FILE *file, const void *argument)
{
    const Snapshot *snapshot = argument;
    const DeviceData *data = snapshot->data;
    DeviceType type = snapshot->type;
    fprintf(file, "CREDENTIAL PBKDF2_SHA256_210000 ");
    hex_write(file, data->verifier.salt, sizeof(data->verifier.salt));
    fputc(' ', file);
    hex_write(file, data->verifier.hash, sizeof(data->verifier.hash));
    fprintf(file, "\nSTATE %u %" PRId64, (unsigned)power_on(data, type), data->accounted_at);
    if (type == FAN)
        fprintf(file, " %u", data->state.fan.speed);
    if (type == AC)
        fprintf(file, " %u %u", (unsigned)data->state.ac.mode, data->state.ac.temperature);
    fputc('\n', file);
    for (size_t i = 0; i < data->token_count; ++i) {
        const TokenRecord *token = &data->tokens[i];
        fprintf(file, "TOKEN %s %s %" PRId64 "\n", token->app, token->hash, token->expires);
    }
    for (size_t i = 0; i < data->timer_count; ++i) {
        const Timer *timer = &data->timers[i];
        fprintf(file, "TIMER %s %u %" PRIu32 " %" PRId64 " %u %s\n",
                timer->id, (unsigned)timer->on, timer->delay, timer->due,
                (unsigned)timer->status, timer->app);
    }
    for (size_t i = 0; i < data->day_count; ++i) {
        const Day *day = &data->days[i];
        fprintf(file, "DAILY_STATS %" PRId64 " %" PRIu64 " %" PRIu64 "\n",
                day->day, day->on_ms, day->watt_ms);
    }
    for (size_t i = 0; i < data->log_count; ++i) {
        const Log *log = &data->logs[i];
        char detail[TEXT_SIZE];
        encode_text(log->detail, detail);
        fprintf(file, "LOG %" PRId64 " %s %s %s\n", log->time, log->event, log->actor, detail);
    }
    return !ferror(file);
}

/* Luu ban chup du lieu thiet bi bang cach ghi tep tam roi thay tep dich. */
bool save_device_file(const char *path, const DeviceData *data, DeviceType type)
{
    Snapshot snapshot = {data, type};
    return save_file(path, write_device, &snapshot);
}

/* Kiem tra mot ban ghi trong tep thiet bi va nap cac truong vao bo nho. */
static bool read_record(DeviceData *data, DeviceType type, char **fields, int count,
                        bool *has_password, bool *has_state)
{
    if (count < 1)
        return false;
    const char *tag = fields[0];
    uint64_t a, b, c, d;
    if (!strcmp(tag, "CREDENTIAL")) {
        if (count != 4 || *has_password || strcmp(fields[1], "PBKDF2_SHA256_210000"))
            return false;
        *has_password = hex_read(fields[2], data->verifier.salt, sizeof(data->verifier.salt)) &&
                        hex_read(fields[3], data->verifier.hash, sizeof(data->verifier.hash));
        return *has_password;
    }
    if (!strcmp(tag, "STATE")) {
        if (*has_state || count != (type == LAMP ? 3 : type == FAN ? 4 : 5) ||
            !number(fields[1], &a) || a > 1 || !number(fields[2], &b) || b > INT64_MAX)
            return false;
        data->accounted_at = (int64_t)b;
        set_power(data, type, a == 1);
        if (type == FAN) {
            if (!number(fields[3], &c) || c < 1 || c > 3)
                return false;
            data->state.fan.speed = (unsigned)c;
        }
        if (type == AC) {
            if (!number(fields[3], &c) || c > DRY || !number(fields[4], &d) || d < 18 || d > 30)
                return false;
            data->state.ac.mode = (AcMode)c;
            data->state.ac.temperature = (unsigned)d;
        }
        *has_state = true;
        return true;
    }
    if (!strcmp(tag, "TOKEN")) {
        unsigned char hash[32];
        if (count != 4 || !valid_uuid(fields[1]) || !hex_read(fields[2], hash, sizeof(hash)) ||
            !number(fields[3], &a) || a > INT64_MAX)
            return false;
        void *records = data->tokens;
        TokenRecord *token = add_record(&records, &data->token_count, sizeof(*token));
        data->tokens = records;
        if (!token)
            return false;
        strcpy(token->app, fields[1]);
        strcpy(token->hash, fields[2]);
        token->expires = (int64_t)a;
        return true;
    }
    if (!strcmp(tag, "TIMER")) {
        if (count != 7 || !valid_uuid(fields[1]) || !number(fields[2], &a) || a > 1 ||
            !number(fields[3], &b) || b == 0 || b > UINT32_MAX ||
            !number(fields[4], &c) || c > INT64_MAX ||
            !number(fields[5], &d) || d > MISSED || !valid_uuid(fields[6]))
            return false;
        void *records = data->timers;
        Timer *timer = add_record(&records, &data->timer_count, sizeof(*timer));
        data->timers = records;
        if (!timer)
            return false;
        strcpy(timer->id, fields[1]);
        strcpy(timer->app, fields[6]);
        timer->on = a == 1;
        timer->delay = (uint32_t)b;
        timer->due = (int64_t)c;
        timer->status = (TimerStatus)d;
        return true;
    }
    if (!strcmp(tag, "DAILY_STATS")) {
        if (count != 4 || !number(fields[1], &a) || a > INT64_MAX ||
            !number(fields[2], &b) || !number(fields[3], &c))
            return false;
        void *records = data->days;
        Day *day = add_record(&records, &data->day_count, sizeof(*day));
        data->days = records;
        if (!day)
            return false;
        *day = (Day){(int64_t)a, b, c};
        return true;
    }
    if (!strcmp(tag, "LOG")) {
        char detail[NAME_SIZE];
        return count == 5 && number(fields[1], &a) && a <= INT64_MAX &&
               strlen(fields[2]) < sizeof(data->logs[0].event) &&
               (!strcmp(fields[3], "SYSTEM") || valid_uuid(fields[3])) &&
               decode_text(fields[4], detail, sizeof(detail)) &&
               record_log(data, (int64_t)a, fields[2], fields[3], detail);
    }
    return false;
}

/*
 * Nap hoac tao tep thiet bi, dong thoi danh dau lich da qua gio trong luc
 * dung chuong trinh.
 */
bool load_device_file(const char *path, DeviceData *data, const DeviceConfig *config,
                 const char *initial_password)
{
    int64_t start = now_ms();
    FILE *file = fopen(path, "r");
    if (!file) {
        if (errno != ENOENT || !password_create(initial_password, &data->verifier))
            return false;
        if (config->type == FAN)
            data->state.fan.speed = 1;
        if (config->type == AC)
            data->state.ac.temperature = 24;
        data->accounted_at = start;
        return save_device_file(path, data, config->type);
    }
    char *line = NULL;
    size_t size = 0;
    bool ok = true, has_password = false, has_state = false;
    while (ok && getline(&line, &size, file) >= 0) {
        char *fields[7];
        int count = words(line, fields, sizeof(fields) / sizeof(fields[0]));
        ok = read_record(data, config->type, fields, count, &has_password, &has_state);
    }
    free(line);
    ok = ok && !ferror(file) && has_password && has_state;
    fclose(file);
    if (!ok)
        return false;
    data->accounted_at = start;
    for (size_t i = 0; i < data->timer_count; ++i) {
        Timer *timer = &data->timers[i];
        if (timer->status == PENDING && timer->due < start) {
            timer->status = MISSED;
            if (!record_log(data, start, "TIMER_MISSED", "SYSTEM", timer->id))
                return false;
        }
    }
    return save_device_file(path, data, config->type);
}
