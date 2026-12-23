"""Reset into the app with esptool's own reset (which clears the USB 'force download' flag
that --after no-reset leaves set), then keep logging for N seconds to test-log.txt.

   python reset_listen.py COM13 45

The chip's USB-Serial/JTAG port disappears from Windows while the firmware is in light sleep
and comes back when it wakes. The listener notices the port going away, waits for it to come
back and reopens it with DTR and RTS both low, so reopening never resets the chip."""
import sys, time
import serial
from serial.tools import list_ports
from esptool.cmds import detect_chip

port = sys.argv[1] if len(sys.argv) > 1 else "COM13"
secs = float(sys.argv[2]) if len(sys.argv) > 2 else 30
esp = detect_chip(port)
esp.hard_reset()
s = esp._port
s.timeout = 0.2
buf = b""
end = time.time() + secs


def note(msg):
    global buf
    line = f"\n[listener {time.strftime('%H:%M:%S')}: {msg}]\n"
    buf += line.encode()
    sys.stdout.write(line); sys.stdout.flush()


def present():
    return any(p.device.upper() == port.upper() for p in list_ports.comports())


def reopen():
    global s
    try:
        s.close()
    except Exception:
        pass
    note("port gone (device asleep or restarting), waiting for it")
    while time.time() < end:
        if present():
            time.sleep(0.3)
            try:
                n = serial.Serial()
                n.port, n.baudrate, n.timeout = port, 115200, 0.2
                n.dtr = False; n.rts = False          # both low: opening must not reset the chip
                n.open()
                s = n
                note("port back, reading again")
                return
            except Exception as e:
                note(f"reopen failed: {e!r}")
        time.sleep(0.5)


last_check = time.time()
while time.time() < end:
    try:
        chunk = s.read(4096)
    except Exception as e:
        note(f"read error {e!r}")
        reopen()
        continue
    if chunk:
        buf += chunk
        sys.stdout.write(chunk.decode("utf-8", "replace")); sys.stdout.flush()
    elif time.time() - last_check > 2:
        last_check = time.time()
        if not present():
            reopen()
try:
    s.close()
except Exception:
    pass
open("test-log.txt", "wb").write(buf)
