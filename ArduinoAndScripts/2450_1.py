import serial
import struct

PORT = "/dev/ttyUSB0"
BAUD = 256000
HEADER = b"\xAA\xFF\x03\x00"
FOOTER = b"\x55\xCC"

def decode_signed(val):
    # Hi-Link uses bit 15 as sign bit: 1 = positive, 0 = negative
    return (val & 0x7FFF) if (val & 0x8000) else -(val & 0x7FFF)

ser = serial.Serial(PORT, BAUD, timeout=1)
buf = bytearray()

print(f"Listening on {PORT}...")
while True:
    buf.extend(ser.read(64))
    start = buf.find(HEADER)
    if start != -1 and len(buf) >= start + 30:
        frame = buf[start:start + 30]
        del buf[:start + 30]
        if frame[-2:] == FOOTER:
            targets = []
            for i in range(3):
                offset = 4 + (i * 8)
                x_raw, y_raw, spd_raw, res = struct.unpack_from("<HHHH", frame, offset)
                x = decode_signed(x_raw)
                y = decode_signed(y_raw)
                spd = decode_signed(spd_raw)
                if x != 0 or y != 0:
                    targets.append(f"T{i+1}: X={x:4d}mm, Y={y:4d}mm, Spd={spd:3d}cm/s")
            if targets:
                print(" | ".join(targets))
