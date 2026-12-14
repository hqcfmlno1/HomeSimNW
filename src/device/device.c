#define _POSIX_C_SOURCE 200809L
#include "frame.h"
#include "server.h"

#include <arpa/inet.h>
#include <errno.h>
#include <openssl/crypto.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

typedef struct {
    int fd;
    Server *server;
} Connection;

/*
 * Xu ly tung thong diep tren mot ket noi TCP va giu trang thai xac thuc cua
 * phien.
 */
static void *serve_client(void *argument)            // trả về 1 con trỏ vì hàm pthread create yêu cầu 1 con trỏ hàm
{
    Connection connection = *(Connection *)argument;
    free(argument);                                                                                             //tại sao lại free arg ngay lập tức
    FrameReader reader;                                                                                         // tạo bộ đệm riêng cho từng client
    Session session = {0};
    char *request;
    frame_reader_init(&reader);
    reader.limit = 1024;                                                                                        // đặt lại giới hạn tối đa của buffer (để ít vì suy cho cùng message gửi từi client không nhiều đến thế)
    while (frame_read(&reader, connection.fd, &request) == 1) {
        Buffer reply = {0};                          // chuẩn bị bộ đệm rỗng để chứa response gửi lại cho client
        size_t length = strlen(request);
        pthread_mutex_lock(&connection.server->lock);
        handle_request(connection.server, &session, request, &reply);      // giả sử có 1 client bảo bật quạt, 1 client bảo tắt quạt nếu không có khoá thì sẽ cộng trùng thời gian hoạt động hoặc là ghi đè kết quả của nhau. Giả sử người dùng a muốn tắt trước b mấy tích tắc nhưng vì không có khoá nên có thể cuối cùng lại là tắt mà không phải bật theo người dùng b( mặc dù thứ tự đúng là tắt trước rồi bật sau)
        pthread_mutex_unlock(&connection.server->lock);
        OPENSSL_cleanse(request, length);            // ghi dữ liệu rác vào từ request với độ dài là length
        free(request);                               // bản chất free không xoá các dữ liệu trên vùng nhớ mà chỉ là đánh dấu là có thể dùng được, nếu có nội dung mới ghi vào các vùng nhớ đó thì ghi đè (trước đó nội dung muốn free vẫn tồn tại trên vùng nhớ)
        const char *message = reply.failed || !reply.data ? "500 STORAGE_FAILED" : reply.data;
        int result = frame_write(connection.fd, message, strlen(message));
        if (reply.data) {
            OPENSSL_cleanse(reply.data, reply.size);
            free(reply.data);
        }
        if (result < 0)
            break;
    }
    frame_reader_destroy(&reader);
    close(connection.fd);
    return NULL;
}

/*
 * Tao socket lang nghe TCP tren IP va cong cua thiet bi. Tra -1 neu khoi tao
 * that bai.
 */
static int listen_on(const char *ip, uint16_t port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);                                               // cấp phát endpoint cho giao tiếp sử dụng ipv4, tcp
    if (fd < 0)
        return -1;
    int reuse = 1;
    struct sockaddr_in address = { .sin_family = AF_INET, .sin_port = htons(port) };        // cấu trúc chuyên để lưu địa chỉ ipv4 và port
    if (inet_pton(AF_INET, ip, &address.sin_addr) != 1 ||
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) < 0 ||
        bind(fd, (struct sockaddr *)&address, sizeof(address)) < 0 || listen(fd, 32) < 0) {                 //32 là kích thước tối đa của hàng đợi, nếu có hơn 32 client kết nối cùng 1 thời điểm mà client chưa kịp gọi accept thì có thể bị từ chối (các client dư ra)
        close(fd);
        return -1;
    }
    return fd;
}

/*
 * Nap trang thai cua thiet bi, khoi dong luong hen gio va chap nhan ket noi
 * client.
 */
int main(int argc, char **argv)
{
    if (argc < 2 || argc > 5) {
        fprintf(stderr, "Cach dung: %s <device-id> [thu-muc-du-lieu [IP [port]]]\n", argv[0]);
        return EXIT_FAILURE;
    }
    Server server = { .lock = PTHREAD_MUTEX_INITIALIZER, .changed = PTHREAD_COND_INITIALIZER };
    const DeviceConfig *config = NULL;
    for (size_t i = 0; i < device_count; ++i)
        if (!strcmp(devices[i].id, argv[1]))
            config = &devices[i];
    if (!config) {
        fprintf(stderr, "Thiet bi khong ton tai: %s\n", argv[1]);
        return EXIT_FAILURE;
    }
    uint64_t port = DEVICE_PORT;
    if (argc == 5 && (!number(argv[4], &port) || port == 0 || port > UINT16_MAX)) {
        fputs("Cong TCP khong hop le.\n", stderr);
        return EXIT_FAILURE;
    }
    server.config = *config;
    server.config.port = (unsigned)port;
    if (argc >= 4)
        server.config.ip = argv[3];
    const char *directory = argc >= 3 ? argv[2] : ".";
    int length = snprintf(server.path, sizeof(server.path), "%s/%s.state", directory, config->id);
    char lock_path[4096];
    int lock_length = snprintf(lock_path, sizeof(lock_path), "%s.lock", server.path);
    if (length < 0 || (size_t)length >= sizeof(server.path) ||
        lock_length < 0 || (size_t)lock_length >= sizeof(lock_path)) {
        fputs("Duong dan du lieu qua dai.\n", stderr);
        return EXIT_FAILURE;
    }
    FILE *state_lock = fopen(lock_path, "a");
    if (!state_lock || flock(fileno(state_lock), LOCK_EX | LOCK_NB) < 0) {
        perror(lock_path);
        return EXIT_FAILURE;
    }
    int server_fd = listen_on(server.config.ip, (uint16_t)port);
    if (server_fd < 0) {
        perror("listen");
        return EXIT_FAILURE;
    }
    const char *password = getenv("HOMESIM_PASSWORD");
    if (!password)
        password = "HomeSim123";
    if (!valid_password(password) || !load_device(server.path, &server.data, &server.config, password)) {
        fprintf(stderr, "Khong the khoi tao du lieu %s.\n", server.path);
        return EXIT_FAILURE;
    }
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGINT);
    sigaddset(&signals, SIGTERM);
    if (pthread_sigmask(SIG_BLOCK, &signals, NULL) != 0) {
        fputs("Khong the khoi tao xu ly tin hieu.\n", stderr);
        return EXIT_FAILURE;
    }
    int shutdown_fd = signalfd(-1, &signals, SFD_CLOEXEC);
    if (shutdown_fd < 0) {
        perror("signalfd");
        return EXIT_FAILURE;
    }
    pthread_t worker;
    if (pthread_create(&worker, NULL, run_timers, &server) != 0) {
        fputs("Khong the khoi tao luong hen gio.\n", stderr);
        return EXIT_FAILURE;
    }
    printf("%s listening on %s:%u\n", config->id, server.config.ip, (unsigned)port);
    fflush(stdout);
    struct pollfd events[] = {{.fd = shutdown_fd, .events = POLLIN},
                              {.fd = server_fd, .events = POLLIN}};
    for (;;) {
        int ready = poll(events, 2, -1);
        if (ready < 0 && errno == EINTR)
            continue;
        if (ready < 0) {
            perror("poll");
            return EXIT_FAILURE;
        }
        if (events[0].revents & POLLIN)
            break;
        if (!(events[1].revents & POLLIN))
            return EXIT_FAILURE;
        int fd = accept(server_fd, NULL, NULL);
        if (fd < 0) {
            if (errno == EINTR)
                continue;
            perror("accept");
            return EXIT_FAILURE;
        }
        Connection *connection = malloc(sizeof(*connection));
        if (!connection) {
            close(fd);
            continue;
        }
        struct timeval timeout = { .tv_sec = 120 };
        int keepalive = 1;
        if (setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &keepalive, sizeof(keepalive)) < 0 ||
            setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) < 0) {
            close(fd);
            free(connection);
            continue;
        }
        *connection = (Connection){fd, &server};
        pthread_t thread;
        if (pthread_create(&thread, NULL, serve_client, connection) != 0) {
            close(fd);
            free(connection);
        } else {
            pthread_detach(thread);
        }
    }
    close(server_fd);
    close(shutdown_fd);
    pthread_mutex_lock(&server.lock);
    bool saved = account(&server.data, &server.config, now_ms()) &&
                 save_device(server.path, &server.data, server.config.type);
    if (!saved)
        fputs("Khong the luu trang thai khi thoat.\n", stderr);
    /* Exit with the lock held so no worker can change the final snapshot. */
    exit(saved ? EXIT_SUCCESS : EXIT_FAILURE);
}
