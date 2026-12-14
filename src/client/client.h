#ifndef HOME_SIM_CLIENT_H
#define HOME_SIM_CLIENT_H

#include "common.h"
#include "frame.h"

#define IPV4_SIZE 16

typedef struct {
    unsigned id;
    char name[NAME_SIZE];
} Room;

typedef struct {
    int fd;
    FrameReader reader;
    bool authenticated;
    bool can_speed;
    bool can_mode;
    bool can_temperature;
} Link;

typedef struct {
    char id[65];
    char type[32];
    char name[NAME_SIZE];
    char label[NAME_SIZE];
    char ip[IPV4_SIZE];
    unsigned room;
    char token[TOKEN_SIZE];
    int64_t expires;
    Link link;
} Device;

typedef struct {
    char id[UUID_SIZE];
    char home[NAME_SIZE];
    Room *rooms;
    size_t room_count;
    Device *devices;
    size_t device_count;
    const char *path;
    const char *network;
    uint16_t port;
} App;

Device *find_device(App *app, const char *id, bool create);
const Room *find_room(const App *app, unsigned id);
bool load_app(App *app);
bool save_app(const App *app);
int scan_devices(App *app);
bool open_device(Link *link, const Device *device, uint16_t port);
int exchange(Link *link, const char *request, char **response);
void close_device(Link *link);
void device_menu(App *app, Device *device);
bool input(const char *prompt, char *out, size_t size);
bool choose(const char *prompt, uint64_t *value);
void save_or_warn(const App *app);

#endif
