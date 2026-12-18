"use strict";

const $ = (id) => document.getElementById(id);
const icons = { LAMP: "◉", FAN: "≋", AIR_CONDITIONER: "❄" };
const time = new Intl.DateTimeFormat("vi-VN", {
  timeZone: "Asia/Ho_Chi_Minh", hour: "2-digit", minute: "2-digit", second: "2-digit",
});
const pendingActions = new Set();
const lastStatus = new Map();
const rows = new Map();
let polling = false;

function node(tag, content = "", className = "") {
  const element = document.createElement(tag);
  element.textContent = content;
  element.className = className;
  return element;
}

function event(id, message, error = false) {
  const list = $("monitor-events");
  list.querySelector(".empty")?.remove();
  const entry = node("article");
  entry.append(node("span", time.format(Date.now()) + " · " + id, "activity-time"),
    node("p", message, error ? "bad" : ""));
  list.prepend(entry);
  if (list.children.length > 24) list.lastElementChild.remove();
}

function makeRow(device) {
  const row = node("tr");
  const name = node("th");
  name.scope = "row";
  const identity = node("div", "", "identity");
  const icon = node("span", icons[device.kind], "icon");
  icon.setAttribute("aria-hidden", "true");
  const detail = node("div");
  detail.append(node("strong", device.name),
    node("small", device.id + " · " + device.endpoint, "mono"));
  identity.append(icon, detail);
  name.append(identity);
  row.append(name);
  for (let index = 0; index < 6; index++) row.append(node("td"));
  const action = node("button");
  action.type = "button";
  row.cells[6].append(action);
  action.onclick = () => control(device.id, action.dataset.action);
  $("monitor-devices").append(row);
  rows.set(device.id, row);
  return row;
}

function setRow(device) {
  const row = rows.get(device.id) || makeRow(device);
  const { reading, online } = device;
  row.classList.toggle("offline", !online);
  row.cells[1].replaceChildren(node("span", online ? "Đang chạy" : "Đã dừng",
    online ? "health running" : "health stopped"));
  row.cells[2].textContent = reading ? (reading.power_on ? "Bật" : "Tắt") : "—";
  row.cells[3].textContent = reading ? reading.watts + " W" : "—";
  row.cells[4].textContent = reading?.speed ? "Tốc độ " + reading.speed
    : reading?.ac_mode ? reading.ac_mode + " · " + reading.temperature_c + " °C" : "—";
  row.cells[5].textContent = reading?.pending ?? "—";
  const action = row.cells[6].firstElementChild;
  action.dataset.action = online ? "stop" : "start";
  action.textContent = online ? "Giả lập sập" : "Khởi động";
  action.className = online ? "danger" : "secondary";
  action.setAttribute("aria-label", action.textContent + " " + device.id);
  action.disabled = pendingActions.has(device.id);
  if (lastStatus.has(device.id) && lastStatus.get(device.id) !== online) {
    event(device.id, online ? "Server đã khởi động." : "Server đã dừng.", !online);
  }
  lastStatus.set(device.id, online);
}

async function refresh() {
  if (polling) return;
  polling = true;
  try {
    const response = await fetch("/api/monitor");
    if (!response.ok) throw new Error("Không đọc được trạng thái server.");
    const data = await response.json();
    const online = data.devices.filter((device) => device.online);
    $("last-update").textContent = (data.error ? "Cập nhật server " : "Cập nhật ") + time.format(data.readAt);
    $("last-update").classList.toggle("stale", Boolean(data.error));
    $("monitor-error").textContent = data.error || "";
    $("monitor-error").hidden = !data.error;
    $("server-count").textContent = online.length + "/" + data.devices.length;
    const complete = !data.error && online.every((device) => device.reading);
    $("powered-count").textContent = complete
      ? online.filter((device) => device.reading.power_on).length : "—";
    $("total-watts").textContent = complete
      ? online.reduce((value, device) => value + device.reading.watts, 0) + " W" : "—";
    $("pending-count").textContent = complete
      ? online.reduce((value, device) => value + device.reading.pending, 0) : "—";
    for (const device of data.devices) setRow(device);
  } catch (error) {
    $("last-update").textContent = "Mất kết nối bảng giám sát";
    $("last-update").classList.add("stale");
    $("monitor-error").textContent = error.message;
    $("monitor-error").hidden = false;
  } finally {
    polling = false;
  }
}

async function control(id, action) {
  if (pendingActions.has(id)) return;
  pendingActions.add(id);
  const button = rows.get(id).cells[6].firstElementChild;
  button.disabled = true;
  try {
    const response = await fetch("/api/monitor/action", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ id, action }),
    });
    const result = await response.json();
    if (!response.ok) throw new Error(result.error || "Thao tác thất bại.");
    await refresh();
  } catch (error) {
    event(id, error.message, true);
  } finally {
    pendingActions.delete(id);
    button.disabled = false;
  }
}

function showDeviceForm(visible) {
  $("device-form").hidden = !visible;
  $("new-device").setAttribute("aria-expanded", String(visible));
  $("add-error").hidden = true;
  $(visible ? "device-label" : "new-device").focus();
}

$("new-device").onclick = () => showDeviceForm($("device-form").hidden);
$("cancel-device").onclick = () => showDeviceForm(false);
$("device-form").onsubmit = async (submission) => {
  submission.preventDefault();
  const submit = submission.submitter;
  submit.disabled = true;
  $("add-error").hidden = true;
  try {
    const response = await fetch("/api/monitor/devices", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ kind: $("device-kind").value, name: $("device-label").value }),
    });
    const result = await response.json();
    if (!response.ok) throw new Error(result.error || "Không tạo được thiết bị.");
    $("device-form").reset();
    showDeviceForm(false);
    event(result.device.id, "Đã thêm và khởi động " + result.device.name + ".");
    await refresh();
  } catch (error) {
    $("add-error").textContent = error.message;
    $("add-error").hidden = false;
  } finally {
    submit.disabled = false;
  }
};

refresh();
setInterval(refresh, 1000);
