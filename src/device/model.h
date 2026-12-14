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

extern const DeviceConfig devices[];
extern const size_t device_count;
extern const char *const device_types[];
extern const char *const modes[];

typedef struct {
    char app[UUID_SIZE];
    char hash[TOKEN_SIZE];
    int64_t expires;
} TokenRecord;

typedef enum { PENDING, CANCELLED, MISSED } TimerStatus;
extern const char *const timer_status[];

typedef struct {
    char id[UUID_SIZE];
    char app[UUID_SIZE];
    bool on;
    uint32_t delay;
    int64_t due;
    TimerStatus status;
} Timer;

typedef struct {
    int64_t day;
    uint64_t on_ms;
    uint64_t watt_ms;
} Day;

typedef struct {
    int64_t time;
    char event[32];
    char actor[UUID_SIZE];
    char detail[NAME_SIZE];
} Log;

typedef struct {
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
    Day *days;
    size_t day_count;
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

bool load_device(const char *path, DeviceData *data, const DeviceConfig *config,
                 const char *initial_password);
bool save_device(const char *path, const DeviceData *data, DeviceType type);
bool database_stats(int64_t from, int64_t to, int64_t now, Day *result);
bool database_timer_exists(const char *timer_id, bool *exists);
bool load_device_file(const char *path, DeviceData *data, const DeviceConfig *config,
                      const char *initial_password);
bool save_device_file(const char *path, const DeviceData *data, DeviceType type);
bool clone_device(DeviceData *copy, const DeviceData *source);
void free_device(DeviceData *data);

#endif
