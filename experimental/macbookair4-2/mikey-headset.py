#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# EXPERIMENTAL prototype for the MacBookAir4,2 (Cirrus CS4206) headset mic.
#
# Runs the headset detection sequence of the "Mikey" chips on the SMBus, as
# observed from the behaviour of the macOS driver (no Apple code is used):
# a TI CD3282 at 0x39 (headset detection, mic bias LDO, remote buttons) and a
# TI TS3A8235 jack switch at 0x3B. The timing matters, so everything runs in
# one process with direct SMBus byte-data accesses.
#
# Requirements: root, the i2c-dev module, the acpi_call module (to evaluate the
# firmware's MKY0.H1EN method), a headset plugged in, and the HDA codec awake
# (see README.md). Logs every step. Leaves the chip in the detected mode;
# --off puts it back in reset at the end.
#
# Never write TS3A8235 reg3 (status) or a reg2 value whose bits 2:0 are 000
# (that switch state distorts headphone playback).
import fcntl, os, struct, sys, time

I2C_SLAVE_FORCE = 0x0706
I2C_SMBUS = 0x0720
I2C_SMBUS_READ, I2C_SMBUS_WRITE = 1, 0
I2C_SMBUS_BYTE_DATA = 2
CD, TS = 0x39, 0x3B
ACPI = r'\_SB.PCI0.SBUS.BUS0.MKY0'

def find_bus():
    for d in os.listdir('/sys/bus/i2c/devices'):
        if d.startswith('i2c-'):
            with open(f'/sys/bus/i2c/devices/{d}/name') as f:
                if 'SMBus I801' in f.read():
                    return int(d[4:])
    raise SystemExit('i801 SMBus not found')

class Bus:
    def __init__(self, n):
        self.fd = os.open(f'/dev/i2c-{n}', os.O_RDWR)
        self.addr = None
    def _sel(self, a):
        if a != self.addr:
            fcntl.ioctl(self.fd, I2C_SLAVE_FORCE, a); self.addr = a
    def _xfer(self, rw, cmd, val=0):
        import ctypes
        data = bytearray(34); data[0] = val
        blk = (ctypes.c_uint8 * 34).from_buffer(data)
        arg = struct.pack('BBiP', rw, cmd, I2C_SMBUS_BYTE_DATA, ctypes.addressof(blk))
        fcntl.ioctl(self.fd, I2C_SMBUS, arg)
        return data[0]
    def rd(self, a, r):
        self._sel(a); time.sleep(0.001)          # macOS sleeps 1 ms before each read
        try:
            return self._xfer(I2C_SMBUS_READ, r)
        except OSError:
            time.sleep(0.001); return self._xfer(I2C_SMBUS_READ, r)  # one retry
    def wr(self, a, r, v):
        self._sel(a); self._xfer(I2C_SMBUS_WRITE, r, v & 0xff)

def acpi(m):
    with open('/proc/acpi/call', 'w') as f: f.write(f'{ACPI}.{m}')
    with open('/proc/acpi/call') as f: return f.read().strip('\x00\n')

def ms(x): time.sleep(x / 1000)
T0 = time.monotonic()
def log(*a): print(f'{(time.monotonic()-T0)*1000:8.1f}ms', *a, flush=True)

b = Bus(find_bus())
h = lambda v: f'0x{v:02x}'
def dump(tag):
    try:
        cd = ' '.join(f'{r:x}={h(b.rd(CD, r))}' for r in (0, 1, 2, 4, 5, 0x0a, 0x0b, 0x0c, 0x0e))
    except OSError:
        cd = 'CD3282 NAK'
    log(f'[{tag}] TS r2={h(b.rd(TS,2))} r3={h(b.rd(TS,3))} | {cd}')

def setLDO(level):
    r0 = b.rd(CD, 0); b.wr(CD, 0, (r0 & 0xF8) | 0x04); ms(1)
    b.wr(CD, 2, b.rd(CD, 2) & 0xFE)
    b.wr(CD, 0, (b.rd(CD, 0) & 0xF8) | 0x04 | level); ms(10)

def ts_switch(m):
    v = {0: 0x02, 1: 0x03, 2: 0x06}[m]
    b.wr(TS, 2, (b.rd(TS, 2) & 0xF8) | v | 0x48); ms(10)

def ts_ramp(on):
    r = b.rd(TS, 2); b.wr(TS, 2, (r | 0x40) if on else (r & 0xBF))

def mic_probe(pos):
    setLDO(1); ms(50)
    ts_switch(pos); ts_ramp(0)
    b.wr(CD, 1, (b.rd(CD, 1) & 0xC0) | 0x17)
    b.wr(CD, 0, (b.rd(CD, 0) & 0x87) | 0x10)
    setLDO(3); ms(50)
    c = b.rd(CD, 0x0C); setLDO(1)
    mic = int((c & 2) == 0); log(f'mic probe pos {pos}: 0x0C={h(c)} mic={mic}')
    return mic

def detect_mode(m):
    n = b.rd(CD, 0) & 0x80
    if m >= 2:
        b.wr(CD, 0, n | 0x04); ms(1)
    r2 = b.rd(CD, 2); b.wr(CD, 2, (r2 | 1) if m == 2 else (r2 & 0xFE))
    b.wr(CD, 0, {0: n, 1: n | 0x52, 2: n | 0xBE, 3: n | 0xBF}[m])
    d = 4 * (b.rd(CD, 5) & 0x1F); ms(d if d else 1)
    log(f'detect mode {m}: 0x0B={h(b.rd(CD, 0x0B))}')

dump('start')
log('H1EN 0 ->', acpi('H1EN 0')); ms(100)
log('H1EN 1 ->', acpi('H1EN 1')); ms(1)
dump('after reset')
ms(700)
m0 = mic_probe(0); ms(50); m1 = mic_probe(1)
code = m0 << 1 | m1
if code == 3:
    m0 = mic_probe(0); ms(50); m1 = mic_probe(1); code = m0 << 1 | m1
ts_ramp(1); setLDO(1); ms(50)
ts_switch(1 if code == 1 else 0)
log(f'orientation code={code}')
dump('after probe')
b.rd(CD, 0x0D); b.rd(CD, 0x0E)
b.wr(CD, 4, (b.rd(CD, 4) & 0xC0) | 0x22)
b.wr(CD, 2, (b.rd(CD, 2) & 0x87) | 0x48)
b.wr(CD, 1, (b.rd(CD, 1) & 0xC0) | 0x34)
detect_mode(3)
remote = False
for i in range(5):
    e = b.rd(CD, 0x0E)
    log(f'poll {i}: 0x0E={h(e)} 0x0A={h(b.rd(CD,0x0A))} 0x0B={h(b.rd(CD,0x0B))} 0x0C={h(b.rd(CD,0x0C))}')
    if e & 0x18:
        remote = bool(e & 0x08); break
    ms(4 * (b.rd(CD, 5) & 0x1F) or 1)
if remote:
    ms(5); log(f'REMOTE: 0x0A={h(b.rd(CD,0x0A))} (expect 0x47) 0x0B={h(b.rd(CD,0x0B))} (expect 0x93) 0x0C={h(b.rd(CD,0x0C))}')
else:
    c = b.rd(CD, 0x0C); log(f'no remote: 0x0C={h(c)}')
    if (c & 3) == 2:
        detect_mode(0); ms(200); detect_mode(2); ms(5)
        log(f'mode 2: 0x0A={h(b.rd(CD,0x0A))} 0x0C={h(b.rd(CD,0x0C))}')
dump('end')
if '--off' in sys.argv:
    detect_mode(0); log('H1EN 0 ->', acpi('H1EN 0')); dump('off')
