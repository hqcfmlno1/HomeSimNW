# HOME SIM — Schema client và thiết bị

> Tài liệu này mô tả bản thiết kế và định dạng tệp cũ, được giữ để tham khảo và nhập dữ liệu cũ. Bản hiện tại lưu dữ liệu thiết bị trong [PostgreSQL](SCHEMA_POSTGRESQL.md), dùng `client.state` cho dữ liệu client và áp dụng [giao thức mới](GIAO_THUC_KET_NOI_TRUC_TIEP.md). Các tên tệp server, trạng thái phiên và lệnh cũ bên dưới không mô tả bản đang chạy.

Các kiểu C11 bên dưới mô tả dữ liệu trong chương trình. Khi ghi file, xuất từng trường thành văn bản. Giao tiếp TCP theo [Giao thức kết nối trực tiếp](GIAO_THUC_KET_NOI_TRUC_TIEP.md).

## Tệp dữ liệu của bản CLI

Các bảng bên dưới mô tả mô hình thiết kế. Bản CLI dùng hai loại tệp văn bản, được thay nguyên tử sau khi ghi xong.

| Tệp | Bản ghi đang dùng |
|---|---|
| `data/client.state` | `APP <app_id>`, `HOUSE <name>`, `ROOM <room_id> <name>`, `DEVICE <device_id> <room_id> <display_name>`, `TOKEN <device_id> <token> <expires_at_ms>` |
| `data/<device_id>.state` | `CREDENTIAL <algorithm> <salt_hex> <hash_hex>`, `STATE <0/1> <accounted_at_ms> [speed]` cho quạt hoặc thêm `[mode temperature]` cho điều hòa, `TOKEN <app_id> <token_hash> <expires_at_ms>`, `TIMER <timer_id> <0/1> <delay_s> <execute_at_ms> <status> <creator_app_id>`, `DAILY_STATS <day_start_ms> <on_time_ms> <energy_w_ms>`, `LOG <time_ms> <event> <actor> <detail>` |

Nhật ký nằm cùng tệp trạng thái của thiết bị để một lần ghi có thể lưu cả kết quả chạy lịch và việc xóa lịch. ID của log là số thứ tự bản ghi `LOG` trong tệp. `mode` lưu theo thứ tự `COOL`, `HEAT`, `DRY` tương ứng `0`–`2`. Lịch dùng `0`–`2` theo thứ tự `PENDING`, `CANCELLED`, `MISSED`. Các giá trị này được đổi sang tên khi gửi qua TCP. Cấu hình của bảy thiết bị demo nằm trong `src/device/model.c`. Client nhận mạng quét và cổng từ tham số dòng lệnh.

Trạng thái server trong `src/device/model.h` gồm ba kiểu riêng `LampState`, `FanState`, `AcState`. Một tiến trình chọn kiểu theo cấu hình của mình. Session, token và các kiểu dữ liệu dùng chung có định nghĩa chung trong mã nguồn, còn bộ nhớ và tệp dữ liệu thuộc từng tiến trình.

## Kiểu dùng chung

```c
#include <stddef.h>
#include <stdint.h>
#include <pthread.h>

typedef enum { LAMP, FAN, AIR_CONDITIONER } DeviceType;
typedef enum { POWER_OFF, POWER_ON } Power;
typedef enum { MODE_NONE, COOL, HEAT, DRY } AcMode;

typedef struct {
    char id[65];
    DeviceType type;
    char name[385];
} DeviceInfo;

typedef struct {
    Power power;
    int speed;
    AcMode mode;
    int temperature_c;
} DeviceState;
```

Trong RAM, dùng `0` và `MODE_NONE` cho trường số hoặc chế độ không áp dụng. Khi xuất `STATE`, ghi `NA` cho các trường đó. Công suất hiện tại tính từ `DeviceState` và cấu hình công suất của thiết bị. Mảng tên giữ tối đa 384 byte UTF-8 và ký tự kết thúc chuỗi.

## Client

```c
typedef struct {
    int id;
    char name[385];
} Room;

typedef struct {
    DeviceInfo info;
    int room_id;                 /* 0 means unassigned. */
    char display_name[385];      /* Empty means use info.name. */
    char ipv4[16];              /* Empty until discovery. */
    int socket_fd;              /* -1 means disconnected. */
    char token[65];
    int64_t token_expires_at_ms;
} ClientDevice;

typedef struct {
    char app_id[37];
    char scan_network_ipv4[16];  /* Network address for the configured /24. */
    uint16_t device_port;
    char house_name[385];
    Room *rooms;
    size_t room_count;
    ClientDevice *devices;
    size_t device_count;
} ClientApp;
```

| File hoặc nơi giữ | Bản ghi và khóa | Nội dung và lúc cập nhật |
|---|---|---|
| `config.txt` | `APP`, `SCAN` | Một `app_id` cho bản cài client, địa chỉ mạng `/24` và cổng chung. Ghi khi khởi tạo hoặc đổi cấu hình quét |
| `home.txt` | `HOUSE`, `ROOM` theo `room_id`, `DEVICE` theo `device_id` | Một tên nhà, danh sách phòng và liên kết thiết bị đến phòng. Ghi khi đổi tên, thêm/xóa phòng, thêm/gỡ/chuyển thiết bị. Tên hiển thị riêng có thể để trống để dùng tên từ thiết bị |
| `tokens.txt` | `TOKEN` theo `device_id` | Token gốc và hạn theo từng thiết bị. Ghi khi nhận token, xóa token vừa dùng nếu nhận `403`, `405` hoặc `PASSWORD_CHANGED`. File đi cùng cấu hình `app_id` của bản cài |
| RAM | `ClientApp`, các kết nối | IP mới nhất theo `device_id`, socket, dữ liệu từ `GET INFO`/`GET STATE` và tiến độ gửi/nhận. Mật khẩu nhập chỉ giữ tạm trong lúc thực hiện yêu cầu |

Sau khi đọc file, client có thể lập sẵn một mục theo ID cho thiết bị đã gán phòng hoặc đã có token. Khi quét thấy ID đó, client điền `info.type`, `info.name` và `ipv4`. Thiết bị chưa tìm lại được vẫn xuất hiện trong phòng và có thể được đánh dấu chưa tìm thấy. Đổi IP cập nhật mục cũ theo ID.

```text
config.txt
APP <app_id>
SCAN <network_ipv4> <port>

home.txt
HOUSE <name>
ROOM <room_id> <name>
DEVICE <room_id> <device_id> <display_name_or_~>

tokens.txt
TOKEN <device_id> <token> <expires_at_ms>
```

## Server của từng thiết bị

```c
typedef struct {
    int lamp_w;
    int speed_w[3];             /* Indices 0-2 are speeds 1-3. */
    int cool_w;
    int heat_w;
    int dry_w;
} PowerProfile;

typedef struct {
    char app_id[37];
    char hash[65];              /* SHA-256 digest encoded as hex. */
    int64_t expires_at_ms;
} TokenRecord;

typedef struct {
    char date[11];
    uint64_t on_time_ms;
    uint64_t energy_w_ms;
} DailyStats;

typedef enum { PENDING, CANCELLED, MISSED } TimerStatus;

typedef struct {
    char id[37];
    char creator_app_id[37];
    Power action;
    uint32_t delay_s;
    int64_t execute_at_ms;
    TimerStatus status;
} DeviceTimer;

typedef struct {
    uint64_t id;
    int64_t time_ms;
    char event[32];
    char actor[37];              /* app_id or SYSTEM. */
    char detail[257];
} LogEntry;

typedef struct {
    DeviceInfo info;
    PowerProfile power_profile;
    char bind_ipv4[16];
    uint16_t port;
} DeviceConfig;

typedef struct {
    DeviceConfig config;
    DeviceState state;
    int64_t accounted_at_ms;
    char password_verifier[256];
    TokenRecord *tokens;
    size_t token_count;
    DailyStats *days;
    size_t day_count;
    DeviceTimer *timers;
    size_t timer_count;
    uint64_t next_log_id;
    pthread_mutex_t lock;
} DeviceServer;

typedef enum {
    PUBLIC, WAIT_PASSWORD, AUTHENTICATED,
    WAIT_OLD_PASSWORD, WAIT_NEW_PASSWORD
} SessionStage;

typedef struct {
    int socket_fd;
    SessionStage stage;
    char app_id[37];
    char token_hash[65];
} ClientSession;
```

`ClientSession` sống theo TCP và chỉ giữ trong RAM. Giai đoạn `WAIT_PASSWORD` giữ `app_id` từ lệnh `CONNECT`. Khi xác thực, thiết bị điền `token_hash` để tra lại quyền trước mỗi request cần quyền. Bộ đệm nhận và dữ liệu còn dư sau CRLF thuộc luồng xử lý socket. Cùng một `app_id` có thể có nhiều session.

| File hoặc nơi giữ | Bản ghi và khóa | Nội dung và lúc cập nhật |
|---|---|---|
| `device.txt` | `DEVICE`, `LISTEN`, `POWER` | Một ID cố định, tên, loại, IP bind, cổng và mức công suất. Cấu hình khi tạo tiến trình thiết bị |
| `server_state.txt` | `CREDENTIAL`, `STATE` | Bộ kiểm chứng mật khẩu có thuật toán, tham số, salt và hash. Trạng thái gồm ON/OFF, các giá trị đặt và mốc `accounted_at_ms`. Ghi khi đổi mật khẩu, thay đổi trạng thái hoặc chốt thống kê để lưu |
| `server_state.txt` | `TOKEN` theo `app_id` | Hash và hạn của token hiện hành cho app. Cấp token mới thay bản ghi cùng app. Đổi mật khẩu xóa toàn bộ bản ghi token cùng lúc lưu bộ kiểm chứng mới |
| `server_state.txt` | `DAILY_STATS` theo ngày | Thời gian bật và điện năng đã tính cho từng ngày UTC+07:00. Tổng tháng/năm tính từ các ngày tương ứng |
| `server_state.txt` | `TIMER` theo `timer_id` | App tạo, hành động, số giây chờ ban đầu, giờ thực hiện và trạng thái. Xóa bản ghi khi lịch đã chạy và log thực thi đã được lưu. Giữ các bản ghi `CANCELLED` và `MISSED` để nhận diện yêu cầu gửi lại |
| `logs.txt` | `LOG` theo `log_id` | Mốc thời gian, sự kiện, app tạo lệnh hoặc `SYSTEM` và chi tiết. Với `TIMER_EXECUTED`, trường `detail` chứa UUID của lịch để tra lại khi cần và tránh tạo lại lịch đã chạy. Khởi động lại lấy ID lớn nhất trong file rồi cộng 1 |
| RAM | `DeviceServer`, `ClientSession` | Bản dữ liệu đang dùng, socket, bộ đệm, luồng và mutex. Mỗi tiến trình có thư mục riêng khi demo chung máy |

```text
device.txt
DEVICE <device_id> <type> <name>
LISTEN <bind_ipv4> <port>
POWER <lamp_w>

server_state.txt
CREDENTIAL <password_verifier>
STATE <ON/OFF> <speed/NA> <mode/NA> <temperature_c/NA> <accounted_at_ms>
TOKEN <app_id> <token_hash_hex> <expires_at_ms>
DAILY_STATS <date> <on_time_ms> <energy_w_ms>
TIMER <timer_id> <ON/OFF> <delay_s> <execute_at_ms> <status> <creator_app_id>

logs.txt
LOG <log_id> <time_ms> <event> <actor> <detail>
```

Mỗi bản ghi trên một dòng. Tên và chi tiết log dùng cùng quy ước UTF-8 percent-encoding với giao thức. Dòng `POWER` có một mức cho đèn như mẫu, ba mức theo tốc độ `1`, `2`, `3` cho quạt, hoặc ba mức theo `COOL`, `HEAT`, `DRY` cho điều hòa. Mọi mức là số nguyên W. Mỗi thư mục thuộc về đúng một thiết bị, nên dùng ID của `device.txt` để nhận diện các bản ghi trạng thái, token, lịch và log trong thư mục đó.

`accounted_at_ms` là mốc gần nhất đã cộng vào thống kê. Trước khi đổi trạng thái, cộng phần từ mốc này đến hiện tại theo công suất cũ rồi cập nhật mốc. Tính điện năng bằng `power_w * elapsed_ms` và lưu theo đơn vị W·ms để giữ số nguyên. Khi trả response, dùng `energy_wh = energy_w_ms / 3600000.0`. Khi restart, phục hồi trạng thái và thống kê đã lưu rồi lấy giờ khởi động làm mốc mới. Khoảng thời gian chạy chưa ghi xuống file trước khi tiến trình dừng đột ngột có thể bị mất.

Khi đổi mật khẩu, kiểm tra token, thay bộ kiểm chứng và xóa các token trong cùng vùng khóa. Ghi bộ kiểm chứng mới và tập token mới trong cùng lần thay file trạng thái. Một session đang chờ `NEW_PASS` sẽ gặp `405 TOKEN_INVALID` nếu session khác đã đổi mật khẩu trước nó.
