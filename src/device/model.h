#ifndef HOME_SIM_MODEL_H
#define HOME_SIM_MODEL_H

#include "common.h"
#include "credentials.h"

typedef enum { LAMP, FAN, AC } DeviceType;
typedef enum { COOL, HEAT, DRY } AcMode;

typedef struct { bool on; } LampState;
typedef struct { bool on; unsigned speed; } FanState;
typedef struct { bool on; AcMode mode; unsigned temperature; } AcState;

typedef struct {
    const char *id;
    DeviceType type;
    const char *name;
    const char *ip;
    unsigned watts[3];
    unsigned port;
} DeviceConfig;

extern const DeviceConfig devices[];                             //extern khai báo chứ chưa định nghĩa (có thể dùng làm biến toàn cục ở nhiều file c khác nhau mà không lỗi), và const chỉ được khởi tạo 1 lần duy nhất và giữ nguyên khong thay đổi
extern const size_t device_count;
extern const char *const device_types[];
extern const char *const modes[];

typedef struct {
    char app[UUID_SIZE];                            // app id
    char hash[TOKEN_SIZE];                          // token hash
    int64_t expires;                                // thời điểm hết hạn
} TokenRecord;

typedef enum { PENDING, CANCELLED, MISSED } TimerStatus;
extern const char *const timer_status[];                                //Khi tạo response, server dùng giá trị enum làm chỉ số mảng. Chẳng hạn timer_status[PENDING] là chuỗi "PENDING"

typedef struct {
    char id[UUID_SIZE];
    char app[UUID_SIZE];
    bool on;                                                            // cho biết đến hẹn giờ là thiết bị cần bật hay tắt
    uint32_t delay;                                                     // thời gian user muốn đặt hẹn giờ ví dụ bật mấy tiếng
    int64_t due;                                                        // thời điểm cần kích hoạt = thời điểm hiện tại (ms)+ delay * 1000
    TimerStatus status;
} Timer;

typedef struct {
    int64_t day;
    uint64_t on_ms;
    uint64_t watt_ms;
} Day;                                                                  // status của 1 ngày

typedef struct {
    int64_t time;
    char event[32];
    char actor[UUID_SIZE];
    char detail[NAME_SIZE];
} Log;

typedef struct {                                                        // cấu trúc dữ liệu mà 1 server thiết bị đang quản lí trong ram
    union {
        LampState lamp;
        FanState fan;
        AcState ac;
    } state;
    int64_t accounted_at;
    PasswordVerifier verifier;
    TokenRecord *tokens;
    size_t token_count;
    Timer *timers;
    size_t timer_count;
    Log *logs;
    size_t log_count;
} DeviceData;

const char *power_name(bool on);
bool power_on(const DeviceData *data, DeviceType type);
void set_power(DeviceData *data, DeviceType type, bool on);
unsigned power_w(const DeviceData *data, const DeviceConfig *config);
bool account(DeviceData *data, const DeviceConfig *config, int64_t until);
bool stats_range(const char *kind, const char *date, int64_t *from, int64_t *to);
bool record_log(DeviceData *data, int64_t time, const char *event,
                const char *actor, const char *detail);

bool load_device(DeviceData *data, const DeviceConfig *config, const char *initial_password);
bool save_device(const DeviceData *data, DeviceType type);
bool database_stats(int64_t from, int64_t to, int64_t now, Day *result);
bool database_timer_exists(const char *timer_id, bool *exists);
bool clone_device(DeviceData *copy, const DeviceData *source);
void free_device(DeviceData *data);

#endif
