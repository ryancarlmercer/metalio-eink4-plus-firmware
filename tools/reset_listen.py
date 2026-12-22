"""Reset into the app with esptool's own reset (which clears the USB 'force download' flag
that --after no-reset leaves set), then keep the same port open and log for N seconds
to test-log.txt.   python reset_listen.py COM13 45"""
import sys, time
from esptool.cmds import detect_chip

port = sys.argv[1] if len(sys.argv) > 1 else "COM13"
secs = float(sys.argv[2]) if len(sys.argv) > 2 else 30
esp = detect_chip(port)
esp.hard_reset()
s = esp._port
s.timeout = 0.2
buf = b""
end = time.time() + secs
while time.time() < end:
    try:
        chunk = s.read(4096)
    except Exception as e:          # USB re-enumeration after reset: reopen
        buf += f"\n[listener: {e!r}, reopening]\n".encode()
        time.sleep(0.5)
        try:
            s.close(); s.open()
        except Exception:
            pass
        continue
    if chunk:
        buf += chunk
        sys.stdout.write(chunk.decode("utf-8", "replace")); sys.stdout.flush()
s.close()
open("test-log.txt", "wb").write(buf)
