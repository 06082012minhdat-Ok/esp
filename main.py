# Chương trình nền cho ESP32 / ESP32-C3 (MicroPython)
# Nhận code, thư viện, lệnh từ trang web qua Supabase rồi chạy.
import gc, io, json, os, sys, time
import machine, network, requests, mip
from config import *

CHIP = os.uname().machine
IS_C3 = "C3" in CHIP

wifi = network.WLAN(network.STA_IF)
wdt = None
logs = []
state = "booting"
error = ""
loop_fn = None
failures = 0             # số lần liên tiếp không gọi được server


def feed():
    if wdt:
        wdt.feed()


def exists(path):
    try:
        os.stat(path)
        return True
    except OSError:
        return False


def remove(path):
    if exists(path):
        os.remove(path)


def write_file(path, text):
    """Ghi ra file tạm rồi đổi tên, mất điện giữa chừng không hỏng file cũ."""
    with open(path + ".tmp", "w") as f:
        f.write(text)
    os.rename(path + ".tmp", path)


def load_state():
    data = {"code_version": 0, "libs_version": 0, "stopped": False,
            "blocked": 0, "lib_msg": ""}
    try:
        with open("state.json") as f:
            data.update(json.load(f))
    except (OSError, ValueError):
        pass
    return data


def save_state():
    write_file("state.json", json.dumps(st))


st = load_state()


def log_print(*args, **kw):
    text = kw.get("sep", " ").join(str(a) for a in args)
    print(text)
    logs.append(text[:200])
    if len(logs) > 20:
        logs.pop(0)


def record_error(e):
    global state, error, loop_fn
    buf = io.StringIO()
    sys.print_exception(e, buf)
    error = buf.getvalue()[-600:]
    state = "error"
    loop_fn = None
    remove("trial")
    print(error)


def start_wifi():
    try:
        wifi.active(True)
        if IS_C3:
            try:
                wifi.config(txpower=8.5)   # C3 Super Mini hay lỗi WiFi nếu phát mạnh
            except Exception:
                pass
        if not wifi.isconnected():
            wifi.disconnect()
            wifi.connect(WIFI_SSID, WIFI_PASS)
    except OSError as e:
        print("WiFi loi:", e)


def install_libs(text):
    result = []
    for name in text.split("\n"):
        name = name.strip()
        if not name:
            continue
        feed()
        output = []
        # mip không báo lỗi bằng exception nên phải đọc chữ nó in ra
        mip.print = lambda *a, **k: output.append(" ".join(str(x) for x in a))
        try:
            gc.collect()
            mip.install(name)
            ok = not any("partially" in line or "not found" in line.lower()
                         for line in output)
            result.append(("OK " if ok else "LOI ") + name)
        except Exception as e:
            result.append("LOI " + name + ": " + str(e))
        finally:
            mip.print = print
        print("\n".join(output))
    return ", ".join(result)


def handle(data):
    changed = False

    if data.get("libs") is not None:
        st["lib_msg"] = install_libs(data["libs"])
        st["libs_version"] = data["libs_version"]
        changed = True

    if data.get("code") is not None:
        write_file("user_code.py", data["code"])
        st["code_version"] = data["code_version"]
        st["stopped"] = False
        st["blocked"] = 0
        changed = True

    command = data.get("command")
    if command == "stop":
        st["stopped"] = True
        changed = True
    elif command == "restart":
        st["stopped"] = False
        st["blocked"] = 0
        changed = True

    if changed:
        # Khởi động lại để code mới chạy trên "mạch sạch"
        save_state()
        remove("trial")
        print("Co thay doi, khoi dong lai...")
        time.sleep_ms(300)
        machine.reset()


def list_libs():
    try:
        return os.listdir("/lib")
    except OSError:
        return []


def sync():
    global failures
    if not wifi.isconnected():
        return
    gc.collect()
    info = {"chip": CHIP, "ip": wifi.ifconfig()[0], "ram": gc.mem_free(),
            "uptime": time.ticks_ms() // 1000, "libs": list_libs(),
            "lib_msg": st["lib_msg"], "code_version": st["code_version"]}
    try:
        info["rssi"] = wifi.status("rssi")
    except Exception:
        pass
    body = {"p_id": DEVICE_ID, "p_token": DEVICE_TOKEN, "p_report": {
        "code_version": st["code_version"],
        "libs_version": st["libs_version"],
        "running_version": st["code_version"] if state == "running" else 0,
        "state": state, "error": error, "log": "\n".join(logs), "info": info}}

    response = None
    data = None
    try:
        response = requests.post(
            SUPABASE_URL + "/rest/v1/rpc/esp_sync",
            data=json.dumps(body).encode(),
            headers={"apikey": SUPABASE_KEY, "Content-Type": "application/json"},
            timeout=10)
        if response.status_code == 200:
            data = response.json()
        else:
            print("Server loi", response.status_code, response.text)
    except Exception as e:
        print("Khong ket noi duoc server:", e)
    finally:
        if response:
            response.close()
    if data:
        failures = 0
        handle(data)
    else:
        failures = min(failures + 1, 6)


def load_user_code():
    global state, error, loop_fn
    if st["stopped"]:
        state = "stopped"
        return
    if st["blocked"] and st["blocked"] == st["code_version"]:
        state = "error"
        error = "Code nay lam mach bi treo/khoi dong lai nen da tam dung. Hay sua roi gui lai."
        return
    if not exists("user_code.py"):
        state = "idle"
        return

    with open("trial", "w") as f:       # đánh dấu "đang chạy thử"
        f.write("1")
    env = {"__name__": "user", "print": log_print, "LED_PIN": 8 if IS_C3 else 2}
    try:
        with open("user_code.py") as f:
            source = f.read()
        feed()
        exec(source, env)
        if "setup" in env:
            env["setup"]()
        loop_fn = env.get("loop")
        state = "running"
        error = ""
    except (Exception, SystemExit) as e:
        record_error(e)


def main():
    global wdt
    print("Cho 3 giay (bam Stop trong Thonny neu muon sua file)...")
    time.sleep(3)

    # Lần trước code làm mạch sập khi đang chạy thử -> khóa bản đó lại
    if exists("trial"):
        if machine.reset_cause() in (machine.WDT_RESET, machine.HARD_RESET):
            st["blocked"] = st["code_version"]
            save_state()
        remove("trial")

    if USE_WDT:
        wdt = machine.WDT(timeout=60000)

    if not exists("user_code.py"):
        st["code_version"] = 0

    start_wifi()
    for _ in range(30):
        if wifi.isconnected():
            print("Da ket noi WiFi:", wifi.ifconfig()[0])
            break
        feed()
        time.sleep_ms(500)

    sync()              # lấy code mới TRƯỚC khi chạy code cũ
    load_user_code()

    started = last_sync = last_wifi = time.ticks_ms()
    trial = True
    while True:
        feed()
        now = time.ticks_ms()
        if not wifi.isconnected() and time.ticks_diff(now, last_wifi) > 15000:
            last_wifi = now
            start_wifi()
        if time.ticks_diff(now, last_sync) >= SYNC_MS * (1 + failures):
            sync()
            last_sync = time.ticks_ms()
        if loop_fn:
            try:
                loop_fn()
            except (Exception, SystemExit) as e:
                record_error(e)
        if trial and time.ticks_diff(time.ticks_ms(), started) > 30000:
            remove("trial")         # chạy ổn 30 giây
            trial = False
        time.sleep_ms(10)


main()
