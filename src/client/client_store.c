#define _POSIX_C_SOURCE 200809L
#include "client.h"

#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

/*
 * Tim thiet bi theo ID. Neu create duoc bat, tao ban ghi moi khi chua tim
 * thay.
 */
Device *find_device(App *app, const char *id, bool create)
{
    for (size_t i = 0; i < app->device_count; ++i)
        if (!strcmp(app->devices[i].id, id))
            return &app->devices[i];
    if (!create)
        return NULL;
    void *records = app->devices;
    Device *device = add_record(&records, &app->device_count, sizeof(*device));
    app->devices = records;
    if (device) {
        strcpy(device->id, id);
        device->link.fd = -1;
    }
    return device;
}

/* Tim phong theo ma va tra NULL neu phong khong ton tai. */
const Room *find_room(const App *app, unsigned id)
{
    for (size_t i = 0; i < app->room_count; ++i)
        if (app->rooms[i].id == id)
            return &app->rooms[i];
    return NULL;
}

/*
 * Ghi app ID, nha, phong, lien ket thiet bi va token sang dinh dang tep
 * client.
 */
static bool write_app(FILE *file, const void *argument)
{
    const App *app = argument;
    char encoded[TEXT_SIZE];
    encode_text(app->home, encoded);
    fprintf(file, "APP %s\nHOUSE %s\n", app->id, encoded);
    for (size_t i = 0; i < app->room_count; ++i) {
        encode_text(app->rooms[i].name, encoded);
        fprintf(file, "ROOM %u %s\n", app->rooms[i].id, encoded);
    }
    for (size_t i = 0; i < app->device_count; ++i) {
        const Device *device = &app->devices[i];
        if (device->room || device->label[0]) {
            encode_text(device->label, encoded);
            fprintf(file, "DEVICE %s %u %s\n", device->id, device->room, encoded);
        }
        if (device->token[0])
            fprintf(file, "TOKEN %s %s %" PRId64 "\n", device->id, device->token, device->expires);
    }
    return !ferror(file);
}

/*
 * Luu du lieu client qua tep tam roi thay tep hien tai sau khi ghi thanh
 * cong.
 */
bool save_app(const App *app)
{
    return save_file(app->path, write_app, app);
}

/* Tao app ID va bo phong, thiet bi mau cho lan chay dau tien. */
static bool create_app(App *app)
{
    static const char *const room_names[] = {"Phong bep", "Phong khach", "Phong ngu"};
    static const unsigned rooms[] = {1, 2, 3, 1, 2, 3, 3};
    static const char *const ids[] = {
        "lamp-01", "lamp-02", "lamp-03", "fan-01", "fan-02", "fan-03", "ac-01"
    };
    if (!uuid_create(app->id))
        return false;
    strcpy(app->home, "Nha cua toi");
    for (size_t i = 0; i < sizeof(room_names) / sizeof(room_names[0]); ++i) {
        void *records = app->rooms;
        Room *room = add_record(&records, &app->room_count, sizeof(*room));
        app->rooms = records;
        if (!room)
            return false;
        room->id = (unsigned)i + 1;
        strcpy(room->name, room_names[i]);
    }
    for (size_t i = 0; i < sizeof(ids) / sizeof(ids[0]); ++i) {
        Device *device = find_device(app, ids[i], true);
        if (!device)
            return false;
        device->room = rooms[i];
    }
    return save_app(app);
}

/* Doc mot ban ghi tu tep client, kiem tra cac truong va nap vao bo nho. */
static bool read_app(App *app, char **fields, int count)
{
    if (count < 2)
        return false;
    if (!strcmp(fields[0], "APP")) {
        if (count != 2 || !valid_uuid(fields[1]) || app->id[0])
            return false;
        strcpy(app->id, fields[1]);
        return true;
    }
    if (!strcmp(fields[0], "HOUSE"))
        return count == 2 && decode_text(fields[1], app->home, sizeof(app->home));
    uint64_t value;
    if (!strcmp(fields[0], "ROOM")) {
        if (count != 3 || !number(fields[1], &value) || value == 0 || value > UINT32_MAX ||
            find_room(app, (unsigned)value))
            return false;
        void *records = app->rooms;
        Room *room = add_record(&records, &app->room_count, sizeof(*room));
        app->rooms = records;
        if (!room)
            return false;
        room->id = (unsigned)value;
        return decode_text(fields[2], room->name, sizeof(room->name));
    }
    if (count != 4 || !valid_id(fields[1]))
        return false;
    Device *device = find_device(app, fields[1], true);
    if (!device)
        return false;
    if (!strcmp(fields[0], "DEVICE")) {
        if (!number(fields[2], &value) || value > UINT32_MAX ||
            (value && !find_room(app, (unsigned)value)))
            return false;
        device->room = (unsigned)value;
        return decode_text(fields[3], device->label, sizeof(device->label));
    }
    if (!strcmp(fields[0], "TOKEN")) {
        if (strlen(fields[2]) != 64 || strspn(fields[2], "0123456789abcdef") != 64 ||
            !number(fields[3], &value) || value > INT64_MAX)
            return false;
        strcpy(device->token, fields[2]);
        device->expires = (int64_t)value;
        return true;
    }
    return false;
}

/* Nap du lieu client da luu hoac khoi tao du lieu mau neu tep chua ton tai. */
bool load_app(App *app)
{
    FILE *file = fopen(app->path, "r");
    if (!file)
        return errno == ENOENT && create_app(app);
    char *line = NULL;
    size_t size = 0;
    bool ok = true;
    while (ok && getline(&line, &size, file) >= 0) {
        char *fields[4];
        int count = words(line, fields, sizeof(fields) / sizeof(fields[0]));
        ok = read_app(app, fields, count);
    }
    ok = ok && !ferror(file) && app->id[0] && app->home[0];
    free(line);
    fclose(file);
    return ok;
}
