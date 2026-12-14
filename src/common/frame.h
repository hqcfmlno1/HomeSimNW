#ifndef HOME_SIM_FRAME_H
#define HOME_SIM_FRAME_H

#include <stddef.h>

/* A reader belongs to exactly one TCP connection. */
typedef struct {
    char *data;
    size_t length;
    size_t capacity;
    size_t limit;
} FrameReader;

void frame_reader_init(FrameReader *reader);
void frame_reader_destroy(FrameReader *reader);

/* 1: frame received, 0: clean EOF, -1: I/O or allocation error,
   -2: invalid, oversized or incomplete frame. Caller frees *frame. */
int frame_read(FrameReader *reader, int fd, char **frame);

/* Send the entire payload and its CRLF terminator. */
int frame_write(int fd, const char *payload, size_t length);

#endif
