"""Reset the device over USB-Serial/JTAG and print its log for N seconds, saving it to test-log.txt."""
import sys, time, serial

port = sys.argv[1] if len(sys.argv) > 1 else "COM13"
secs = float(sys.argv[2]) if len(sys.argv) > 2 else 30
s = serial.Serial()
s.port, s.baudrate, s.timeout = port, 115200, 0.2
s.dtr = False
s.rts = False
s.open()
s.rts = True; time.sleep(0.1); s.rts = False        # same reset esptool uses on USB-Serial/JTAG
buf = b""
end = time.time() + secs
while time.time() < end:
    chunk = s.read(4096)
    if chunk:
        buf += chunk
        sys.stdout.write(chunk.decode("utf-8", "replace")); sys.stdout.flush()
s.close()
open("test-log.txt", "wb").write(buf)
