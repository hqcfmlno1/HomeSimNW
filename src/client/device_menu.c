#define _POSIX_C_SOURCE 200809L
#include "client.h"

#include <inttypes.h>
#include <openssl/crypto.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/*
 * Doc mat khau, an ky tu tren terminal neu duoc va kiem tra do dai, ky tu hop
 * le.
 */
static bool read_password(const char *prompt, char password[66], bool new_password)
{
    struct termios previous, hidden;
    bool changed = false;
    if (tcgetattr(STDIN_FILENO, &previous) == 0) {
        hidden = previous;
        hidden.c_lflag &= (tcflag_t)~ECHO;
        changed = tcsetattr(STDIN_FILENO, TCSAFLUSH, &hidden) == 0;
    }
    bool ok = input(prompt, password, 66);
    if (changed) {
        tcsetattr(STDIN_FILENO, TCSANOW, &previous);
        putchar('\n');
    }
    if (!ok || !password[0])
        ok = false;
    else if (!(new_password ? valid_password(password) : valid_login_password(password))) {
        puts(new_password ? "Mat khau moi can 8-64 ky tu ASCII, khong co khoang trang."
                          : "Mat khau khoi tao la 1. Mat khau da doi can 8-64 ky tu ASCII.");
        ok = false;
    }
    if (!ok)
        OPENSSL_cleanse(password, 66);
    return ok;
}

/* Doi ma phan hoi loi hoac loi ket noi thanh thong bao tren terminal. */
static void show_error(int status, const char *response)
{
    if (status < 0) {
        puts("Mat ket noi hoac phan hoi khong hop le.");
        return;
    }
    const char *message;
    switch (status) {
    case 400:
        message = response && !strcmp(response, "400 UNKNOWN_COMMAND") ?
                  "Thiet bi khong nhan dien lenh" : "Yeu cau sai cu phap";
        break;
    case 401: message = "Can xac thuc lai hoac sai mat khau"; break;
    case 403: message = "Sai mat khau cu"; break;
    case 404: message = "Lich khong con kha dung"; break;
    case 409:
        message = response && !strcmp(response, "409 DEVICE_OFF") ?
                  "Thiet bi dang tat. Hay bat thiet bi truoc" : "Da du 32 lich dang cho";
        break;
    case 422: message = "Gia tri khong hop le. Hay kiem tra va nhap lai"; break;
    case 500: message = "Thiet bi khong the doc hoac luu du lieu"; break;
    default: message = "Phan hoi khong mong doi"; break;
    }
    printf("%s (%s).\n", message, response ? response : "");
}

/*
 * Xoa token va han dung cua thiet bi khoi du lieu client, sau do ghi lai tep.
 */
static void forget_token(App *app, Device *device)
{
    if (device->token[0]) {
        OPENSSL_cleanse(device->token, sizeof(device->token));
        device->expires = 0;
        save_or_warn(app);
    }
}

/* Đọc CAP để chỉ hiện thao tác thiết bị đã công bố hỗ trợ. */
static void read_capabilities(Link *link, const char *reply)
{
    link->can_speed = false;
    link->can_mode = false;
    link->can_temperature = false;
    for (const char *line = strchr(reply, '\n'); line; line = strchr(line, '\n')) {
        ++line;
        if (!strncmp(line, "CAP SPEED ", 10))
            link->can_speed = true;
        else if (!strncmp(line, "CAP MODE ", 9))
            link->can_mode = true;
        else if (!strncmp(line, "CAP TEMP ", 9))
            link->can_temperature = true;
    }
}

/* Xác thực bằng token đã lưu hoặc bằng mật khẩu thiết bị. */
static bool authenticate(App *app, Device *device, Link *link)
{
    char request[180], *reply = NULL;
    if (device->token[0]) {
        snprintf(request, sizeof(request), "CONNECT_TOKEN %s %s", app->id, device->token);
        int status = exchange(link, request, &reply);
        OPENSSL_cleanse(request, sizeof(request));
        if (status == 200) {
            read_capabilities(link, reply);
            free(reply);
            return true;
        }
        show_error(status, reply);
        free(reply);
        if (status != 401)
            return false;
        forget_token(app, device);
    }
    for (;;) {
        char password[66] = {0};
        if (!read_password("Mat khau (de trong de huy): ", password, false))
            return false;
        snprintf(request, sizeof(request), "CONNECT_PASS %s %s", app->id, password);
        OPENSSL_cleanse(password, sizeof(password));
        reply = NULL;
        int status = exchange(link, request, &reply);
        OPENSSL_cleanse(request, sizeof(request));
        if (status == 200) {
            char temporary[TOKEN_SIZE];
            int64_t expires;
            if (sscanf(reply, "200 TOKEN %64s %" SCNd64, temporary, &expires) != 2 ||
                strspn(temporary, "0123456789abcdef") != 64 || expires <= 0) {
                puts("Phan hoi token khong hop le.");
                free(reply);
                return false;
            }
            read_capabilities(link, reply);
            strcpy(device->token, temporary);
            device->expires = expires;
            OPENSSL_cleanse(temporary, sizeof(temporary));
            OPENSSL_cleanse(reply, strlen(reply));
            free(reply);
            save_or_warn(app);
            return true;
        }
        show_error(status, reply);
        free(reply);
        if (status != 401)
            return false;
    }
}

/* Mở lại TCP khi cần rồi xác thực phiên trên socket của thiết bị. */
static bool ready_device(App *app, Device *device)
{
    Link *link = &device->link;
    if (link->fd < 0 && (!device->ip[0] || !open_device(link, device, app->port))) {
        puts("Khong ket noi duoc thiet bi. Hay thu lai hoac quet lai.");
        return false;
    }
    if (!link->authenticated) {
        if (!authenticate(app, device, link)) {
            close_device(link);
            return false;
        }
        link->authenticated = true;
    }
    return true;
}

/* Xử lý lỗi chung và để vòng lặp giao diện xác thực lại khi nhận 401. */
static int send_command(App *app, Device *device, const char *command, char **reply)
{
    Link *link = &device->link;
    int status = exchange(link, command, reply);
    if (status != 200)
        show_error(status, *reply);
    if (status == 401) {
        forget_token(app, device);
        link->authenticated = false;
    }
    return status;
}

/* Doi moc Unix mili giay thanh chuoi ngay gio theo UTC+07. */
static void print_time(int64_t ms, char output[32])
{
    time_t seconds = (time_t)(ms / 1000 + 7 * 3600);
    struct tm time;
    if (!gmtime_r(&seconds, &time) || !strftime(output, 32, "%Y-%m-%d %H:%M:%S", &time))
        snprintf(output, 32, "%" PRId64, ms);
}

/*
 * Hiển thị thông tin thiết bị, thống kê hoặc kết quả thao tác.
 */
static void show_reply(char *reply)
{
    char *save;
    for (char *line = strtok_r(reply + 4, "\n", &save); line;
         line = strtok_r(NULL, "\n", &save)) {
        char id[65], type[32], name[TEXT_SIZE], decoded[NAME_SIZE];
        char power[8], speed[8], mode[8], temp[8], status[16], actor[UUID_SIZE];
        unsigned watts;
        uint64_t duration;
        int64_t time;
        double energy;
        char when[32];
        if (sscanf(line, "INFO %64s %31s %1154s", id, type, name) == 3 &&
            decode_text(name, decoded, sizeof(decoded))) {
            printf("%s [%s, %s]\n", decoded, type, id);
        } else if (sscanf(line, "STATE %7s %7s %7s %7s %u", power, speed, mode, temp, &watts) == 5) {
            printf("Trang thai: %s, %u W", !strcmp(power, "ON") ? "Bat" : "Tat", watts);
            if (strcmp(speed, "NA"))
                printf(", toc do %s", speed);
            if (strcmp(mode, "NA"))
                printf(", che do %s, %s C", mode, temp);
            putchar('\n');
        } else if (sscanf(line, "STATS %" SCNu64 " %lf", &duration, &energy) == 2) {
            printf("Thoi gian bat: %.3f gio | Dien nang uoc tinh: %.3f Wh\n",
                   duration / 3600000.0, energy);
        } else if (sscanf(line, "TIMER %36s %7s %" SCNd64 " %15s %36s",
                          id, power, &time, status, actor) == 5) {
            print_time(time, when);
            printf("%s | %s | %s (UTC+07) | %s\n", id, power, when, status);
        } else {
            puts(line);
        }
    }
}

/* Đổi mật khẩu và xác thực lại trên cùng kết nối sau khi thành công. */
static void update_password(App *app, Device *device)
{
    char old_password[66] = {0}, new_password[66] = {0}, request[160];
    if (!read_password("Mat khau cu (de trong de huy): ", old_password, false))
        return;
    if (!read_password("Mat khau moi (de trong de huy): ", new_password, true)) {
        OPENSSL_cleanse(old_password, sizeof(old_password));
        return;
    }
    snprintf(request, sizeof(request), "CHANGE_PASSWORD %s %s", old_password, new_password);
    OPENSSL_cleanse(old_password, sizeof(old_password));
    OPENSSL_cleanse(new_password, sizeof(new_password));
    char *reply;
    int status = send_command(app, device, request, &reply);
    OPENSSL_cleanse(request, sizeof(request));
    if (status == 200) {
        forget_token(app, device);
        device->link.authenticated = false;
        puts("Da doi mat khau. Hay dang nhap bang mat khau moi.");
    } else if (status < 0 || status == 500) {
        puts("Neu khong ro mat khau da doi chua, hay xac thuc lai truoc khi thu doi lan nua.");
    }
    free(reply);
}

/* Đọc kỳ thống kê và ngày, tháng hoặc năm để tạo yêu cầu STATS. */
static bool stats_request(char request[120])
{
    uint64_t type;
    char date[32];
    const char *const periods[] = {"DAY", "MONTH", "YEAR"};
    if (!choose("Ky thong ke (1: ngay, 2: thang, 3: nam): ", &type) ||
        type < 1 || type > 3) {
        puts("Ky thong ke khong hop le.");
        return false;
    }
    const char *const labels[] = {"Ngay (YYYY-MM-DD): ", "Thang (YYYY-MM): ", "Nam (YYYY): "};
    if (!input(labels[type - 1], date, sizeof(date)) || !date[0] || strchr(date, ' '))
        return false;
    snprintf(request, 120, "STATS %s %s", periods[type - 1], date);
    return true;
}

/* Đọc hành động và số giây chờ để tạo yêu cầu TIMER_ADD. */
static bool timer_request(char request[120])
{
    uint64_t action, seconds;
    if (!choose("Hen (1: bat, 2: tat): ", &action) || (action != 1 && action != 2) ||
        !choose("Sau bao nhieu giay: ", &seconds) || seconds == 0 ||
        seconds > UINT32_MAX) {
        puts("Khong the tao lich voi gia tri da nhap.");
        return false;
    }
    snprintf(request, 120, "TIMER_ADD %s %" PRIu64, action == 1 ? "ON" : "OFF", seconds);
    return true;
}

/*
 * Chuyen lua chon trong menu thanh lenh giao thuc phu hop voi loai thiet bi.
 */
static bool make_request(uint64_t action, const Link *link, char request[120])
{
    uint64_t setting;
    switch (action) {
    case 1: strcpy(request, "INFO"); return true;
    case 2: strcpy(request, "POWER ON"); return true;
    case 3: strcpy(request, "POWER OFF"); return true;
    case 5: return stats_request(request);
    case 6: return timer_request(request);
    case 11:
        if (link->can_speed && choose("Toc do (1-3): ", &setting) && setting >= 1 && setting <= 3) {
            snprintf(request, 120, "SPEED %" PRIu64, setting);
            return true;
        }
        break;
    case 12:
        if (link->can_mode && choose("Che do (1: COOL, 2: HEAT, 3: DRY): ", &setting) &&
            setting >= 1 && setting <= 3) {
            const char *const modes[] = {"COOL", "HEAT", "DRY"};
            snprintf(request, 120, "MODE %s", modes[setting - 1]);
            return true;
        }
        break;
    case 13:
        if (link->can_temperature && choose("Nhiet do (18-30 C): ", &setting) && setting >= 18 && setting <= 30) {
            snprintf(request, 120, "TEMPERATURE %" PRIu64, setting);
            return true;
        }
        break;
    default: break;
    }
    puts("Lua chon hoac gia tri khong hop le.");
    return false;
}

/* Lấy và hiển thị ảnh chụp danh sách. ID theo dòng dùng để hủy đúng lịch. */
static size_t refresh_timers(App *app, Device *device, char ids[32][UUID_SIZE])
{
    char *reply;
    int status = send_command(app, device, "TIMERS", &reply);
    if (status != 200) {
        free(reply);
        return 0;
    }
    char *save;
    char *line = strtok_r(reply + 4, "\n", &save);
    uint64_t count;
    if (!line || strncmp(line, "COUNT ", 6) || !number(line + 6, &count) || count > 32)
        goto invalid;

    for (size_t i = 0; i < count; ++i) {
        char *fields[6];
        uint64_t due;
        line = strtok_r(NULL, "\n", &save);
        if (!line || words(line, fields, 6) != 6 || strcmp(fields[0], "TIMER") ||
            !valid_uuid(fields[1]) || (strcmp(fields[2], "ON") && strcmp(fields[2], "OFF")) ||
            !number(fields[3], &due) || due > INT64_MAX || strcmp(fields[4], "PENDING") ||
            !valid_uuid(fields[5]))
            goto invalid;
        strcpy(ids[i], fields[1]);
        char when[32];
        print_time((int64_t)due, when);
        printf("%zu. %s luc %s (UTC+07)\n", i + 1,
               !strcmp(fields[2], "ON") ? "Bat" : "Tat", when);
    }
    if (strtok_r(NULL, "\n", &save))
        goto invalid;
    if (count == 0)
        puts("Khong co lich dang cho.");
    free(reply);
    return (size_t)count;

invalid:
    puts("Danh sach lich khong hop le.");
    free(reply);
    return 0;
}

/* Mở menu và giữ TCP khi người dùng quay lại danh sách thiết bị. */
void device_menu(App *app, Device *device)
{
    Link *link = &device->link;
    while (ready_device(app, device)) {
        printf("\n%s [%s]\n", device->label[0] ? device->label : device->name, device->id);
        puts("1. Thong tin va trang thai\n2. Bat\n3. Tat\n5. Thong ke\n"
             "6. Hen gio\n7. Lich dang cho\n8. Huy lich\n9. Ngat ket noi\n10. Doi mat khau");
        if (link->can_speed)
            puts("11. Chinh toc do");
        if (link->can_mode)
            puts("12. Chon che do");
        if (link->can_temperature)
            puts("13. Dat nhiet do");
        puts("0. Quay lai");
        uint64_t action;
        if (!choose("Lua chon: ", &action)) {
            if (feof(stdin) || ferror(stdin))
                break;
            continue;
        }
        if (action == 0)
            break;
        if (action == 9) {
            close_device(link);
            break;
        }
        if (action == 10) {
            update_password(app, device);
            continue;
        }
        char request[120], *reply;
        char ids[32][UUID_SIZE];
        if (action == 7 || action == 8) {
            size_t count = refresh_timers(app, device, ids);
            uint64_t selected;
            if (action == 7 || count == 0 ||
                !choose("So lich can huy (0: quay lai): ", &selected) || selected == 0)
                continue;
            if (selected > count) {
                puts("Khong co lich nay.");
                continue;
            }
            snprintf(request, sizeof(request), "TIMER_CANCEL %s", ids[selected - 1]);
        } else if (!make_request(action, link, request)) {
            continue;
        }
        int status = send_command(app, device, request, &reply);
        if (status == 200) {
            if (action == 1)
                read_capabilities(link, reply);
            show_reply(reply);
        }
        free(reply);

        if (status < 0 || status == 500) {
            if (action == 6 || action == 8)
                puts("Hay kiem tra danh sach lich truoc khi thu lai thao tac.");
            else if (action == 2 || action == 3 || (action >= 11 && action <= 13))
                puts("Hay xem lai trang thai thiet bi truoc khi thu lai thao tac.");
        }
        if ((action == 6 || action == 8) &&
            (status == 200 || status == 404 || status == 409 || status == 500 || status < 0)) {
            if (!ready_device(app, device))
                break;
            refresh_timers(app, device, ids);
        }
    }
}
