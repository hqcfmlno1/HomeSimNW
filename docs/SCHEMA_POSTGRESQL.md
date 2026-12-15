# Schema PostgreSQL cho HOME SIM

Một database PostgreSQL lưu dữ liệu cho cả bảy thiết bị, phân tách theo `device_id`. Mỗi tiến trình thiết bị đọc và ghi dữ liệu của mình qua `libpq`. Client gửi lệnh TCP trực tiếp đến thiết bị theo [giao thức hiện tại](GIAO_THUC_KET_NOI_TRUC_TIEP.md). Nhà, phòng, tên hiển thị và token gốc tiếp tục lưu cục bộ trong `client.state`.

File thực thi [schema.sql](../sql/schema.sql) tạo các bảng và trigger `device_state_accounting`. Trigger cộng thời gian bật và điện năng của trạng thái cũ vào `daily_stats` khi cập nhật trạng thái, chia theo ngày UTC+07. Khi xem thống kê, server truy vấn dữ liệu đã lưu và cộng phần thời gian đang chạy chưa được hạch toán. Khi khởi tạo, server đọc hoặc tạo toàn bộ dữ liệu thiết bị trực tiếp trong PostgreSQL. Thư mục chạy lưu dữ liệu và tệp khóa của client cùng log tiến trình demo.

## Bảng và khóa

| Bảng | Khóa chính | Dữ liệu |
|---|---|---|
| `devices` | `device_id` | Loại, tên sản phẩm, địa chỉ IPv4 để lắng nghe, cổng TCP, ba mức công suất theo thứ tự quy ước |
| `device_state` | `device_id` | Bật/tắt, tốc độ quạt hoặc chế độ và nhiệt độ điều hòa, mốc đã hạch toán |
| `credentials` | `device_id` | Thuật toán, số vòng lặp, salt và hash mật khẩu |
| `tokens` | `(device_id, app_id)` | Hash SHA-256 của token hiện hành và hạn sử dụng |
| `daily_stats` | `(device_id, local_day)` | Tổng thời gian bật và điện năng đã hạch toán theo ngày UTC+07 |
| `timers` | `(device_id, timer_id)` | Lịch đang chờ hoặc đang được thực thi, cùng app tạo, hành động, thời gian chờ và giờ thực hiện |
| `logs` | `(device_id, log_id)` | Mốc giờ, sự kiện, tác nhân, chi tiết và ID lịch nếu có |

`device_state` lưu tối đa một dòng trạng thái hiện tại cho mỗi thiết bị vì `device_id` là khóa chính. Khi trạng thái thay đổi, server cập nhật dòng đó; `logs` lưu sự kiện và `daily_stats` lưu số liệu thống kê theo ngày.

`timers` chỉ giữ lịch `PENDING` (đang chờ) hoặc `RUNNING` (đang thực thi). Thiết bị sinh `timer_id` khi tạo lịch. Khi thực hiện thành công, hủy hoặc xác định lịch đã bị bỏ lỡ, thiết bị ghi sự kiện tương ứng vào `logs` và xóa dòng lịch trong cùng transaction. Lệnh `TIMERS` trả các lịch `PENDING`. Với lịch `RUNNING`, thiết bị từ chối yêu cầu hủy vì lịch đã bắt đầu thực hiện.

`watts_1` là công suất của đèn. Với quạt, ba cột ứng với tốc độ 1, 2, 3. Với điều hòa, thứ tự là `COOL`, `HEAT`, `DRY`. Khi tắt, công suất hiện tại bằng 0. Các cột `_ms` giữ cùng đơn vị với code C hiện tại. `energy_w_ms` là tích của công suất W và thời gian ms. Chia cho `3600000.0` để trả Wh.

## Định nghĩa bảng

```sql
CREATE TABLE devices (
    device_id text PRIMARY KEY CHECK (device_id ~ '^[A-Za-z0-9_-]{1,64}$'),
    device_type text NOT NULL CHECK (device_type IN ('LAMP', 'FAN', 'AIR_CONDITIONER')),
    product_name text NOT NULL CHECK (octet_length(product_name) BETWEEN 1 AND 384),
    bind_ip inet NOT NULL CHECK (family(bind_ip) = 4 AND masklen(bind_ip) = 32),
    tcp_port integer NOT NULL DEFAULT 45001 CHECK (tcp_port BETWEEN 1 AND 65535),
    watts_1 integer NOT NULL CHECK (watts_1 > 0),
    watts_2 integer CHECK (watts_2 > 0),
    watts_3 integer CHECK (watts_3 > 0),
    CHECK (
        (device_type = 'LAMP' AND watts_2 IS NULL AND watts_3 IS NULL) OR
        (device_type <> 'LAMP' AND watts_2 IS NOT NULL AND watts_3 IS NOT NULL)
    )
);

CREATE TABLE device_state (
    device_id text PRIMARY KEY REFERENCES devices (device_id),
    power_on boolean NOT NULL DEFAULT false,
    speed smallint CHECK (speed BETWEEN 1 AND 3),
    ac_mode text CHECK (ac_mode IN ('COOL', 'HEAT', 'DRY')),
    temperature_c smallint CHECK (temperature_c BETWEEN 18 AND 30),
    accounted_at_ms bigint NOT NULL CHECK (accounted_at_ms >= 0),
    CHECK ((ac_mode IS NULL) = (temperature_c IS NULL)),
    CHECK (speed IS NULL OR ac_mode IS NULL)
);

CREATE TABLE credentials (
    device_id text PRIMARY KEY REFERENCES devices (device_id),
    algorithm text NOT NULL CHECK (algorithm = 'PBKDF2_HMAC_SHA256'),
    iterations integer NOT NULL CHECK (iterations > 0),
    salt bytea NOT NULL CHECK (octet_length(salt) = 16),
    password_hash bytea NOT NULL CHECK (octet_length(password_hash) = 32)
);

CREATE TABLE tokens (
    device_id text NOT NULL REFERENCES devices (device_id),
    app_id uuid NOT NULL,
    token_hash bytea NOT NULL CHECK (octet_length(token_hash) = 32),
    expires_at_ms bigint NOT NULL CHECK (expires_at_ms >= 0),
    PRIMARY KEY (device_id, app_id)
);

CREATE TABLE daily_stats (
    device_id text NOT NULL REFERENCES devices (device_id),
    local_day date NOT NULL,
    on_time_ms bigint NOT NULL CHECK (on_time_ms >= 0),
    energy_w_ms bigint NOT NULL CHECK (energy_w_ms >= 0),
    PRIMARY KEY (device_id, local_day)
);

CREATE TABLE timers (
    device_id text NOT NULL REFERENCES devices (device_id),
    timer_id uuid NOT NULL,
    creator_app_id uuid NOT NULL,
    action_on boolean NOT NULL,
    delay_s bigint NOT NULL CHECK (delay_s BETWEEN 1 AND 4294967295),
    execute_at_ms bigint NOT NULL CHECK (execute_at_ms >= 0),
    status text NOT NULL CHECK (status IN ('PENDING', 'RUNNING')),
    PRIMARY KEY (device_id, timer_id)
);

CREATE INDEX timers_pending_due
    ON timers (device_id, execute_at_ms) WHERE status = 'PENDING';

CREATE TABLE logs (
    device_id text NOT NULL REFERENCES devices (device_id),
    log_id bigint NOT NULL CHECK (log_id > 0),
    time_ms bigint NOT NULL CHECK (time_ms >= 0),
    event text NOT NULL CHECK (event IN (
        'STATE_CHANGED', 'PASSWORD_CHANGED', 'TIMER_ADDED',
        'TIMER_CANCELLED', 'TIMER_EXECUTED', 'TIMER_MISSED'
    )),
    actor_app_id uuid,
    timer_id uuid,
    detail text NOT NULL DEFAULT '',
    CHECK ((actor_app_id IS NULL) = (event IN ('TIMER_EXECUTED', 'TIMER_MISSED'))),
    CHECK ((timer_id IS NOT NULL) = (event IN (
        'TIMER_ADDED', 'TIMER_CANCELLED', 'TIMER_EXECUTED', 'TIMER_MISSED'
    ))),
    PRIMARY KEY (device_id, log_id)
);

CREATE UNIQUE INDEX logs_executed_timer
    ON logs (device_id, timer_id) WHERE event = 'TIMER_EXECUTED';
```

Khởi tạo `devices` từ cấu hình bảy thiết bị hiện tại. Khi tạo dòng `device_state`, server đặt mặc định `OFF`, tốc độ 1 cho quạt, `COOL` và 24 độ C cho điều hòa. Server kiểm tra các cột trạng thái phù hợp với `device_type` trước khi ghi. `logs.actor_app_id` là `NULL` cho sự kiện `SYSTEM`. Server đổi lại thành `SYSTEM` khi trả TCP. `logs.timer_id` vẫn tồn tại sau khi dòng tương ứng trong `timers` đã được xóa.

## Trigger thống kê

`device_state_accounting` chạy trước khi cập nhật trạng thái hoặc mốc hạch toán của thiết bị. Hàm `account_device_state()` tính thời gian bật và điện năng theo trạng thái cũ, sau đó cộng vào `daily_stats` theo từng ngày UTC+07 trong cùng transaction. Khi khởi động lại, server tạm bật `homesim.skip_accounting` để không tính khoảng thời gian tiến trình thiết bị đã dừng.

```sql
-- Hạch toán khoảng thời gian chạy theo trạng thái cũ, chia theo ngày UTC+07.
CREATE OR REPLACE FUNCTION account_device_state() RETURNS trigger AS $$
DECLARE
    cursor_ms bigint := OLD.accounted_at_ms;
    end_ms bigint := NEW.accounted_at_ms;
    next_day_ms bigint;
    until_ms bigint;
    elapsed_ms bigint;
    local_day_value date;
    watts integer;
    cfg devices%ROWTYPE;
BEGIN
    IF current_setting('homesim.skip_accounting', true) = 'on' THEN
        RETURN NEW;
    END IF;
    IF end_ms < cursor_ms THEN
        RAISE EXCEPTION 'accounting time must not go backwards';
    END IF;
    IF NOT OLD.power_on OR end_ms = cursor_ms THEN
        RETURN NEW;
    END IF;
    SELECT * INTO STRICT cfg FROM devices WHERE device_id = OLD.device_id;
    watts := CASE cfg.device_type
        WHEN 'LAMP' THEN cfg.watts_1
        WHEN 'FAN' THEN CASE OLD.speed WHEN 1 THEN cfg.watts_1 WHEN 2 THEN cfg.watts_2 ELSE cfg.watts_3 END
        ELSE CASE OLD.ac_mode WHEN 'COOL' THEN cfg.watts_1 WHEN 'HEAT' THEN cfg.watts_2 ELSE cfg.watts_3 END
    END;
    WHILE cursor_ms < end_ms LOOP
        local_day_value := (to_timestamp(cursor_ms / 1000.0) AT TIME ZONE 'UTC' + interval '7 hours')::date;
        next_day_ms := (((cursor_ms + 25200000) / 86400000) + 1) * 86400000 - 25200000;
        until_ms := least(end_ms, next_day_ms);
        elapsed_ms := until_ms - cursor_ms;
        INSERT INTO daily_stats (device_id, local_day, on_time_ms, energy_w_ms)
        VALUES (OLD.device_id, local_day_value, elapsed_ms, elapsed_ms * watts)
        ON CONFLICT (device_id, local_day) DO UPDATE
        SET on_time_ms = daily_stats.on_time_ms + EXCLUDED.on_time_ms,
            energy_w_ms = daily_stats.energy_w_ms + EXCLUDED.energy_w_ms;
        cursor_ms := until_ms;
    END LOOP;
    RETURN NEW;
END;
$$ LANGUAGE plpgsql;

CREATE TRIGGER device_state_accounting
BEFORE UPDATE OF power_on, speed, ac_mode, temperature_c, accounted_at_ms
ON device_state FOR EACH ROW EXECUTE FUNCTION account_device_state();
```
