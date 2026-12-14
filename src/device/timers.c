#define _POSIX_C_SOURCE 200809L
#include "server.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

/*
 * Ghi dữ liệu vào database, thay bản trong RAM khi thành công và đánh thức
 * luồng hẹn giờ.
 */
bool commit_device(Server *server, DeviceData *next)
{
    if (!save_device(server->path, next, server->config.type)) {
        free_device(next);
        return false;
    }
    free(next->logs);
    next->logs = NULL;
    next->log_count = 0;
    free_device(&server->data);
    server->data = *next;
    *next = (DeviceData){0};
    pthread_cond_signal(&server->changed);
    return true;
}

/* Thuc hien lich den han, ghi nhat ky va xoa lich trong cung lan luu. */
static bool execute_timer(Server *server, size_t index, int64_t now)
{
    DeviceData next;
    if (!clone_device(&next, &server->data))
        return false;
    Timer timer = next.timers[index];
    if (!account(&next, &server->config, now) ||
        !record_log(&next, now, "TIMER_EXECUTED", "SYSTEM", timer.id)) {
        free_device(&next);
        return false;
    }
    set_power(&next, server->config.type, timer.on);
    --next.timer_count;
    memmove(next.timers + index, next.timers + index + 1,
            (next.timer_count - index) * sizeof(*next.timers));
    return commit_device(server, &next);
}

/* Chay luong hen gio de cho lich gan nhat va thuc hien khi den han. */
void *run_timers(void *argument)
{
    Server *server = argument;
    pthread_mutex_lock(&server->lock);
    for (;;) {
        size_t selected = server->data.timer_count;
        int64_t due = INT64_MAX;
        for (size_t i = 0; i < server->data.timer_count; ++i) {
            const Timer *timer = &server->data.timers[i];
            if (timer->status == PENDING && timer->due < due) {
                selected = i;
                due = timer->due;
            }
        }
        if (selected == server->data.timer_count) {
            pthread_cond_wait(&server->changed, &server->lock);
            continue;
        }
        int64_t now = now_ms();
        if (due <= now) {
            if (execute_timer(server, selected, now))
                continue;
            perror("Luu lich");
            due = now + 1000;
        }
        struct timespec deadline = {
            .tv_sec = (time_t)(due / 1000),
            .tv_nsec = (long)(due % 1000) * 1000000L,
        };
        pthread_cond_timedwait(&server->changed, &server->lock, &deadline);
    }
}
