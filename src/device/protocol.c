#include "server.h"

#include <inttypes.h>
#include <openssl/crypto.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define UNKNOWN_COMMAND "400 UNKNOWN_COMMAND"
#define INVALID_SYNTAX "400 INVALID_SYNTAX"
#define INVALID_VALUE "422 INVALID_VALUE"
#define UNAUTHORIZED "401 UNAUTHORIZED"
#define STORAGE_FAILED "500 STORAGE_FAILED"

/*
 * Ghi nhom STATE vao phan hoi, gom trang thai, gia tri da dat va cong suat
 * hien tai.
 */
static void show_state(const Server *server, Buffer *reply)
{
    const DeviceData *data = &server->data;
    DeviceType type = server->config.type;
    char speed[8] = "NA", temperature[8] = "NA";
    if (type == FAN)
        snprintf(speed, sizeof(speed), "%u", data->state.fan.speed);
    if (type == AC)
        snprintf(temperature, sizeof(temperature), "%u", data->state.ac.temperature);
    append(reply, "STATE %s %s %s %s %u", power_name(power_on(data, type)), speed,
           type == AC ? modes[data->state.ac.mode] : "NA", temperature,
           power_w(data, &server->config));
}

/*
 * Ghi thông tin nhận diện, chức năng hỗ trợ và trạng thái hiện tại.
 */
static void show_info(const Server *server, Buffer *reply)
{
    const DeviceConfig *config = &server->config;
    unsigned maximum = config->watts[0];
    for (size_t i = 1; i < 3; ++i)
        if (config->watts[i] > maximum)
            maximum = config->watts[i];
    char name[TEXT_SIZE];
    encode_text(config->name, name);
    append(reply, "INFO %s %s %s\nCAP POWER %u", config->id, device_types[config->type],
           name, maximum);
    if (config->type == FAN)
        append(reply, "\nCAP SPEED 1 %u 2 %u 3 %u", config->watts[0],
               config->watts[1], config->watts[2]);
    if (config->type == AC)
        append(reply, "\nCAP MODE COOL %u HEAT %u DRY %u\nCAP TEMP 18 30",
               config->watts[0], config->watts[1], config->watts[2]);
    append(reply, "\n");
    show_state(server, reply);
}

/* Tim ban ghi token hien hanh cua app ID trong du lieu thiet bi. */
static TokenRecord *find_token(const DeviceData *data, const char *app)
{
    for (size_t i = 0; i < data->token_count; ++i)
        if (!strcasecmp(data->tokens[i].app, app))
            return &data->tokens[i];
    return NULL;
}

/*
 * Đối chiếu token và xóa bản ghi hết hạn khi nhận yêu cầu.
 */
static const char *token_error(Server *server, const char *app,
                               const char *hash, int64_t now)
{
    const TokenRecord *record = find_token(&server->data, app);
    if (!record || CRYPTO_memcmp(record->hash, hash, TOKEN_SIZE - 1))
        return UNAUTHORIZED;
    if (now < record->expires)
        return NULL;
    DeviceData next;
    if (!clone_device(&next, &server->data))
        return STORAGE_FAILED;
    size_t index = (size_t)(record - server->data.tokens);
    --next.token_count;
    memmove(next.tokens + index, next.tokens + index + 1,
            (next.token_count - index) * sizeof(*next.tokens));
    if (!commit_device(server, &next))
        return STORAGE_FAILED;
    return UNAUTHORIZED;
}

/* Cap token moi cho app, luu gia tri bam va chuyen phien sang da xac thuc. */
static void issue_token(Server *server, Session *session, const char *app, Buffer *reply)
{
    DeviceData next;
    char token[TOKEN_SIZE] = {0}, hash[TOKEN_SIZE];
    if (!token_create(token) || !token_hash(token, hash) ||
        !clone_device(&next, &server->data)) {
        append(reply, STORAGE_FAILED);
        goto done;
    }
    TokenRecord *record = find_token(&next, app);
    if (!record) {
        void *records = next.tokens;
        record = add_record(&records, &next.token_count, sizeof(*record));
        next.tokens = records;
    }
    if (!record) {
        free_device(&next);
        append(reply, STORAGE_FAILED);
        goto done;
    }
    int64_t now = now_ms();
    int64_t expires = now + INT64_C(86400000);
    strcpy(record->app, app);
    strcpy(record->hash, hash);
    record->expires = expires;
    if (!commit_device(server, &next)) {
        append(reply, STORAGE_FAILED);
        goto done;
    }
    strcpy(session->app, app);
    strcpy(session->hash, hash);
    session->stage = AUTHENTICATED;
    append(reply, "200 TOKEN %s %" PRId64 "\n", token, expires);
    show_info(server, reply);
done:
    OPENSSL_cleanse(token, sizeof(token));
}

/*
 * Lưu bộ kiểm chứng mật khẩu mới, thu hồi token và đặt lại phiên xác thực.
 */
static void change_password(Server *server, Session *session, const char *password,
                            Buffer *reply, int64_t now)
{
    if (password_check(password, &server->data.verifier)) {
        append(reply, INVALID_VALUE);
        return;
    }
    DeviceData next;
    if (!clone_device(&next, &server->data)) {
        append(reply, STORAGE_FAILED);
        return;
    }
    if (!password_create(password, &next.verifier) ||
        !record_log(&next, now, "PASSWORD_CHANGED", session->app, "")) {
        free_device(&next);
        append(reply, STORAGE_FAILED);
        return;
    }
    free(next.tokens);
    next.tokens = NULL;
    next.token_count = 0;
    if (!commit_device(server, &next)) {
        append(reply, STORAGE_FAILED);
        return;
    }
    append(reply, "200 PASSWORD_CHANGED");
    *session = (Session){0};
}

/*
 * Kiểm tra yêu cầu điều khiển, tính thống kê theo trạng thái cũ và lưu thay đổi.
 */
static void change_setting(Server *server, const Session *session, Buffer *reply,
                           const char *setting, const char *value, int64_t now)
{
    DeviceType type = server->config.type;
    const DeviceData *current = &server->data;
    uint64_t amount = 0;
    bool on = !strcmp(value, "ON");
    AcMode mode = COOL;
    bool same;
    if (!strcmp(setting, "POWER")) {
        if (!on && strcmp(value, "OFF")) {
            append(reply, INVALID_VALUE);
            return;
        }
        same = power_on(current, type) == on;
    } else if (!strcmp(setting, "SPEED") || !strcmp(setting, "TEMP")) {
        bool speed = !strcmp(setting, "SPEED");
        if (!number(value, &amount) ||
            amount < (speed ? 1U : 18U) || amount > (speed ? 3U : 30U)) {
            append(reply, INVALID_VALUE);
            return;
        }
        same = amount == (speed ? current->state.fan.speed : current->state.ac.temperature);
    } else {
        if (!strcmp(value, "HEAT"))
            mode = HEAT;
        else if (!strcmp(value, "DRY"))
            mode = DRY;
        else if (strcmp(value, "COOL")) {
            append(reply, INVALID_VALUE);
            return;
        }
        same = current->state.ac.mode == mode;
    }
    if (strcmp(setting, "POWER") && !power_on(current, type)) {
        append(reply, "409 DEVICE_OFF");
        return;
    }
    char canonical[32];
    if (amount) {
        snprintf(canonical, sizeof(canonical), "%" PRIu64, amount);
        value = canonical;
    }
    if (!same) {
        DeviceData next;
        if (!clone_device(&next, current)) {
            append(reply, STORAGE_FAILED);
            return;
        }
        char detail[80];
        snprintf(detail, sizeof(detail), "%s %s", setting, value);
        if (!account(&next, &server->config, now) ||
            !record_log(&next, now, "STATE_CHANGED", session->app, detail)) {
            free_device(&next);
            append(reply, STORAGE_FAILED);
            return;
        }
        if (!strcmp(setting, "POWER"))
            set_power(&next, type, on);
        else if (!strcmp(setting, "SPEED"))
            next.state.fan.speed = (unsigned)amount;
        else if (!strcmp(setting, "TEMP"))
            next.state.ac.temperature = (unsigned)amount;
        else
            next.state.ac.mode = mode;
        if (!commit_device(server, &next)) {
            append(reply, STORAGE_FAILED);
            return;
        }
    }
    append(reply, "200 %s %s", setting, value);
}

/* Ghi mot ban ghi TIMER theo thu tu cac truong trong giao thuc. */
static void show_timer(Buffer *reply, const Timer *timer)
{
    append(reply, "TIMER %s %s %" PRId64 " %s %s", timer->id, power_name(timer->on),
           timer->due, timer_status[timer->status], timer->app);
}

/* Tao phan hoi chua so luong va danh sach lich dang cho. */
static void list_timers(Buffer *reply, const DeviceData *data)
{
    size_t count = 0;
    for (size_t i = 0; i < data->timer_count; ++i)
        if (data->timers[i].status == PENDING)
            ++count;
    append(reply, "200 COUNT %zu", count);
    for (size_t i = 0; i < data->timer_count; ++i) {
        if (data->timers[i].status == PENDING) {
            append(reply, "\n");
            show_timer(reply, &data->timers[i]);
        }
    }
}

/* Tạo hoặc hủy lịch hẹn và ghi nhật ký cùng với thay đổi. */
static void timer_request(Server *server, const Session *session, Buffer *reply,
                          const char *id, const char *action, const char *delay, int64_t now)
{
    const DeviceData *data = &server->data;
    size_t index = data->timer_count;
    size_t pending = 0;
    bool on = action && !strcmp(action, "ON");
    uint64_t seconds = 0;
    if ((id && !valid_uuid(id)) || (action && !number(delay, &seconds))) {
        append(reply, INVALID_VALUE);
        return;
    }
    if (action && ((!on && strcmp(action, "OFF")) || seconds < 1 || seconds > UINT32_MAX)) {
        append(reply, INVALID_VALUE);
        return;
    }
    for (size_t i = 0; i < data->timer_count; ++i) {
        if (id && !strcasecmp(data->timers[i].id, id))
            index = i;
        if (data->timers[i].status == PENDING)
            ++pending;
    }
    if (!action && (index == data->timer_count || data->timers[index].status != PENDING)) {
        append(reply, "404 TIMER_NOT_FOUND");
        return;
    }
    if (action && pending >= 32) {
        append(reply, "409 TIMER_LIMIT");
        return;
    }
    DeviceData next;
    if (!clone_device(&next, data)) {
        append(reply, STORAGE_FAILED);
        return;
    }
    Timer result;
    if (action) {
        void *records = next.timers;
        Timer *timer = add_record(&records, &next.timer_count, sizeof(*timer));
        next.timers = records;
        if (!timer) {
            free_device(&next);
            append(reply, STORAGE_FAILED);
            return;
        }
        bool duplicate;
        do {
            if (!uuid_create(timer->id)) {
                free_device(&next);
                append(reply, STORAGE_FAILED);
                return;
            }
            duplicate = false;
            for (size_t i = 0; i + 1 < next.timer_count; ++i)
                if (!strcmp(next.timers[i].id, timer->id))
                    duplicate = true;
            for (size_t i = 0; i < next.log_count; ++i)
                if (!strcmp(next.logs[i].detail, timer->id))
                    duplicate = true;
            bool stored;
            if (!database_timer_exists(timer->id, &stored)) {
                free_device(&next);
                append(reply, STORAGE_FAILED);
                return;
            }
            duplicate = duplicate || stored;
        } while (duplicate);
        strcpy(timer->app, session->app);
        timer->on = on;
        timer->delay = (uint32_t)seconds;
        timer->due = now + (int64_t)seconds * 1000;
        timer->status = PENDING;
        result = *timer;
    } else {
        result = next.timers[index];
        result.status = CANCELLED;
        --next.timer_count;
        memmove(next.timers + index, next.timers + index + 1,
                (next.timer_count - index) * sizeof(*next.timers));
    }
    if (!record_log(&next, now, action ? "TIMER_ADDED" : "TIMER_CANCELLED", session->app, result.id)) {
        free_device(&next);
        append(reply, STORAGE_FAILED);
        return;
    }
    if (!commit_device(server, &next)) {
        append(reply, STORAGE_FAILED);
        return;
    }
    append(reply, "200 ");
    show_timer(reply, &result);
}

typedef enum {
    DISCOVER, CONNECT_PASS, CONNECT_TOKEN, INFO, STATS, TIMERS,
    POWER, SPEED, MODE, TEMPERATURE, TIMER_ADD, TIMER_CANCEL, CHANGE_PASSWORD
} Command;

typedef struct {
    const char *name;
    Command command;
    int field_count;
    unsigned device_mask;
} CommandSpec;

/* Tra lệnh theo từ đầu tiên và loại thiết bị. Số tham số được kiểm tra riêng. */
static const CommandSpec *find_command(const char *name, DeviceType type)
{
    static const CommandSpec commands[] = {
        {"DISCOVER", DISCOVER, 1, 0},
        {"CONNECT_PASS", CONNECT_PASS, 3, 0},
        {"CONNECT_TOKEN", CONNECT_TOKEN, 3, 0},
        {"INFO", INFO, 1, 0},
        {"STATS", STATS, 3, 0},
        {"TIMERS", TIMERS, 1, 0},
        {"POWER", POWER, 2, 0},
        {"SPEED", SPEED, 2, 1U << FAN},
        {"MODE", MODE, 2, 1U << AC},
        {"TEMPERATURE", TEMPERATURE, 2, 1U << AC},
        {"TIMER_ADD", TIMER_ADD, 3, 0},
        {"TIMER_CANCEL", TIMER_CANCEL, 2, 0},
        {"CHANGE_PASSWORD", CHANGE_PASSWORD, 3, 0}
    };
    for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); ++i) {
        const CommandSpec *spec = &commands[i];
        if (!strcmp(spec->name, name) &&
            (!spec->device_mask || (spec->device_mask & (1U << type))))
            return spec;
    }
    return NULL;
}

/* Xử lý yêu cầu và xác thực lại token trước các lệnh cần quyền. */
void handle_request(Server *server, Session *session, char *request, Buffer *reply)
{
    char *fields[3];
    int count = words(request, fields, sizeof(fields) / sizeof(fields[0]));
    if (count == 0) {
        append(reply, INVALID_SYNTAX);
        return;
    }
    /* Khi quá số trường, words vẫn giữ ba trường đầu. */
    const CommandSpec *spec = find_command(fields[0], server->config.type);
    if (!spec) {
        append(reply, UNKNOWN_COMMAND);
        return;
    }
    if (count != spec->field_count) {
        append(reply, INVALID_SYNTAX);
        return;
    }
    Command command = spec->command;
    int64_t now = now_ms();
    if (command != DISCOVER && command != CONNECT_PASS && command != CONNECT_TOKEN) {
        if (session->stage != AUTHENTICATED) {
            append(reply, UNAUTHORIZED);
            return;
        }
        const char *error = token_error(server, session->app, session->hash, now);
        if (error) {
            if (!strcmp(error, UNAUTHORIZED))
                *session = (Session){0};
            append(reply, "%s", error);
            return;
        }
    }
    switch (command) {
    case DISCOVER: {
        char name[TEXT_SIZE];
        encode_text(server->config.name, name);
        append(reply, "200 DEVICE %s %s %s", server->config.id,
               device_types[server->config.type], name);
        break;
    }
    case CONNECT_PASS:
        if (!valid_uuid(fields[1]) || !valid_login_password(fields[2])) {
            append(reply, INVALID_VALUE);
        } else if (!password_check(fields[2], &server->data.verifier)) {
            *session = (Session){0};
            append(reply, UNAUTHORIZED);
        } else {
            issue_token(server, session, fields[1], reply);
        }
        break;
    case CONNECT_TOKEN: {
        char hash[TOKEN_SIZE];
        if (!valid_uuid(fields[1]) || !token_hash(fields[2], hash)) {
            append(reply, INVALID_VALUE);
            break;
        }
        const char *error = token_error(server, fields[1], hash, now);
        if (error) {
            if (!strcmp(error, UNAUTHORIZED))
                *session = (Session){0};
            append(reply, "%s", error);
            break;
        }
        strcpy(session->app, fields[1]);
        strcpy(session->hash, hash);
        session->stage = AUTHENTICATED;
        append(reply, "200 ");
        show_info(server, reply);
        break;
    }
    case CHANGE_PASSWORD:
        if (!valid_login_password(fields[1]) || !valid_password(fields[2])) {
            append(reply, INVALID_VALUE);
        } else if (!password_check(fields[1], &server->data.verifier)) {
            append(reply, "403 WRONG_PASSWORD");
        } else {
            change_password(server, session, fields[2], reply, now);
        }
        break;
    case INFO:
        append(reply, "200 ");
        show_info(server, reply);
        break;
    case POWER: case SPEED: case MODE: case TEMPERATURE:
        change_setting(server, session, reply,
                       command == TEMPERATURE ? "TEMP" : fields[0], fields[1], now);
        break;
    case STATS: {
        int64_t from, to;
        if (!stats_range(fields[1], fields[2], &from, &to) || from > now) {
            append(reply, INVALID_VALUE);
        } else {
            Day day;
            if (!database_stats(from, to, now, &day))
                append(reply, STORAGE_FAILED);
            else
                append(reply, "200 STATS %" PRIu64 " %.3f", day.on_ms, day.watt_ms / 3600000.0);
        }
        break;
    }
    case TIMERS: list_timers(reply, &server->data); break;
    case TIMER_ADD: timer_request(server, session, reply, NULL, fields[1], fields[2], now); break;
    case TIMER_CANCEL: timer_request(server, session, reply, fields[1], NULL, NULL, now); break;
    }
}
