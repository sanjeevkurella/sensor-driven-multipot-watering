#!/usr/bin/env python3
"""
plant_logger.py - PC logger for the ESP32 4-pot irrigation controller.

Saves every "LOG,..." line from the ESP32 as CSV:
    pc_time,esp_ms,event,plant,value,extra
and also keeps a raw copy of everything the board prints (backup).

You can type commands while it runs (they are sent to the ESP32):
    c 3 2   start cycle 2 on plant 3        x 3   abort cycle on plant 3
    s       status                          d     dump flash summary (run72 firmware)
    e       erase flash summary             q     quit the logger (ESP32 keeps running)

Install once:   pip install pyserial
Run:            python plant_logger.py COM5                 (Windows)
                python3 plant_logger.py /dev/ttyUSB0        (Linux / macOS)
Options:        --name run72        file name prefix (default: plant_log)
                --reset             restart the ESP32 when the logger starts
                --baud 115200

Notes
 * Close the Arduino Serial Monitor first: only one program can use the port.
 * By default the logger does NOT reset the ESP32, so if USB drops and the
   logger reconnects, a running 72 h test continues. Use --reset only at the start
   if you want a fresh BOOT line (or just press the EN button on the board).
 * Every line is written to disk immediately, so a crash loses nothing.
"""
import argparse
import datetime as dt
import os
import sys
import threading
import time

try:
    import serial
    from serial.tools import list_ports
except ImportError:
    sys.exit("pyserial is missing: run  pip install pyserial")

HEADER = "pc_time,esp_ms,event,plant,value,extra"


def now_iso():
    return dt.datetime.now().strftime("%Y-%m-%dT%H:%M:%S")


def open_port(port, baud, reset):
    ser = serial.Serial()
    ser.port = port
    ser.baudrate = baud
    ser.timeout = 1
    ser.dtr = False          # keep DTR/RTS low so opening the port does not reset the ESP32
    ser.rts = False
    ser.open()
    if reset:                # EN pulse via RTS (works on standard ESP32 DevKit boards)
        ser.rts = True
        time.sleep(0.1)
        ser.rts = False
    return ser


def parse_log(line):
    """'LOG,ms,event,plant,value,extra' -> csv text after pc_time, or None."""
    if not line.startswith("LOG,"):
        return None
    parts = line[4:].split(",", 4)          # extra may itself contain commas
    if len(parts) < 4:
        return None
    while len(parts) < 5:
        parts.append("")
    ms, event, plant, value, extra = parts
    if not ms.isdigit():
        return None
    if "," in extra:                         # keep the CSV at 6 columns
        extra = '"' + extra.replace('"', "'") + '"'
    return f"{ms},{event},{plant},{value},{extra}"


def main():
    ap = argparse.ArgumentParser(description="ESP32 irrigation logger")
    ap.add_argument("port", nargs="?", help="serial port, e.g. COM5 or /dev/ttyUSB0")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--name", default="plant_log")
    ap.add_argument("--reset", action="store_true", help="reset the ESP32 at start")
    args = ap.parse_args()

    if not args.port:
        print("Available ports:")
        for p in list_ports.comports():
            print(f"  {p.device:12s} {p.description}")
        sys.exit("Give the port, e.g.:  python plant_logger.py COM5")

    stamp = dt.datetime.now().strftime("%Y%m%d_%H%M%S")
    csv_path = f"{args.name}_{stamp}.csv"
    raw_path = f"{args.name}_{stamp}_raw.txt"
    csv_f = open(csv_path, "w", encoding="utf-8", newline="")
    raw_f = open(raw_path, "w", encoding="utf-8", newline="")
    csv_f.write(HEADER + "\n"); csv_f.flush()

    stop = threading.Event()
    state = {"ser": None, "n": 0, "last_event": "", "start": time.time()}
    lock = threading.Lock()

    def reader():
        first = True
        while not stop.is_set():
            try:
                ser = open_port(args.port, args.baud, args.reset and first)
                first = False
                with lock:
                    state["ser"] = ser
                print(f"# connected to {args.port}")
                raw_f.write(f"# {now_iso()} connected\n"); raw_f.flush()
                while not stop.is_set():
                    b = ser.readline()
                    if not b:
                        continue
                    line = b.decode("utf-8", errors="replace").strip()
                    if not line:
                        continue
                    t = now_iso()
                    raw_f.write(f"{t} {line}\n"); raw_f.flush()
                    row = parse_log(line)
                    if row is not None:
                        csv_f.write(f"{t},{row}\n"); csv_f.flush()
                        state["n"] += 1
                        ev = row.split(",", 2)[1]
                        if ev != "SOIL":                     # keep the console readable
                            print(f"{t} {line}")
                        state["last_event"] = ev
                    else:
                        print(line)                          # '#' status lines, warnings, dumps
            except serial.SerialException as e:
                with lock:
                    state["ser"] = None
                msg = f"# {now_iso()} serial error: {e} - retrying in 5 s"
                print(msg); raw_f.write(msg + "\n"); raw_f.flush()
                time.sleep(5)

    def heartbeat():
        while not stop.wait(300):                            # every 5 min
            hrs = (time.time() - state["start"]) / 3600
            print(f"# {now_iso()}  running {hrs:.2f} h, {state['n']} LOG lines saved -> {csv_path}")

    threading.Thread(target=reader, daemon=True).start()
    threading.Thread(target=heartbeat, daemon=True).start()
    print(f"# saving to {csv_path}  (raw copy: {raw_path})")
    print("# type commands (c 3 2, x 3, s, d, e) and Enter;  q = quit logger")

    try:
        for cmd in sys.stdin:
            cmd = cmd.strip()
            if cmd.lower() == "q":
                break
            if not cmd:
                continue
            with lock:
                ser = state["ser"]
            if ser is None:
                print("# not connected - command not sent")
                continue
            ser.write((cmd + "\n").encode())
            raw_f.write(f"# {now_iso()} sent: {cmd}\n"); raw_f.flush()
    except KeyboardInterrupt:
        pass
    finally:
        stop.set()
        time.sleep(1.2)
        csv_f.close(); raw_f.close()
        print(f"# stopped. {state['n']} LOG lines saved in {os.path.abspath(csv_path)}")


if __name__ == "__main__":
    main()
