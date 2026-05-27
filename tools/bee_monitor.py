#!/usr/bin/env python3
"""Serial logger for the AS3935 storm-debug sessions.

Opens the XIAO ESP32-C6 USB-CDC console WITHOUT asserting DTR/RTS (so we
don't reset the chip mid-storm), timestamps every line, tees to a logfile,
and accepts commands injected via a FIFO so we can tune filters live
without reopening the port.
"""
import serial, sys, time, os, select, datetime

PORT = sys.argv[1] if len(sys.argv) > 1 else '/dev/ttyACM0'
BAUD = 115200
LOG  = sys.argv[2] if len(sys.argv) > 2 else '/home/hklein/src/flashbee/storm-2026-05-27.log'
FIFO = '/tmp/bee_cmd'

# Initial storm settings — the 2026-05-18 combo that produced the first [L],
# plus pin on (Wave 0) so the tightenFilters ratchet can't undo wd/sr.
# Pass 'noinit' as the 3rd arg to attach read-only (just `stat`, no writes) —
# use this to inspect NVS-survived state without re-applying anything.
if 'noinit' in sys.argv:
    SETUP = ['stat']
else:
    SETUP = ['stat', 'afe out', 'wd 1', 'sr 0', 'pin on', 'maskoff', 'save', 'stat']

if not os.path.exists(FIFO):
    os.mkfifo(FIFO)

ser = serial.Serial()
ser.port = PORT
ser.baudrate = BAUD
ser.dtr = False
ser.rts = False
ser.timeout = 0.1
ser.open()

logf = open(LOG, 'a', buffering=1)

def emit(s):
    line = f'{datetime.datetime.now():%H:%M:%S} {s}'
    print(line, flush=True)
    logf.write(line + '\n')

emit(f'=== monitor start {datetime.datetime.now():%Y-%m-%d %H:%M:%S} port={PORT} ===')

# Open FIFO read-only non-blocking so select can watch it.
fifo_fd = os.open(FIFO, os.O_RDONLY | os.O_NONBLOCK)

def send(cmd):
    ser.write((cmd + '\n').encode())
    ser.flush()
    emit(f'>>> {cmd}')

time.sleep(0.3)
for c in SETUP:
    send(c)
    time.sleep(0.25)

buf = b''
fbuf = b''
while True:
    r, _, _ = select.select([ser.fileno(), fifo_fd], [], [], 1.0)
    if ser.fileno() in r:
        data = ser.read(4096)
        if data:
            buf += data
            while b'\n' in buf:
                line, buf = buf.split(b'\n', 1)
                emit(line.decode('utf-8', 'replace').rstrip('\r'))
    if fifo_fd in r:
        try:
            data = os.read(fifo_fd, 4096)
        except BlockingIOError:
            data = b''
        if data == b'':
            # writer closed; reopen for next command
            os.close(fifo_fd)
            fifo_fd = os.open(FIFO, os.O_RDONLY | os.O_NONBLOCK)
        else:
            fbuf += data
            while b'\n' in fbuf:
                cmd, fbuf = fbuf.split(b'\n', 1)
                cmd = cmd.decode().strip()
                if cmd:
                    send(cmd)
