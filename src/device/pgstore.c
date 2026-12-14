#define _POSIX_C_SOURCE 200809L
#include "model.h"

#include <errno.h>
#include <inttypes.h>
#include <libpq-fe.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static PGconn *db;
static const DeviceConfig *device_config;

/* Đọc bản sao tệp cũ để việc nhập không làm thay đổi dữ liệu gốc. */
static bool import_legacy(const char *path, DeviceData *data,
                          const DeviceConfig *config, const char *password)
{
    char temporary[] = "/tmp/homesim-import-XXXXXX";
    int fd = mkstemp(temporary);
    if (fd < 0)
        return false;
    FILE *source = fopen(path, "rb");
    if (source) {
        FILE *copy = fdopen(fd, "wb");
        if (!copy) {
            fclose(source);
            close(fd);
            unlink(temporary);
            return false;
        }
        char buffer[4096];
        size_t size;
        bool ok = true;
        while ((size = fread(buffer, 1, sizeof(buffer), source)) != 0)
            if (fwrite(buffer, 1, size, copy) != size) {
                ok = false;
                break;
            }
        if (ferror(source)) ok = false;
        if (fclose(copy) != 0) ok = false;
        fclose(source);
        if (!ok) {
            unlink(temporary);
            return false;
        }
    } else {
        int error = errno;
        close(fd);
        unlink(temporary);
        if (error != ENOENT)
            return false;
    }
    bool ok = load_device_file(temporary, data, config, password);
    unlink(temporary);
    return ok;
}

/* Thực hiện câu SQL có tham số và kiểm tra kết quả. */
static PGresult *query(const char *sql, int count, const char *const *params)
{
    PGresult *result = PQexecParams(db, sql, count, NULL, params, NULL, NULL, 0);
    ExecStatusType status = result ? PQresultStatus(result) : PGRES_FATAL_ERROR;
    if (status != PGRES_COMMAND_OK && status != PGRES_TUPLES_OK) {
        fprintf(stderr, "PostgreSQL: %s", PQerrorMessage(db));
        PQclear(result);
        return NULL;
    }
    return result;
}

/* Thực hiện câu lệnh SQL và giải phóng kết quả. */
static bool command(const char *sql, int count, const char *const *params)
{
    PGresult *result = query(sql, count, params);
    if (!result)
        return false;
    PQclear(result);
    return true;
}

/* Chuyển byte sang hex để truyền an toàn qua tham số SQL. */
static void hex_encode(const unsigned char *bytes, size_t size, char *out)
{
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < size; ++i) {
        out[2 * i] = digits[bytes[i] >> 4];
        out[2 * i + 1] = digits[bytes[i] & 15];
    }
    out[2 * size] = '\0';
}

/* Giải mã hex của bộ kiểm chứng đã lưu trong PostgreSQL. */
static bool hex_decode(const char *text, unsigned char *out, size_t size)
{
    if (strlen(text) != size * 2)
        return false;
    for (size_t i = 0; i < size; ++i) {
        unsigned value;
        if (sscanf(text + i * 2, "%2x", &value) != 1)
            return false;
        out[i] = (unsigned char)value;
    }
    return true;
}

/* Lưu cấu hình và trạng thái ban đầu khi nhập thiết bị lần đầu. */
static bool insert_initial(const DeviceData *data, DeviceType type)
{
    char port[16], w1[16], w2[16], w3[16], speed[16], temp[16], accounted[32];
    char salt[33], hash[65];
    snprintf(port, sizeof(port), "%u", device_config->port);
    snprintf(w1, sizeof(w1), "%u", device_config->watts[0]);
    snprintf(w2, sizeof(w2), "%u", device_config->watts[1]);
    snprintf(w3, sizeof(w3), "%u", device_config->watts[2]);
    snprintf(speed, sizeof(speed), "%u", data->state.fan.speed);
    snprintf(temp, sizeof(temp), "%u", data->state.ac.temperature);
    snprintf(accounted, sizeof(accounted), "%" PRId64, data->accounted_at);
    hex_encode(data->verifier.salt, sizeof(data->verifier.salt), salt);
    hex_encode(data->verifier.hash, sizeof(data->verifier.hash), hash);
    const char *config[] = {device_config->id, device_types[type], device_config->name,
                            device_config->ip, port, w1, type == LAMP ? NULL : w2,
                            type == LAMP ? NULL : w3};
    if (!command("INSERT INTO devices VALUES ($1,$2,$3,$4::inet,$5::int,$6::int,$7::int,$8::int)", 8, config))
        return false;
    const char *state[] = {device_config->id, power_on(data, type) ? "true" : "false",
                           type == FAN ? speed : NULL, type == AC ? modes[data->state.ac.mode] : NULL,
                           type == AC ? temp : NULL, accounted};
    if (!command("INSERT INTO device_state VALUES ($1,$2::boolean,$3::smallint,$4,$5::smallint,$6::bigint)", 6, state))
        return false;
    const char *credential[] = {device_config->id, salt, hash};
    return command("INSERT INTO credentials VALUES ($1,'PBKDF2_HMAC_SHA256',210000,decode($2,'hex'),decode($3,'hex'))", 3, credential);
}

/* Ghi token, lịch và nhật ký của thiết bị trong transaction hiện tại. */
static bool save_records(const DeviceData *data, bool initial)
{
    const char *id[] = {device_config->id};
    if (!command("DELETE FROM tokens WHERE device_id=$1", 1, id) ||
        !command("DELETE FROM timers WHERE device_id=$1", 1, id))
        return false;
    for (size_t i = 0; i < data->token_count; ++i) {
        char expiry[32];
        snprintf(expiry, sizeof(expiry), "%" PRId64, data->tokens[i].expires);
        const char *v[] = {device_config->id, data->tokens[i].app, data->tokens[i].hash, expiry};
        if (!command("INSERT INTO tokens VALUES ($1,$2::uuid,decode($3,'hex'),$4::bigint)", 4, v))
            return false;
    }
    for (size_t i = 0; i < data->timer_count; ++i) {
        const Timer *t = &data->timers[i];
        if (t->status != PENDING)
            continue;
        char delay[32], due[32];
        snprintf(delay, sizeof(delay), "%" PRIu32, t->delay);
        snprintf(due, sizeof(due), "%" PRId64, t->due);
        const char *v[] = {device_config->id,t->id,t->app,t->on ? "true" : "false",delay,due};
        if (!command("INSERT INTO timers VALUES ($1,$2::uuid,$3::uuid,$4::boolean,$5::bigint,$6::bigint,'PENDING')", 6, v))
            return false;
    }
    for (size_t i = 0; i < data->log_count; ++i) {
        const Log *log = &data->logs[i];
        char time[32];
        snprintf(time, sizeof(time), "%" PRId64, log->time);
        bool timer_event = !strncmp(log->event, "TIMER_", 6);
        const char *v[] = {device_config->id,time,log->event,
                           !strcmp(log->actor,"SYSTEM") ? NULL : log->actor,
                           timer_event ? log->detail : NULL,log->detail};
        if (!command("INSERT INTO logs SELECT $1,COALESCE(MAX(log_id),0)+1,$2::bigint,$3,$4::uuid,$5::uuid,$6 FROM logs WHERE device_id=$1", 6, v))
            return false;
    }
    if (initial) {
        for (size_t i = 0; i < data->day_count; ++i) {
            char day[32], on[32], energy[32];
            snprintf(day, sizeof(day), "%" PRId64, data->days[i].day);
            snprintf(on, sizeof(on), "%" PRIu64, data->days[i].on_ms);
            snprintf(energy, sizeof(energy), "%" PRIu64, data->days[i].watt_ms);
            const char *v[] = {device_config->id,day,on,energy};
            if (!command("INSERT INTO daily_stats VALUES ($1, (to_timestamp($2::bigint/1000.0) AT TIME ZONE 'UTC' + interval '7 hours')::date, $3::bigint,$4::bigint)", 4, v))
                return false;
        }
    }
    return true;
}

/* Lưu trạng thái hiện tại và các bản ghi liên quan cùng một transaction. */
bool save_device(const char *path, const DeviceData *data, DeviceType type)
{
    (void)path;
    char speed[16], temp[16], accounted[32], salt[33], hash[65];
    snprintf(speed, sizeof(speed), "%u", data->state.fan.speed);
    snprintf(temp, sizeof(temp), "%u", data->state.ac.temperature);
    snprintf(accounted, sizeof(accounted), "%" PRId64, data->accounted_at);
    hex_encode(data->verifier.salt, sizeof(data->verifier.salt), salt);
    hex_encode(data->verifier.hash, sizeof(data->verifier.hash), hash);
    const char *state[] = {device_config->id,power_on(data,type) ? "true" : "false",
                           type == FAN ? speed : NULL,type == AC ? modes[data->state.ac.mode] : NULL,
                           type == AC ? temp : NULL,accounted};
    const char *credential[] = {device_config->id,salt,hash};
    if (!command("BEGIN",0,NULL))
        return false;
    bool ok = command("UPDATE device_state SET power_on=$2::boolean,speed=$3::smallint,ac_mode=$4,temperature_c=$5::smallint,accounted_at_ms=$6::bigint WHERE device_id=$1 AND (power_on,speed,ac_mode,temperature_c,accounted_at_ms) IS DISTINCT FROM ($2::boolean,$3::smallint,$4,$5::smallint,$6::bigint)",6,state) &&
              command("UPDATE credentials SET salt=decode($2,'hex'),password_hash=decode($3,'hex') WHERE device_id=$1",3,credential) &&
              save_records(data,false);
    if (ok && command("COMMIT",0,NULL))
        return true;
    command("ROLLBACK",0,NULL);
    return false;
}

/* Đọc trạng thái, mật khẩu và các bản ghi của thiết bị từ PostgreSQL. */
static bool load_records(DeviceData *data, DeviceType type)
{
    const char *id[] = {device_config->id};
    PGresult *r = query("SELECT s.power_on,s.speed,s.ac_mode,s.temperature_c,s.accounted_at_ms,encode(c.salt,'hex'),encode(c.password_hash,'hex') FROM device_state s JOIN credentials c USING(device_id) WHERE s.device_id=$1 AND c.algorithm='PBKDF2_HMAC_SHA256' AND c.iterations=210000", 1, id);
    if (!r)
        return false;
    if (PQntuples(r) != 1 || !hex_decode(PQgetvalue(r,0,5),data->verifier.salt,sizeof(data->verifier.salt)) ||
        !hex_decode(PQgetvalue(r,0,6),data->verifier.hash,sizeof(data->verifier.hash))) {
        PQclear(r);
        return false;
    }
    set_power(data,type,!strcmp(PQgetvalue(r,0,0),"t"));
    if (type == FAN)
        data->state.fan.speed = (unsigned)strtoul(PQgetvalue(r,0,1),NULL,10);
    if (type == AC) {
        const char *mode = PQgetvalue(r,0,2);
        data->state.ac.mode = !strcmp(mode,"HEAT") ? HEAT : !strcmp(mode,"DRY") ? DRY : COOL;
        data->state.ac.temperature = (unsigned)strtoul(PQgetvalue(r,0,3),NULL,10);
    }
    data->accounted_at = strtoll(PQgetvalue(r,0,4),NULL,10);
    PQclear(r);

    r = query("SELECT app_id::text,encode(token_hash,'hex'),expires_at_ms FROM tokens WHERE device_id=$1",1,id);
    if (!r) return false;
    for (int i = 0; i < PQntuples(r); ++i) {
        void *records = data->tokens;
        TokenRecord *t = add_record(&records,&data->token_count,sizeof(*t));
        data->tokens = records;
        if (!t) { PQclear(r); return false; }
        snprintf(t->app,sizeof(t->app),"%s",PQgetvalue(r,i,0));
        snprintf(t->hash,sizeof(t->hash),"%s",PQgetvalue(r,i,1));
        t->expires = strtoll(PQgetvalue(r,i,2),NULL,10);
    }
    PQclear(r);

    r = query("SELECT timer_id::text,creator_app_id::text,action_on,delay_s,execute_at_ms,status FROM timers WHERE device_id=$1 ORDER BY execute_at_ms",1,id);
    if (!r) return false;
    for (int i = 0; i < PQntuples(r); ++i) {
        void *records = data->timers;
        Timer *t = add_record(&records,&data->timer_count,sizeof(*t));
        data->timers = records;
        if (!t) { PQclear(r); return false; }
        snprintf(t->id,sizeof(t->id),"%s",PQgetvalue(r,i,0));
        snprintf(t->app,sizeof(t->app),"%s",PQgetvalue(r,i,1));
        t->on = !strcmp(PQgetvalue(r,i,2),"t");
        t->delay = (uint32_t)strtoul(PQgetvalue(r,i,3),NULL,10);
        t->due = strtoll(PQgetvalue(r,i,4),NULL,10);
        t->status = PENDING;
    }
    PQclear(r);

    return true;
}

/* Kết nối database, nhập tệp cũ một lần hoặc đọc dữ liệu đã có. */
bool load_device(const char *path, DeviceData *data, const DeviceConfig *config,
                 const char *initial_password)
{
    const char *url = getenv("HOMESIM_DATABASE_URL");
    if (!url || !*url) {
        fprintf(stderr,"Can dat HOMESIM_DATABASE_URL de ket noi PostgreSQL.\n");
        return false;
    }
    db = PQconnectdb(url);
    if (!db || PQstatus(db) != CONNECTION_OK) {
        fprintf(stderr,"Khong ket noi duoc PostgreSQL: %s",db ? PQerrorMessage(db) : "thieu bo nho\n");
        return false;
    }
    device_config = config;
    const char *id[] = {config->id};
    PGresult *lock = query("SELECT pg_try_advisory_lock(hashtextextended($1,0))",1,id);
    if (!lock)
        return false;
    bool locked = PQntuples(lock) == 1 && !strcmp(PQgetvalue(lock,0,0),"t");
    PQclear(lock);
    if (!locked) {
        fprintf(stderr,"Thiet bi da duoc mot tien trinh khac su dung.\n");
        return false;
    }
    PGresult *r = query("SELECT device_type FROM devices WHERE device_id=$1",1,id);
    if (!r) return false;
    bool exists = PQntuples(r) != 0;
    bool matching_type = !exists || !strcmp(PQgetvalue(r,0,0), device_types[config->type]);
    PQclear(r);
    if (!matching_type) {
        fprintf(stderr,"Loai thiet bi trong database khong khop cau hinh.\n");
        return false;
    }
    if (!exists) {
        if (!import_legacy(path,data,config,initial_password) || !command("BEGIN",0,NULL))
            return false;
        bool ok = insert_initial(data,config->type) && save_records(data,true);
        if (ok && command("COMMIT",0,NULL)) {
            free(data->logs); data->logs = NULL; data->log_count = 0;
            free(data->days); data->days = NULL; data->day_count = 0;
            return true;
        }
        command("ROLLBACK",0,NULL);
        return false;
    }
    if (!load_records(data,config->type))
        return false;
    int64_t now = now_ms();
    for (size_t i = 0; i < data->timer_count;) {
        Timer *timer = &data->timers[i];
        if (timer->due < now) {
            if (!record_log(data,now,"TIMER_MISSED","SYSTEM",timer->id))
                return false;
            --data->timer_count;
            memmove(data->timers+i,data->timers+i+1,(data->timer_count-i)*sizeof(*data->timers));
        } else {
            ++i;
        }
    }
    data->accounted_at = now;
    /* Không tính điện trong thời gian tiến trình thiết bị đã dừng. */
    if (!command("SELECT set_config('homesim.skip_accounting','on',false)",0,NULL))
        return false;
    bool ok = save_device(path,data,config->type);
    if (!command("SELECT set_config('homesim.skip_accounting','off',false)",0,NULL))
        return false;
    if (ok) {
        char port[16], w1[16], w2[16], w3[16];
        snprintf(port, sizeof(port), "%u", config->port);
        snprintf(w1, sizeof(w1), "%u", config->watts[0]);
        snprintf(w2, sizeof(w2), "%u", config->watts[1]);
        snprintf(w3, sizeof(w3), "%u", config->watts[2]);
        const char *v[] = {config->id, config->name, config->ip, port, w1,
                           config->type == LAMP ? NULL : w2,
                           config->type == LAMP ? NULL : w3};
        ok = command("UPDATE devices SET product_name=$2,bind_ip=$3::inet,tcp_port=$4::int,watts_1=$5::int,watts_2=$6::int,watts_3=$7::int WHERE device_id=$1",7,v);
    }
    if (ok) {
        free(data->logs); data->logs = NULL; data->log_count = 0;
        free(data->days); data->days = NULL; data->day_count = 0;
    }
    return ok;
}

/* Tính tổng trong kỳ và phần hoạt động chưa được trigger hạch toán. */
bool database_stats(int64_t from, int64_t to, int64_t now, Day *result)
{
    char start[32], end[32], current[32];
    snprintf(start,sizeof(start),"%" PRId64,from);
    snprintf(end,sizeof(end),"%" PRId64,to);
    snprintf(current,sizeof(current),"%" PRId64,now);
    const char *v[] = {device_config->id,start,end,current};
    PGresult *r = query(
        "WITH totals AS (SELECT COALESCE(SUM(on_time_ms),0) AS duration, "
        "COALESCE(SUM(energy_w_ms),0) AS energy FROM daily_stats "
        "WHERE device_id=$1 AND local_day >= (to_timestamp($2::bigint/1000.0) AT TIME ZONE 'UTC' + interval '7 hours')::date "
        "AND local_day < (to_timestamp($3::bigint/1000.0) AT TIME ZONE 'UTC' + interval '7 hours')::date), "
        "pending AS (SELECT CASE WHEN s.power_on THEN greatest(0,least($3::bigint,$4::bigint)-greatest($2::bigint,s.accounted_at_ms)) ELSE 0 END AS ms, "
        "CASE d.device_type WHEN 'LAMP' THEN d.watts_1 WHEN 'FAN' THEN CASE s.speed WHEN 1 THEN d.watts_1 WHEN 2 THEN d.watts_2 ELSE d.watts_3 END "
        "ELSE CASE s.ac_mode WHEN 'COOL' THEN d.watts_1 WHEN 'HEAT' THEN d.watts_2 ELSE d.watts_3 END END AS watts "
        "FROM device_state s JOIN devices d USING(device_id) WHERE s.device_id=$1) "
        "SELECT totals.duration+pending.ms, totals.energy+pending.ms*pending.watts FROM totals CROSS JOIN pending",4,v);
    if (!r)
        return false;
    if (PQntuples(r) != 1) {
        PQclear(r);
        return false;
    }
    result->on_ms = strtoull(PQgetvalue(r,0,0),NULL,10);
    result->watt_ms = strtoull(PQgetvalue(r,0,1),NULL,10);
    result->day = 0;
    PQclear(r);
    return true;
}

/* Kiểm tra ID lịch trong cả lịch đang có và nhật ký lịch đã lưu. */
bool database_timer_exists(const char *timer_id, bool *exists)
{
    const char *values[] = {device_config->id, timer_id};
    PGresult *result = query("SELECT EXISTS (SELECT 1 FROM timers WHERE device_id=$1 AND timer_id=$2::uuid UNION ALL SELECT 1 FROM logs WHERE device_id=$1 AND timer_id=$2::uuid)", 2, values);
    if (!result)
        return false;
    *exists = !strcmp(PQgetvalue(result, 0, 0), "t");
    PQclear(result);
    return true;
}
