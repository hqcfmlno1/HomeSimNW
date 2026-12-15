#define _POSIX_C_SOURCE 200809L
#include "model.h"

#include <string.h>
#include <time.h>

const DeviceConfig devices[] = {
    {"lamp-01", LAMP, "HomeSim Lamp", "127.0.0.10", {10, 0, 0}, DEVICE_PORT},
    {"lamp-02", LAMP, "HomeSim Lamp", "127.0.0.11", {10, 0, 0}, DEVICE_PORT},
    {"lamp-03", LAMP, "HomeSim Lamp", "127.0.0.12", {10, 0, 0}, DEVICE_PORT},
    {"fan-01", FAN,   "HomeSim Fan",  "127.0.0.13", {20, 40, 60}, DEVICE_PORT},
    {"fan-02", FAN,   "HomeSim Fan",  "127.0.0.14", {20, 40, 60}, DEVICE_PORT},
    {"fan-03", FAN,   "HomeSim Fan",  "127.0.0.15", {20, 40, 60}, DEVICE_PORT},
    {"ac-01", AC,     "HomeSim AC",   "127.0.0.16", {1200, 1500, 600}, DEVICE_PORT},            // device port là hằng số được khai báo ở đâu
};
const size_t device_count = sizeof(devices) / sizeof(devices[0]);
const char *const device_types[] = {"LAMP", "FAN", "AIR_CONDITIONER"};
const char *const modes[] = {"COOL", "HEAT", "DRY"};
const char *const timer_status[] = {"PENDING", "CANCELLED", "MISSED"};

#define DAY_MS INT64_C(86400000)
#define UTC_OFFSET INT64_C(25200000)

/* Doi gia tri bat tat sang tu khoa ON hoac OFF cua giao thuc. */
const char *power_name(bool on)
{
    return on ? "ON" : "OFF";
}

/* Doc trang thai bat tat tu kieu du lieu rieng cua thiet bi. */
bool power_on(const DeviceData *data, DeviceType type)
{
    switch (type) {
    case LAMP: return data->state.lamp.on;
    case FAN: return data->state.fan.on;
    case AC: return data->state.ac.on;
    }
    return false;
}

/* Cap nhat trang thai bat tat tren dung kieu du lieu cua thiet bi. */
void set_power(DeviceData *data, DeviceType type, bool on)
{
    switch (type) {
    case LAMP: data->state.lamp.on = on; break;
    case FAN: data->state.fan.on = on; break;
    case AC: data->state.ac.on = on; break;
    }
}

/* Tinh cong suat hien tai theo loai, trang thai bat tat va muc cai dat. */
unsigned power_w(const DeviceData *data, const DeviceConfig *config)
{
    if (!power_on(data, config->type))
        return 0;
    switch (config->type) {
    case LAMP: return config->watts[0];
    case FAN: return config->watts[data->state.fan.speed - 1];
    case AC: return config->watts[data->state.ac.mode];
    }
    return 0;
}

/* Đánh dấu mốc thay đổi để trigger hạch toán trạng thái trước đó. */
bool account(DeviceData *data, const DeviceConfig *config, int64_t until)
{
    (void)config;
    if (until > data->accounted_at)
        data->accounted_at = until;
    return true;
}

/*
 * Doi ngay duong lich sang moc 00:00 theo UTC+07, bieu dien bang Unix mili
 * giay.
 */
static int64_t date_ms(int year, int month, int day)
{
    /* Gregorian day number relative to 1970-01-01. */
    year -= month <= 2;
    int era = year / 400;
    int y = year % 400;
    int m = month + (month > 2 ? -3 : 9);
    int d = (153 * m + 2) / 5 + day - 1;
    int64_t days = era * INT64_C(146097) + y * 365 + y / 4 - y / 100 + d - 719468;
    return days * DAY_MS - UTC_OFFSET;
}

/*
 * Doc dung so ky tu chi dinh thanh so, tra -1 neu co ky tu khong phai chu so.
 */
static int digits(const char *text, size_t length)
{
    int result = 0;
    for (size_t i = 0; i < length; ++i) {
        if (text[i] < '0' || text[i] > '9')
            return -1;
        result = 10 * result + text[i] - '0';
    }
    return result;
}

/* Kiem tra ky thong ke va tim moc dau, cuoi cua ngay, thang hoac nam. */
bool stats_range(const char *kind, const char *date, int64_t *from, int64_t *to)
{
    bool by_day = strcmp(kind, "DAY") == 0;
    bool by_month = strcmp(kind, "MONTH") == 0;
    if (!by_day && !by_month && strcmp(kind, "YEAR") != 0)
        return false;
    if (strlen(date) != (by_day ? 10U : by_month ? 7U : 4U))
        return false;
    int year = digits(date, 4);
    int month = by_day || by_month ? digits(date + 5, 2) : 1;
    int day = by_day ? digits(date + 8, 2) : 1;
    if (year < 1970 || year > 9999 || month < 1 || month > 12 || day < 1 ||
        ((by_day || by_month) && date[4] != '-') || (by_day && date[7] != '-'))
        return false;
    static const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    if (day > days[month - 1] + (month == 2 && leap))
        return false;
    *from = date_ms(year, month, day);
    if (by_day)
        *to = *from + DAY_MS;
    else if (by_month && month < 12)
        *to = date_ms(year, month + 1, 1);
    else
        *to = date_ms(year + 1, 1, 1);
    return true;
}

/*
 * Them mot su kien vao nhat ky thiet bi, kem thoi diem, tac nhan va chi tiet.
 */
bool record_log(DeviceData *data, int64_t time, const char *event,
                const char *actor, const char *detail)
{
    void *records = data->logs;
    Log *log = add_record(&records, &data->log_count, sizeof(*log));
    data->logs = records;
    if (!log)
        return false;
    log->time = time;
    snprintf(log->event, sizeof(log->event), "%s", event);
    snprintf(log->actor, sizeof(log->actor), "%s", actor);
    snprintf(log->detail, sizeof(log->detail), "%s", detail);
    return true;
}
