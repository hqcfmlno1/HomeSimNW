#define _POSIX_C_SOURCE 200809L
#include "client.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

/*
 * Mo ket noi TCP den IP va cong chi dinh. Tra socket neu ket noi duoc, hoac
 * -1 neu loi hay het han cho.
 */
static int connect_timeout(const char *ip, uint16_t port, int timeout_ms)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;

    int flags = fcntl(fd, F_GETFL);
    struct sockaddr_in address = { .sin_family = AF_INET, .sin_port = htons(port) };
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0 ||                                               // tại sao lại cần đoạn này
        inet_pton(AF_INET, ip, &address.sin_addr) != 1)
        goto fail;
    if (connect(fd, (struct sockaddr *)&address, sizeof(address)) < 0) {
        if (errno != EINPROGRESS)
            goto fail;
        struct pollfd entry = { .fd = fd, .events = POLLOUT };
        int result;
        do {
            result = poll(&entry, 1, timeout_ms);
        } while (result < 0 && errno == EINTR);
        int error;
        socklen_t size = sizeof(error);
        if (result <= 0 || getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &size) < 0 || error)
            goto fail;
    }
    if (fcntl(fd, F_SETFL, flags) < 0)
        goto fail;
    struct timeval timeout = { .tv_sec = timeout_ms / 1000,
                               .tv_usec = (timeout_ms % 1000) * 1000 };
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) < 0 ||
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) < 0)
        goto fail;
    return fd;
fail:
    close(fd);
    return -1;
}

/*
 * Gui mot yeu cau, doc mot phan hoi va tra ma trang thai. Ben goi giai phong
 * phan hoi da nhan.
 */
int exchange(Link *link, const char *request, char **response)
{
    *response = NULL;
    if (frame_write(link->fd, request, strlen(request)) < 0 ||
        frame_read(&link->reader, link->fd, response) != 1)
        goto fail;
    const char *text = *response;
    if (strlen(text) < 4 || text[3] != ' ')
        goto fail;
    for (int i = 0; i < 3; ++i)
        if (text[i] < '0' || text[i] > '9')
            goto fail;
    return (text[0] - '0') * 100 + (text[1] - '0') * 10 + text[2] - '0';
fail:
    close_device(link);
    return -1;
}

/* Dong socket va giai phong bo dem nhan cua ket noi thiet bi. */
void close_device(Link *link)
{
    if (link->fd >= 0)
        close(link->fd);
    frame_reader_destroy(&link->reader);
    *link = (Link){.fd = -1};
}

/* Gui DISCOVER va dien ID, loai, ten thiet bi tu phan hoi hop le. */
static bool read_device(Link *link, Device *device)
{
    char *reply;
    bool found = false;
    if (exchange(link, "DISCOVER", &reply) == 200) {
        char *fields[5];
        int count = words(reply, fields, sizeof(fields) / sizeof(fields[0]));
        if (count == 5 && !strcmp(fields[0], "200") && !strcmp(fields[1], "DEVICE") &&
            valid_id(fields[2]) && (!strcmp(fields[3], "LAMP") || !strcmp(fields[3], "FAN") ||
            !strcmp(fields[3], "AIR_CONDITIONER")) &&
            decode_text(fields[4], device->name, sizeof(device->name))) {
            strcpy(device->id, fields[2]);
            strcpy(device->type, fields[3]);
            found = true;
        }
    }
    free(reply);
    return found;
}

/*
 * Mo ket noi va doi chieu ID, loai qua DISCOVER truoc khi gui thong tin xac
 * thuc.
 */
bool open_device(Link *link, const Device *device, uint16_t port)
{
    frame_reader_init(&link->reader);
    link->fd = connect_timeout(device->ip, port, 5000);
    if (link->fd < 0)
        return false;

    Device discovered = {0};
    if (read_device(link, &discovered) && !strcmp(device->id, discovered.id) &&
        !strcmp(device->type, discovered.type))
        return true;
    close_device(link);
    return false;
}

/*
 * Quet mang /24, cap nhat danh sach theo ID va in cac thiet bi tim thay.
 */
int scan_devices(App *app)
{
    struct in_addr address;
    if (inet_pton(AF_INET, app->network, &address) != 1 ||
        (ntohl(address.s_addr) & 255U) != 0)
        return -1;

    uint32_t prefix = ntohl(address.s_addr);
    int found = 0;
    for (size_t i = 0; i < app->device_count; ++i)
        app->devices[i].ip[0] = '\0';

    printf("Dang quet %s/24, cong %u...\n", app->network, (unsigned)app->port);
    fflush(stdout);
    for (uint32_t host = 1; host <= 254; ++host) {
        struct in_addr target = {.s_addr = htonl(prefix | host)};
        char ip[IPV4_SIZE];
        if (!inet_ntop(AF_INET, &target, ip, sizeof(ip)))
            continue;
        Link link = {.fd = connect_timeout(ip, app->port, 180)};
        if (link.fd < 0)
            continue;
        frame_reader_init(&link.reader);
        link.reader.limit = 2048;
        Device discovered = {0};
        bool identified = read_device(&link, &discovered);
        close_device(&link);
        if (!identified)
            continue;
        Device *device = find_device(app, discovered.id, true);
        if (!device)
            return -1;
        if (!device->ip[0]) {
            strcpy(device->ip, ip);
            strcpy(device->type, discovered.type);
            strcpy(device->name, discovered.name);
            ++found;
        }
    }
    printf("Tim thay %d thiet bi.\n", found);
    if (found > 0) {
        printf("%-16s %-16s %-15s %s\n", "ID", "Loai", "IP", "Ten hien thi");
        for (size_t i = 0; i < app->device_count; ++i) {
            const Device *device = &app->devices[i];
            if (device->ip[0])
                printf("%-16s %-16s %-15s %s\n", device->id, device->type, device->ip,
                       device->label[0] ? device->label : device->name);
        }
    }
    return found;
}
