#define _POSIX_C_SOURCE 200809L
#include "client.h"

#include <arpa/inet.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <unistd.h>

static bool ended;

/*
 * In loi nhac va doc mot dong tu terminal. Tra false khi het du lieu hoac
 * dong nhap khong hop le.
 */
bool input(const char *prompt, char *out, size_t size)
{
    fputs(prompt, stdout);
    fflush(stdout);
    if (!fgets(out, (int)size, stdin)) {
        ended = true;
        return false;
    }
    char *newline = strchr(out, '\n');
    if (newline)
        *newline = '\0';
    else if (!feof(stdin)) {
        int c = getchar();
        if (c != '\n' && c != EOF) {
            while ((c = getchar()) != EOF && c != '\n')
                ;
            puts("Du lieu nhap qua dai.");
            return false;
        }
    }
    for (size_t i = 0; out[i]; ++i) {
        unsigned char c = (unsigned char)out[i];
        if (c < 32 || c == 127) {
            puts("Du lieu nhap khong hop le.");
            return false;
        }
    }
    return true;
}

/* Doc lua chon dang so nguyen khong am tu terminal. */
bool choose(const char *prompt, uint64_t *value)
{
    char line[32];
    if (!input(prompt, line, sizeof(line)))
        return false;
    if (!number(line, value)) {
        puts("Hay nhap mot so.");
        return false;
    }
    return true;
}

/* Luu du lieu client va thong bao neu khong ghi duoc tep. */
void save_or_warn(const App *app)
{
    if (!save_app(app))
        fprintf(stderr, "Khong the luu %s.\n", app->path);
}

/*
 * Hien thi ten, ID, loai, phong va dia chi cua thiet bi. Loc theo phong neu co.
 */
static void show_devices(const App *app, const Room *room)
{
    for (size_t i = 0; i < app->device_count; ++i) {
        const Device *device = &app->devices[i];
        if (room && device->room != room->id)
            continue;
        const Room *assigned = find_room(app, device->room);
        const char *name = device->label[0] ? device->label :
                           device->name[0] ? device->name : device->id;
        printf("%zu. %s [%s] - %s - %s - %s\n", i + 1, name, device->id,
               device->type[0] ? device->type : "Chua ro loai",
               assigned ? assigned->name : "Chua gan phong",
               device->ip[0] ? device->ip : "Chua tim thay");
    }
}

/* Cho nguoi dung chon mot thiet bi trong danh sach dang hien thi. */
static Device *select_device(App *app, const Room *room)
{
    show_devices(app, room);
    uint64_t choice;
    if (!choose("So thiet bi (0: quay lai): ", &choice) || choice == 0)
        return NULL;
    if (choice > app->device_count || (room && app->devices[choice - 1].room != room->id)) {
        puts("Khong co thiet bi nay.");
        return NULL;
    }
    return &app->devices[choice - 1];
}

/* Mo menu dieu khien khi client da tim duoc dia chi cua thiet bi. */
static void control_device(App *app, Device *device)
{
    if (!device)
        return;
    if (!device->ip[0] && device->link.fd < 0) {
        puts("Chua tim thay dia chi. Hay quet lai thiet bi.");
        return;
    }
    device_menu(app, device);
}

/* In ma va ten cua cac phong da luu trong ung dung. */
static void show_rooms(const App *app)
{
    for (size_t i = 0; i < app->room_count; ++i)
        printf("%u. %s\n", app->rooms[i].id, app->rooms[i].name);
}

/*
 * Cho phep chon phong de dieu khien thiet bi, them phong, doi ten hoac xoa
 * phong.
 */
static void rooms_menu(App *app)
{
    while (!ended) {
        printf("\nPHONG - %s\n", app->home);
        show_rooms(app);
        puts("\n1. Chon phong\n2. Them phong\n3. Doi ten phong\n4. Xoa phong\n0. Quay lai");
        uint64_t action, id;
        char name[NAME_SIZE];
        if (!choose("Lua chon: ", &action))
            continue;
        if (action == 0)
            return;
        if (action == 2) {
            if (!input("Ten phong: ", name, sizeof(name)) || !name[0])
                continue;
            unsigned new_id = 1;
            while (find_room(app, new_id))
                ++new_id;
            void *records = app->rooms;
            Room *room = add_record(&records, &app->room_count, sizeof(*room));
            app->rooms = records;
            if (!room) {
                puts("Khong the them phong.");
                continue;
            }
            room->id = new_id;
            strcpy(room->name, name);
            save_or_warn(app);
            continue;
        }
        if (action != 1 && action != 3 && action != 4) {
            puts("Lua chon khong hop le.");
            continue;
        }
        if (!choose("Ma phong (0: quay lai): ", &id) || id == 0)
            continue;
        const Room *room = id <= UINT32_MAX ? find_room(app, (unsigned)id) : NULL;
        if (!room) {
            puts("Khong co phong nay.");
            continue;
        }
        size_t index = (size_t)(room - app->rooms);
        if (action == 1) {
            control_device(app, select_device(app, room));
        } else if (action == 3) {
            if (input("Ten moi: ", name, sizeof(name)) && name[0]) {
                strcpy(app->rooms[index].name, name);
                save_or_warn(app);
            }
        } else {
            for (size_t i = 0; i < app->device_count; ++i)
                if (app->devices[i].room == id)
                    app->devices[i].room = 0;
            --app->room_count;
            memmove(app->rooms + index, app->rooms + index + 1,
                    (app->room_count - index) * sizeof(*app->rooms));
            save_or_warn(app);
        }
    }
}

/* Gan thiet bi vao phong duoc chon hoac go lien ket khi nhap 0. */
static void assign_room(App *app)
{
    Device *device = select_device(app, NULL);
    if (!device)
        return;
    show_rooms(app);
    uint64_t room;
    if (!choose("Ma phong (0: bo gan phong): ", &room))
        return;
    if (room > UINT32_MAX || (room && !find_room(app, (unsigned)room))) {
        puts("Khong co phong nay.");
        return;
    }
    device->room = (unsigned)room;
    save_or_warn(app);
}

/* Nap du lieu client, quet thiet bi va chay menu chinh cua ung dung. */
int main(int argc, char **argv)
{
    App app = {
        .network = argc > 1 ? argv[1] : "127.0.0.0",
        .path = argc > 3 ? argv[3] : "client.state",
        .port = DEVICE_PORT,
    };
    uint64_t port;
    struct in_addr network;
    if (argc > 4 || inet_pton(AF_INET, app.network, &network) != 1 ||
        (ntohl(network.s_addr) & 255U) != 0 ||
        (argc >= 3 && (!number(argv[2], &port) || port == 0 || port > UINT16_MAX))) {
        fprintf(stderr, "Cach dung: %s [mang-ipv4-24 [cong [file-du-lieu]]]\n", argv[0]);
        return EXIT_FAILURE;
    }
    if (argc >= 3)
        app.port = (uint16_t)port;

    char lock_path[4096];
    int length = snprintf(lock_path, sizeof(lock_path), "%s.lock", app.path);
    if (length < 0 || (size_t)length >= sizeof(lock_path))
        return EXIT_FAILURE;
    FILE *lock = fopen(lock_path, "a");
    if (!lock) {
        perror(lock_path);
        return EXIT_FAILURE;
    }
    if (flock(fileno(lock), LOCK_EX | LOCK_NB) < 0) {
        fprintf(stderr, "Du lieu dang duoc mot client khac su dung: %s\n", app.path);
        fclose(lock);
        return EXIT_FAILURE;
    }
    if (!load_app(&app)) {
        fprintf(stderr, "Khong the doc hoac tao %s.\n", app.path);
        free(app.rooms);
        free(app.devices);
        fclose(lock);
        return EXIT_FAILURE;
    }
    if (scan_devices(&app) < 0)
        puts("Khong the quet thiet bi.");

    while (!ended) {
        printf("\nHOME SIM - %s\n", app.home);
        puts("1. Quet lai thiet bi\n2. Chon thiet bi\n3. Quan ly phong\n"
             "4. Gan thiet bi vao phong\n5. Doi ten hien thi cua thiet bi\n"
             "6. Doi ten nha\n0. Thoat");
        uint64_t action;
        char name[NAME_SIZE];
        if (!choose("Lua chon: ", &action))
            continue;
        switch (action) {
        case 0: ended = true; break;
        case 1:
            if (scan_devices(&app) < 0)
                puts("Khong the quet thiet bi.");
            break;
        case 2: control_device(&app, select_device(&app, NULL)); break;
        case 3: rooms_menu(&app); break;
        case 4: assign_room(&app); break;
        case 5: {
            Device *device = select_device(&app, NULL);
            if (device && input("Ten hien thi (de trong de dat lai): ", name, sizeof(name))) {
                strcpy(device->label, name);
                save_or_warn(&app);
            }
            break;
        }
        case 6:
            if (input("Ten nha moi: ", name, sizeof(name)) && name[0]) {
                strcpy(app.home, name);
                save_or_warn(&app);
            }
            break;
        default: puts("Lua chon khong hop le."); break;
        }
    }
    for (size_t i = 0; i < app.device_count; ++i)
        close_device(&app.devices[i].link);
    free(app.rooms);
    free(app.devices);
    fclose(lock);
    return EXIT_SUCCESS;
}
