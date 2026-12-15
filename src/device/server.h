#ifndef HOME_SIM_SERVER_H
#define HOME_SIM_SERVER_H

#include "model.h"
#include <pthread.h>

typedef enum { PUBLIC, AUTHENTICATED } Stage;

typedef struct {
    Stage stage;
    char app[UUID_SIZE];
    char hash[TOKEN_SIZE];                  // hash của token của phiên hiện tại
} Session;

typedef struct {
    DeviceConfig config;
    DeviceData data;
    pthread_mutex_t lock;                   // được sử dụng để làm gì
    pthread_cond_t changed;
} Server;

bool commit_device(Server *server, DeviceData *next);
void *run_timers(void *argument);
void handle_request(Server *server, Session *session, char *request, Buffer *reply);

#endif
