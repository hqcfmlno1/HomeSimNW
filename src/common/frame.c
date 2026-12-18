#include "frame.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

/* Khoi tao bo dem doc thong diep cho mot ket noi TCP. */
void frame_reader_init(FrameReader *reader)
{
    reader->data = NULL;
    reader->length = 0;
    reader->capacity = 0;
    reader->limit = SIZE_MAX - 2;                             // độ dài không tính clrf
}

/* Giai phong bo dem nhan va dat lai trang thai ban dau cua bo doc. */
void frame_reader_destroy(FrameReader *reader)
{
    free(reader->data);
    frame_reader_init(reader);
}

/* Doc mot thong diep den CRLF va giu lai byte du cho lan doc tiep theo. */

/* Tra ve: 1 neu doc duoc thong diep, 0 neu dong ket noi sach (EOF),
 -1 neu loi he thong/bo nho, -2 neu loi giao thuc/du lieu khong hop le.
 logic là kiểm tra xem trong buffer hiện tại có clrf không nếu có nhưng quá limit thì lỗi, nếu có và thoả mãn thì return 1, nếu chưa có thì kiếm tra xem đã quá giới hạn chưa,
 nếu chưa quá giới hạn thì tiếp tục nhận cho đến khi = capacity, nếu = capacity vẫn chưa thấy clrf thì tăng capacity
 */
int frame_read(FrameReader *reader, int fd, char **frame )   // tại sao frame phải dùng 2 con trỏ
/*
bản chất frame phải dùng 2 con trỏ là vì sau này ta sẽ sử dụng char * để lưu trữ các tin nhắn
giả sử có char *msg = "abc", lúc này msg nằm ở ô nhớ x và có giá trị là địa chỉ của mảng "abc"
nếu đơn thuần sử dụng frame_read(..., *frame) và truyền frame_read(...,msg) thì frame sẽ là 1 bản sao về giá trị của msg
lúc này frame cũng có giá trị là địa chỉ của a, địa chỉ là y. Nếu malloc tạo ra result rồi gán frame = result thì giá trị của frame thay đổi nhưng địa chỉ vẫn là y, khác x
nên msg không thay đổi gì
*/
{
    *frame = NULL;
    size_t i = 1;
    for (;;) {
        for (; i < reader->length; i++) {                                                 // tìm dấu clrf nếu có trong frame nhận được
            if (reader->data[i - 1] == '\r' && reader->data[i] == '\n') {
                size_t length = i - 1;
                if (length > reader->limit || memchr(reader->data, '\0', length))         // khi nào thì độ dài vượt quá được giới hạn???nếu độ dài vượt quá giới hạn hoặc là chứa nul thì return -2 , memchr dùng để  lấy ra vị trí đầu tiên từ con trỏ được truyền vào với, số lượng byte được quét
                    return -2;
                char *result = malloc(length + 1);                                        // cấp phát chuỗi kết quả và bỏ qua clrf
                if (result == NULL)                                                       // nếu cấp phát thất bại
                    return -1;
                memcpy(result, reader->data, length);                                     // sao chép 1 khối dữ liệu có kích thước là length byte từ vùng nhớ này sang vùng nhớ khác
                result[length] = '\0';
                size_t remaining = reader->length - i - 1;                                // số lượng byte thông tin còn lại trong buffer đằng sau clrf
                memmove(reader->data, reader->data + i + 1, remaining);                   // dồn phần phía sau \n lên đầu buffer (trong lab cũ là tăng con trỏ data đến sau \n)
                reader->length = remaining;
                *frame = result;
                return 1;
            }
        }

        if (reader->length >= reader->limit + 2)                                           // nếu duyệt xong buffer rồi mà vẫn không thấy clrf, kiểm tra xem bộ đệm có đầy không
            return -2;                                                                     // ví dụ trường hợp limit=4, nhận được 4 đầu và \r, chưa có \n, thế thì nếu length là limit+1 thì vẫn hợp lệ
        if (reader->capacity == reader->length) {                                          // code đã luôn đảm bảo là capacity>=length
            size_t capacity = reader->capacity == 0 ? 4096 : reader->capacity;
            if (capacity <= (reader->limit + 2) / 2)
                capacity *= 2;
            else
                capacity = reader->limit + 2;
            char *buffer = realloc(reader->data, capacity);
            if (buffer == NULL)
                return -1;
            reader->data = buffer;
            reader->capacity = capacity;
        }

        ssize_t received = recv(fd, reader->data + reader->length,
                                reader->capacity - reader->length, 0);
        if (received == 0)
            return reader->length == 0 ? 0 : -2;                                            // nếu length = 0 đồng nghĩa với trước đó sau clrf không còn nội dung gì (remaining = 0)
        if (received < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        reader->length += (size_t)received;
    }
}

/* Gui het so byte yeu cau, xu ly truong hop send chi gui duoc mot phan. */
static int send_all(int fd, const char *data, size_t length)
{
    while (length > 0) {
        ssize_t sent = send(fd, data, length, MSG_NOSIGNAL);
        if (sent < 0 && errno == EINTR)                                                     // nếu lời gọi hệ thống bị ngắt quãng
            continue;
        if (sent <= 0)                                                                      // ngăn vòng lặp, đề phòng trường hợp do lỗi gì đó mà liên tục trả về sent = 0 khi đó length không giảm dẫn đến lặp vô hạn
            return -1;
        data += sent;
        length -= (size_t)sent;
    }
    return 0;
}

/* Gui phan noi dung cua thong diep TCP, sau do gui cap CRLF ket thuc. */
int frame_write(int fd, const char *payload, size_t length)                                 // đóng gói và gửi trọn vẹn 1 thông điệp qua tcp
{
    if (send_all(fd, payload, length) < 0)
        return -1;
    return send_all(fd, "\r\n", 2);                                                         // nếu concat và gửi trong cùng 1 frame thì lại mất thêm mấy byte bộ nhớ và phải malloc rồi memcpy, nch là giảm theo tác trung gian
}
