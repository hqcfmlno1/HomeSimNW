"use strict";

const $ = (id) => document.getElementById(id);
const icons = { LAMP: "◉", FAN: "≋", AIR_CONDITIONER: "❄" };
const clock = new Intl.DateTimeFormat("vi-VN", {
  timeZone: "Asia/Ho_Chi_Minh", hour: "2-digit", minute: "2-digit", second: "2-digit",
});
const localYear = new Intl.DateTimeFormat("en", { timeZone: "Asia/Ho_Chi_Minh", year: "numeric" });
const localDate = new Intl.DateTimeFormat("sv-SE", { timeZone: "Asia/Ho_Chi_Minh", dateStyle: "short" });
const devices = new Map();
const states = new Map();
const timers = new Map();
const stats = new Map();
const reachable = new Map();
const loginRequired = new Set();
const loginMessages = new Map();
const number = new Intl.NumberFormat("vi-VN", { maximumFractionDigits: 3 });
const rooms = JSON.parse(localStorage.getItem("homesim.rooms") || "[]");
const assignments = JSON.parse(localStorage.getItem("homesim.assignments") || "{}");
const labels = JSON.parse(localStorage.getItem("homesim.deviceLabels") || "{}");
let selected = null;
let busy = false;
let noticeTimeout;

function note(text) {
  $("notice").textContent = text;
  $("notice").hidden = false;
  clearTimeout(noticeTimeout);
  noticeTimeout = setTimeout(() => { $("notice").hidden = true; }, 4600);
}

async function api(path, payload) {
  const response = await fetch(path, payload === undefined ? {} : {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify(payload),
  });
  const data = await response.json();
  if (!response.ok) throw new Error(data.error || "Lỗi HTTP " + response.status);
  return data;
}

function text(tag, value, className) {
  const element = document.createElement(tag);
  element.textContent = value;
  if (className) element.className = className;
  return element;
}

function metric(id, value, className = "") {
  $(id).textContent = value;
  $(id).className = className;
}

function canResume(device) {
  return device?.hasToken && !loginRequired.has(device.id);
}

function resetPasswordForm() {
  $("change-password").reset();
  $("password-settings").open = false;
  $("password-error").hidden = true;
}

function render() {
  const device = devices.get(selected);
  const signedIn = Boolean(device?.authenticated);
  const resume = canResume(device);
  const entries = [...devices.values()];
  const room = $("room-filter").value;
  $("online-count").textContent = entries.filter((entry) => reachable.get(entry.id)).length + " tìm thấy";
  const focus = document.activeElement?.dataset.device;
  const buttons = entries.filter((entry) => !room || assignments[entry.id] === room).map((entry) => {
    const button = text("button", "", "device");
    button.type = "button";
    button.disabled = busy;
    button.dataset.device = entry.id;
    button.setAttribute("aria-current", String(entry.id === selected));
    const title = text("span", labels[entry.id] || entry.name);
    const available = reachable.get(entry.id);
    title.append(text("small", assignments[entry.id] || entry.id));
    button.append(text("span", icons[entry.kind], "icon"), title,
      text("span", "", available ? "dot online" : "dot"));
    button.title = available ? "Đã tìm thấy" : "Chưa tìm thấy";
    button.onclick = () => {
      if (selected !== entry.id) resetPasswordForm();
      selected = entry.id;
      $("password").value = "";
      $("device-room").value = assignments[selected] || "";
      $("device-label").value = labels[selected] || "";
      render();
      restoreSession();
    };
    return button;
  });
  $("devices").replaceChildren(...buttons);
  if (focus) buttons.find((button) => button.dataset.device === focus)?.focus();
  $("device-name").textContent = device ? labels[device.id] || device.name : "Chọn thiết bị";
  $("device-icon").textContent = device ? icons[device.kind] : "⌂";
  $("endpoint").textContent = device ? device.id + " · " + device.endpoint : "";
  $("scan").disabled = busy;
  $("exit-app").disabled = busy;
  $("auth-section").hidden = !device || signedIn;
  $("login").hidden = !device || signedIn || resume;
  const message = device && (resume && !signedIn
    ? (busy ? "Đang khôi phục phiên đăng nhập…" :
      "Quét lại thiết bị để khôi phục phiên khi thiết bị kết nối lại.")
    : loginMessages.get(device.id));
  $("auth-message").hidden = !message;
  $("auth-message").textContent = message || "";
  for (const id of ["device-features", "power-metric", "assign-room", "rename-device", "raw"]) {
    $(id).hidden = !signedIn;
  }
  for (const button of document.querySelectorAll(".sections button, #raw button, #assign-room button")) {
    button.disabled = busy || !device;
  }
  $("fan-controls").hidden = device?.kind !== "FAN";
  $("ac-controls").hidden = device?.kind !== "AIR_CONDITIONER";
  if (!device) return;
  const available = reachable.get(device.id);
  metric("connection-state", available ? "Đã tìm thấy" : "Chưa tìm thấy", available ? "good" : "bad");
  metric("session-state", device.connected
    ? (device.authenticated ? "Đã đăng nhập" : "Chưa đăng nhập")
    : "Chưa kết nối");
  metric("power-state", available ? (states.get(device.id) || "Chưa đọc") : "—");
  $("stats-result").hidden = !stats.has(device.id);
  $("stats-result").textContent = stats.get(device.id) || "";

  const list = timers.get(device.id) || [];
  $("timers").replaceChildren(...list.map((timer) => {
    const row = text("div", "", "timer");
    const cancel = text("button", "Hủy", "secondary");
    cancel.type = "button";
    cancel.disabled = busy;
    cancel.onclick = () => changeTimer("TIMER_CANCEL " + timer.id);
    row.append(text("span", (timer.action === "ON" ? "Bật" : "Tắt") + " lúc " + clock.format(timer.due)), cancel);
    return row;
  }));
}

function restoreSession() {
  const device = devices.get(selected);
  if (!device?.authenticated && canResume(device) && reachable.get(device.id)) {
    return run("token");
  }
}

function appendLog(id, request, response, error = false) {
  const log = $("log");
  log.querySelector(".empty")?.remove();
  const entry = text("article", "");
  entry.append(text("time", clock.format(new Date()) + " · " + id));
  if (request !== undefined) entry.append(text("pre", "› " + request, "request"));
  entry.append(text("pre", response, error ? "error" : ""));
  log.append(entry);
  if (log.children.length > 100) log.firstElementChild.remove();
  log.scrollTop = log.scrollHeight;
}

function activity(id, message, error = false) {
  const stream = $("activity");
  stream.querySelector(".empty")?.remove();
  const entry = text("article", "");
  entry.append(text("span", clock.format(new Date()) + " · " + id, "activity-time"),
               text("p", message, error ? "bad" : ""));
  stream.prepend(entry);
  if (stream.children.length > 24) stream.lastElementChild.remove();
}

function describeError(result, action) {
  const reason = result.reply.split("\n", 1)[0];
  const command = result.request.trim().split(/\s+/, 1)[0];
  switch (reason) {
    case "400 UNKNOWN_COMMAND":
      return "Thiết bị này không hỗ trợ lệnh đã gửi.";
    case "400 INVALID_SYNTAX":
      return "Lệnh sai cú pháp. Kiểm tra các tham số còn thiếu hoặc bị thừa.";
    case "401 UNAUTHORIZED":
      return action === "login" || command === "CONNECT_PASS"
        ? "Mật khẩu không đúng."
        : "Phiên đăng nhập đã hết hạn hoặc không còn hiệu lực. Vui lòng đăng nhập lại.";
    case "403 WRONG_PASSWORD":
      return "Mật khẩu hiện tại không đúng.";
    case "404 TIMER_NOT_FOUND":
      return "Lịch hẹn không còn trong danh sách chờ. Vui lòng xem lại danh sách.";
    case "409 DEVICE_OFF":
      return "Thiết bị đang tắt. Hãy bật trước khi điều chỉnh.";
    case "409 TIMER_LIMIT":
      return "Đã có 32 lịch hẹn đang chờ. Hãy hủy một lịch trước khi thêm.";
    case "422 INVALID_VALUE":
      return {
        CONNECT_PASS: action === "login"
          ? "Mật khẩu không hợp lệ. Dùng mật khẩu mặc định 1 hoặc mật khẩu 8–64 ký tự ASCII in được, không có khoảng trắng."
          : "Mã ứng dụng hoặc định dạng mật khẩu không hợp lệ.",
        CONNECT_TOKEN: "Thông tin xác thực không hợp lệ. Vui lòng đăng nhập lại.",
        CHANGE_PASSWORD: "Mật khẩu mới phải khác mật khẩu hiện tại và có 8–64 ký tự ASCII in được, không có khoảng trắng.",
        POWER: "Chọn bật hoặc tắt thiết bị.",
        SPEED: "Tốc độ quạt phải là số nguyên từ 1 đến 3.",
        MODE: "Chọn một trong ba chế độ COOL, HEAT hoặc DRY.",
        TEMPERATURE: "Nhiệt độ phải là số nguyên từ 18 đến 30 °C.",
        STATS: "Kỳ hoặc ngày thống kê không hợp lệ. Hãy chọn một mốc có thật và không nằm trong tương lai.",
        TIMER_ADD: "Chọn bật hoặc tắt và nhập số giây chờ từ 1 đến 4294967295.",
        TIMER_CANCEL: "Mã lịch hẹn không hợp lệ. Hãy chọn lịch từ danh sách chờ.",
      }[command] || "Thông tin đã nhập không hợp lệ. Vui lòng kiểm tra lại.";
    case "500 STORAGE_FAILED":
      return {
        STATS: "Thiết bị chưa đọc được thống kê. Vui lòng thử lại.",
        INFO: "Thiết bị chưa đọc được trạng thái. Vui lòng thử lại.",
        TIMERS: "Thiết bị chưa đọc được danh sách lịch. Vui lòng thử lại.",
        CHANGE_PASSWORD: "Thiết bị gặp lỗi khi đổi mật khẩu. Hãy kiểm tra lại phiên trước khi thử tiếp.",
        TIMER_ADD: "Thiết bị gặp lỗi khi thêm lịch. Hãy xem danh sách chờ trước khi thử lại.",
        TIMER_CANCEL: "Thiết bị gặp lỗi khi hủy lịch. Hãy xem danh sách chờ trước khi thử lại.",
      }[command] || "Thiết bị gặp lỗi khi đọc hoặc lưu dữ liệu. Vui lòng thử lại.";
    default:
      return "Thiết bị không xử lý được yêu cầu. Vui lòng thử lại.";
  }
}

function describeResult(result, action) {
  if (result.code >= 400) return describeError(result, action);
  if (result.reply.startsWith("200 TOKEN")) return "Đăng nhập thành công.";
  if (result.request.startsWith("CONNECT_TOKEN")) return "Đã kết nối lại bằng token.";
  if (result.reply.startsWith("200 INFO")) return "Đã cập nhật trạng thái thiết bị.";
  if (result.reply.startsWith("200 DEVICE")) return "Đã tìm thấy thiết bị.";
  if (result.reply.startsWith("200 STATS")) return "Đã tải thống kê.";
  if (result.reply.startsWith("200 COUNT ")) {
    return result.reply.startsWith("200 COUNT 0") ? "Không có lịch chờ." : "Đã tải các lịch chờ.";
  }
  if (result.reply.startsWith("200 TIMER ")) {
    return result.reply.includes(" CANCELLED ") ? "Đã hủy lịch." : "Đã thêm lịch.";
  }
  return "Thiết bị đã xác nhận thao tác.";
}

function updateFromReply(id, result) {
  const reply = result.reply;
  if (result.code !== 200) return;
  const stateLine = reply.split("\n").find((line) => line.startsWith("STATE "));
  if (stateLine) {
    const [, power, speed, mode, temp, watt] = stateLine.split(" ");
    const details = [power === "ON" ? "Bật" : "Tắt", watt + " W"];
    if (speed !== "NA") details.push("Tốc độ " + speed);
    if (mode !== "NA") details.push(mode + " " + temp + " °C");
    states.set(id, details.join(" · "));
  } else if (/^200 (POWER|SPEED|MODE|TEMP) /.test(reply)) {
    if (reply.startsWith("200 POWER ")) {
      states.set(id, reply.endsWith(" ON") ? "Bật" : "Tắt");
    } else {
      states.delete(id);
    }
  } else if (reply.startsWith("200 STATS ")) {
    const [, , duration, energy] = reply.split(" ");
    stats.set(id, number.format(Number(duration) / 3600000) + " giờ · " + number.format(Number(energy)) + " Wh");
  }

  if (reply.startsWith("200 COUNT ") || reply.startsWith("200 TIMER ")) {
    const list = reply.startsWith("200 COUNT ") ? [] : [...(timers.get(id) || [])];
    for (const line of reply.split("\n")) {
      const cleaned = line.replace(/^200 /, "");
      if (!cleaned.startsWith("TIMER ")) continue;
      const [, timerId, action, due, status] = cleaned.split(" ");
      const index = list.findIndex((timer) => timer.id === timerId);
      if (index >= 0) list.splice(index, 1);
      if (status === "PENDING") list.push({ id: timerId, action, due: Number(due) });
    }
    timers.set(id, list);
  }
}

async function run(action, data = {}) {
  const device = devices.get(selected);
  if (busy || !device || (action === "request" && !device.authenticated)) return;
  const id = selected;
  let focusLogin = false;
  let result;
  busy = true;
  render();
  try {
    result = await api("/api/device", { id, action, ...data });
    devices.set(id, result.device);
    if (result.transportError) {
      appendLog(id, result.request, "Mất kết nối với thiết bị.", true);
      activity(id, "Mất kết nối với thiết bị.", true);
      reachable.set(id, false);
      states.delete(id);
    } else {
      reachable.set(id, true);
      let message = describeResult(result, action);
      appendLog(id, result.request, result.code >= 400 ? message : result.reply, result.code >= 400);
      updateFromReply(id, result);
      if (result.code === 401 || (action === "token" && result.code === 422)) {
        loginRequired.add(id);
      } else if (result.reply === "200 PASSWORD_CHANGED") {
        loginRequired.add(id);
        resetPasswordForm();
        message = "Đã đổi mật khẩu. Vui lòng đăng nhập bằng mật khẩu mới.";
      }
      if (result.device.authenticated) {
        loginRequired.delete(id);
        loginMessages.delete(id);
      } else {
        loginMessages.set(id, message);
        focusLogin = !canResume(result.device);
      }
      activity(id, message, result.code >= 400);
    }
  } catch (error) {
    const message = "Ứng dụng chưa gửi được yêu cầu. Vui lòng thử lại.";
    note(message);
    appendLog(id, undefined, message, true);
    activity(id, message, true);
  } finally {
    busy = false;
    render();
    if (focusLogin) $("password").focus();
  }
  if (selected === id && result?.code === 200 && /^200 (POWER|SPEED|MODE|TEMP) /.test(result.reply)) {
    await run("request", { command: "INFO" });
  }
  return result;
}

async function changeTimer(command) {
  const id = selected;
  const result = await run("request", { command });
  if (selected === id && result?.device.authenticated && [200, 404, 409, 500].includes(result.code)) {
    await run("request", { command: "TIMERS" });
  }
}

async function exitApp() {
  if (busy) return;
  busy = true;
  render();
  try {
    const openDevices = (await api("/api/devices")).filter((device) => device.connected);
    const results = await Promise.allSettled(openDevices.map(async ({ id }) => {
      const result = await api("/api/device", { id, action: "disconnect" });
      devices.set(id, result.device);
    }));
    const failed = openDevices.filter((_device, index) => results[index].status === "rejected");
    if (failed.length) {
      note("Chưa đóng được kết nối của " + failed.map((device) => device.name).join(", ") + ". Thử thoát lại.");
      return;
    }
    deviceSessionReset();
    $("user-app").hidden = true;
    $("exit-screen").hidden = false;
    $("reopen-app").focus();
  } catch (error) {
    note("Chưa thoát được ứng dụng. " + error.message);
  } finally {
    busy = false;
    render();
  }
}

function deviceSessionReset() {
  for (const data of [devices, states, timers, stats, reachable, loginMessages]) data.clear();
  selected = null;
  $("password").value = "";
  $("command").value = "";
  resetPasswordForm();
  $("log").replaceChildren(text("p", "Chưa có request nào.", "empty"));
  $("activity").replaceChildren(text("p", "Chưa có thao tác nào.", "empty"));
}

async function scan() {
  if (busy) return;
  busy = true;
  render();
  try {
    const results = await api("/api/scan", {});
    const data = await api("/api/devices");
    for (const device of data) devices.set(device.id, device);
    if (!selected) {
      selected = data[0]?.id;
      $("device-room").value = assignments[selected] || "";
      $("device-label").value = labels[selected] || "";
    }
    for (const result of results) {
      const found = Boolean(result.reply?.startsWith("200 DEVICE "));
      reachable.set(result.id, found);
      appendLog(result.id, "DISCOVER", found ? result.reply : "Không nhận được phản hồi nhận diện từ thiết bị.", !found);
    }
    activity("Quét thiết bị", "Tìm thấy " + [...reachable.values()].filter(Boolean).length
      + "/" + results.length + " thiết bị.");
  } catch (error) {
    note(error.message);
  } finally {
    busy = false;
    render();
  }
  await restoreSession();
}
$("scan").onclick = scan;
$("exit-app").onclick = exitApp;
$("reopen-app").onclick = () => {
  $("exit-screen").hidden = true;
  $("user-app").hidden = false;
  scan();
};
$("login").onsubmit = (event) => {
  event.preventDefault();
  const password = $("password").value;
  if (/\s/.test(password)) {
    loginMessages.set(selected, "Mật khẩu không được chứa khoảng trắng.");
    render();
    return;
  }
  $("password").value = "";
  run("login", { password });
};
$("change-password").onsubmit = async (event) => {
  event.preventDefault();
  if (busy || !devices.get(selected)?.authenticated) return;
  const oldPassword = $("old-password").value;
  const newPassword = $("new-password").value;
  const error = $("password-error");
  error.hidden = true;
  if (!/^[!-~]+$/.test(oldPassword) || !/^[!-~]{8,64}$/.test(newPassword)) {
    error.textContent = "Mật khẩu dùng ký tự ASCII in được, không có khoảng trắng. Mật khẩu mới cần 8–64 ký tự.";
    error.hidden = false;
    return;
  }
  if (oldPassword === newPassword) {
    error.textContent = "Mật khẩu mới phải khác mật khẩu hiện tại.";
    error.hidden = false;
    return;
  }
  event.currentTarget.reset();
  const result = await run("request", { command: "CHANGE_PASSWORD " + oldPassword + " " + newPassword });
  if (result?.code >= 400 && result.device.authenticated) {
    error.textContent = describeError(result, "request");
    error.hidden = false;
  }
};
$("clear").onclick = () => {
  $("log").replaceChildren(text("p", "Chưa có request nào.", "empty"));
  $("activity").replaceChildren(text("p", "Chưa có thao tác nào.", "empty"));
};
$("raw").onsubmit = (event) => {
  event.preventDefault();
  run("request", { command: $("command").value });
};
for (const button of document.querySelectorAll("[data-request]")) {
  button.onclick = () => run("request", { command: button.dataset.request });
}
for (const form of document.querySelectorAll(".form-action")) {
  form.onsubmit = (event) => {
    event.preventDefault();
    const inputs = [...form.querySelectorAll("input, select")].map((input) => input.value.trim());
    const command = [form.dataset.command, ...inputs].join(" ");
    if (form.dataset.command === "TIMER_ADD") changeTimer(command);
    else run("request", { command });
  };
}
$("period").onchange = () => {
  const period = $("period").value;
  const date = localDate.format(new Date());
  $("date").value = period === "YEAR" ? localYear.format(new Date()) : date.slice(0, period === "DAY" ? 10 : 7);
};
$("period").onchange();

function roomOptions() {
  for (const [id, label] of [["room-filter", "Tất cả phòng"], ["device-room", "Chưa gán phòng"]]) {
    const select = $(id);
    const previous = select.value;
    select.replaceChildren(new Option(label, ""), ...rooms.map((room) => new Option(room, room)));
    select.value = previous;
  }
  const editor = $("room-to-edit");
  const previous = editor.value;
  editor.replaceChildren(...rooms.map((room) => new Option(room, room)));
  if (rooms.includes(previous)) editor.value = previous;
  $("new-room-name").value = editor.value;
  $("edit-room").hidden = rooms.length === 0;
  $("device-room").value = assignments[selected] || "";
}

function updateRoom(previous, name) {
  const index = rooms.indexOf(previous);
  if (index < 0) return;
  if (name) rooms[index] = name;
  else rooms.splice(index, 1);
  for (const id of Object.keys(assignments)) {
    if (assignments[id] !== previous) continue;
    if (name) assignments[id] = name;
    else delete assignments[id];
  }
  localStorage.setItem("homesim.rooms", JSON.stringify(rooms));
  localStorage.setItem("homesim.assignments", JSON.stringify(assignments));
  const filter = $("room-filter").value;
  roomOptions();
  $("room-filter").value = filter === previous ? name : filter;
  if (name) {
    $("room-to-edit").value = name;
    $("new-room-name").value = name;
  }
  render();
}

$("home-name").value = localStorage.getItem("homesim.homeName") || "Nhà của tôi";
$("home-title").textContent = $("home-name").value;
$("rename-home").onsubmit = (event) => {
  event.preventDefault();
  const name = $("home-name").value.trim();
  if (!name) return;
  localStorage.setItem("homesim.homeName", name);
  $("home-title").textContent = $("home-name").value = name;
  note("Đã đổi tên nhà.");
};
$("new-room").onsubmit = (event) => {
  event.preventDefault();
  const name = $("room-name").value.trim();
  if (!name) return;
  if (rooms.includes(name)) return note("Phòng này đã tồn tại.");
  rooms.push(name);
  localStorage.setItem("homesim.rooms", JSON.stringify(rooms));
  $("room-name").value = "";
  roomOptions();
  note("Đã tạo phòng " + name + ".");
};
$("room-to-edit").onchange = () => { $("new-room-name").value = $("room-to-edit").value; };
$("edit-room").onsubmit = (event) => {
  event.preventDefault();
  const previous = $("room-to-edit").value;
  const name = $("new-room-name").value.trim();
  if (!name || name === previous) return;
  if (rooms.includes(name)) return note("Phòng này đã tồn tại.");
  updateRoom(previous, name);
  note("Đã đổi tên phòng.");
};
$("delete-room").onclick = () => {
  const room = $("room-to-edit").value;
  if (!room) return;
  updateRoom(room, "");
  note("Đã xóa phòng " + room + ". Các thiết bị trong phòng đã được gỡ gán.");
};
$("room-filter").onchange = () => render();
$("assign-room").onsubmit = (event) => {
  event.preventDefault();
  if (!devices.get(selected)?.authenticated) return;
  const room = $("device-room").value;
  assignments[selected] = room;
  localStorage.setItem("homesim.assignments", JSON.stringify(assignments));
  note(room ? "Đã gán thiết bị vào " + room + "." : "Đã gỡ thiết bị khỏi phòng.");
  render();
};
$("rename-device").onsubmit = (event) => {
  event.preventDefault();
  if (!devices.get(selected)?.authenticated) return;
  const label = $("device-label").value.trim();
  if (label) labels[selected] = label;
  else delete labels[selected];
  localStorage.setItem("homesim.deviceLabels", JSON.stringify(labels));
  render();
  note(label ? "Đã lưu tên hiển thị." : "Đã khôi phục tên thiết bị gốc.");
};
roomOptions();
scan();
