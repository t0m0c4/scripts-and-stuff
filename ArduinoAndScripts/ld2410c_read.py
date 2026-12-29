import serial
import struct

PORT = "/dev/ttyUSB0"
BAUD = 256000
HEADER = b"\xF4\xF3\xF2\xF1"
FOOTER = b"\xF8\xF7\xF6\xF5"

STATUS = {
    0: "Clear (No target)",
    1: "Moving target",
    2: "Stationary presence",
    3: "Moving + Stationary",
}

ser = serial.Serial(PORT, BAUD, timeout=1)
buf = bytearray()

print(f"Listening to LD2410C on {PORT} at {BAUD} baud...")
while True:
    buf.extend(ser.read(64))
    start = buf.find(HEADER)
    if start != -1 and len(buf) >= start + 23:
        frame = buf[start:start + 23]
        del buf[:start + 23]
        if frame[-4:] == FOOTER and frame[6] == 0x02:
            state = frame[8]
            move_dist = struct.unpack_from("<H", frame, 9)[0]
            move_energy = frame[11]
            stat_dist = struct.unpack_from("<H", frame, 12)[0]
            stat_energy = frame[14]
            detect_dist = struct.unpack_from("<H", frame, 15)[0]
            print(
                f"{STATUS.get(state, 'Unknown'):<21} | "
                f"Move: {move_dist:3d}cm ({move_energy:3d}%) | "
                f"Stat: {stat_dist:3d}cm ({stat_energy:3d}%) | "
                f"Overall: {detect_dist:3d}cm"
            )

