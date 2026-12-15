#include "model.h"

#include <stdlib.h>
#include <string.h>

/* Giải phóng các mảng dữ liệu động đang giữ trong RAM. */
void free_device(DeviceData *data)
{
    free(data->tokens);
    free(data->timers);
    free(data->logs);
    *data = (DeviceData){0};
}

/* Sao chép một mảng bản ghi để tạo bản sao độc lập trước khi cập nhật. */
static void *copy_records(const void *source, size_t count, size_t size)
{
    if (!count)
        return NULL;
    void *copy = malloc(count * size);
    if (copy)
        memcpy(copy, source, count * size);
    return copy;
}

/* Tạo bản sao DeviceData cho transaction cập nhật an toàn. */
bool clone_device(DeviceData *copy, const DeviceData *source)
{
    *copy = *source;
    copy->tokens = copy_records(source->tokens, source->token_count, sizeof(*source->tokens));
    copy->timers = copy_records(source->timers, source->timer_count, sizeof(*source->timers));
    copy->logs = copy_records(source->logs, source->log_count, sizeof(*source->logs));
    if ((copy->token_count && !copy->tokens) || (copy->timer_count && !copy->timers) ||
        (copy->log_count && !copy->logs)) {
        free_device(copy);
        return false;
    }
    return true;
}
