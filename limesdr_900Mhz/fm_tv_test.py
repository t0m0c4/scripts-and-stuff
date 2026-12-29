import argparse
import queue
import sys
import termios
import threading
import tty
import numpy as np
import SoapySDR
from SoapySDR import SOAPY_SDR_TX, SOAPY_SDR_CS16, SOAPY_SDR_UNDERFLOW

DEVICE_ARGS = "driver=lime,serial=1D4C1F8F90A58D,addr=24607:1027,module=FT601"
FS = 10_000_000  # 40 MB/s CS16, exact 4:1 ratio to LimeSDR Mini 40 MHz clock
DEV_STEPS = [2.0e6, 3.0e6, 4.0e6, 5.0e6, 6.0e6, 7.0e6, 8.0e6]
VSYNC_MODES = ["serrated", "none"]
PATTERNS = ["asym", "bars"]


def build_frame(line_len: int, total_lines: int, blank_val: float, vsync_mode: str, pattern: str):
    sync = max(1, round(line_len * 4.7 / 63.556))
    back = max(1, round(line_len * 4.7 / 63.556))
    front = max(1, round(line_len * 1.5 / 63.556))
    active = line_len - sync - back - front
    h1 = line_len // 2
    eq = max(1, round(line_len * 2.35 / 63.556))

    blank_line = np.full(line_len, blank_val, dtype=np.float32)
    blank_line[:sync] = 0.0

    span = 1.0 - blank_val
    video = np.empty(active, dtype=np.float32)
    if pattern == "asym":
        # Unmistakable polarity check: narrow BLACK (left) | wide MID-GRAY | narrow WHITE (right)
        b1 = int(active * 0.18)
        b2 = int(active * 0.80)
        video[:b1] = blank_val
        video[b1:b2] = blank_val + 0.35 * span
        video[b2:] = 1.0
    else:
        levels = [0.0, 0.33, 0.67, 1.0]
        w = active // 4
        for i, lv in enumerate(levels):
            c0 = i * w
            c1 = active if i == 3 else (i + 1) * w
            video[c0:c1] = blank_val + lv * span

    active_line = blank_line.copy()
    active_line[sync + back : sync + back + active] = video

    if vsync_mode == "none":
        return np.tile(active_line, (total_lines, 1)).ravel()

    eq_line = np.full(line_len, blank_val, dtype=np.float32)
    eq_line[:eq] = 0.0
    eq_line[h1 : h1 + eq] = 0.0

    broad_line = np.zeros(line_len, dtype=np.float32)
    broad_line[h1 - sync : h1] = blank_val
    broad_line[line_len - sync : line_len] = blank_val

    vbi = np.vstack([
        np.tile(eq_line, (3, 1)),
        np.tile(broad_line, (3, 1)),
        np.tile(eq_line, (3, 1)),
        np.tile(blank_line, (11, 1)),
    ])
    return np.vstack([
        vbi,
        np.tile(active_line, (total_lines - 20, 1)),
    ]).ravel()


def build_iq_buf(line_len: int, total_lines: int, dev_hz: float, polarity: int, blank_val: float, vsync_mode: str, pattern: str):
    frame = build_frame(line_len, total_lines, blank_val, vsync_mode, pattern)
    sig = frame.astype(np.float64) - 0.5

    freqs = np.fft.rfftfreq(len(sig), d=1.0 / FS)
    spec = np.fft.rfft(sig)
    spec *= 1.0 / (1.0 + (freqs / 2.8e6) ** 4)
    sig = np.fft.irfft(spec, n=len(sig))

    dphi = (2.0 * np.pi * (dev_hz * polarity) / FS) * sig
    total_phi = float(np.sum(dphi))
    target_phi = np.round(total_phi / (2.0 * np.pi)) * (2.0 * np.pi)
    dphi += (target_phi - total_phi) / len(dphi)

    phase = np.cumsum(dphi)
    iq = np.empty(2 * len(phase), dtype=np.int16)
    iq[0::2] = np.round(22000.0 * np.cos(phase)).astype(np.int16)
    iq[1::2] = np.round(22000.0 * np.sin(phase)).astype(np.int16)
    return np.concatenate([iq, iq]), len(phase)


def status_line(freq, line_len, total_lines, dev, polarity, gain, blank_val, vsync_mode, pattern, underflows):
    fh = FS / line_len
    fv = fh / total_lines
    print(
        f"FREQ={freq/1e6:7.3f} MHz | fH={fh:7.1f} Hz | fV={fv:5.2f} Hz | "
        f"DEV={dev*polarity/1e6:+4.1f} MHz | GAIN={gain:2.0f} dB | "
        f"SYNC={int(blank_val*100)}% | VSYNC={vsync_mode.upper():8s} | "
        f"PAT={pattern.upper()} | U={underflows}"
    )


def key_reader(key_q: queue.Queue, stop_ev: threading.Event):
    while not stop_ev.is_set():
        ch = sys.stdin.read(1)
        if not ch:
            break
        key_q.put(ch)
        if ch == "q":
            break


def main():
    parser = argparse.ArgumentParser(description="10 MSPS zero-underrun WBFM sync-lock test")
    parser.add_argument("--freq", type=float, default=910.7e6)
    parser.add_argument("--dev", type=float, default=6.0e6)
    parser.add_argument("--gain", type=float, default=45.0)
    args = parser.parse_args()

    freq = args.freq
    line_len = 636       # 10,000,000 / 636 = 15,723.3 Hz (NTSC)
    total_lines = 262    # 60.01 Hz
    polarity = -1 if args.dev < 0 else 1
    dev_idx = min(range(len(DEV_STEPS)), key=lambda i: abs(DEV_STEPS[i] - abs(args.dev)))
    gain = args.gain
    blank_val = 0.30
    vsync_idx = 0
    pat_idx = 0
    underflows = 0

    buf2, total = build_iq_buf(
        line_len, total_lines, DEV_STEPS[dev_idx], polarity, blank_val, VSYNC_MODES[vsync_idx], PATTERNS[pat_idx]
    )

    sdr = SoapySDR.Device(DEVICE_ARGS)
    if "BAND2" in sdr.listAntennas(SOAPY_SDR_TX, 0):
        sdr.setAntenna(SOAPY_SDR_TX, 0, "BAND2")

    sdr.setSampleRate(SOAPY_SDR_TX, 0, FS)
    sdr.setBandwidth(SOAPY_SDR_TX, 0, 12_000_000)
    sdr.setFrequency(SOAPY_SDR_TX, 0, freq)
    sdr.setGain(SOAPY_SDR_TX, 0, gain)

    tx = sdr.setupStream(SOAPY_SDR_TX, SOAPY_SDR_CS16, [0])
    sdr.activateStream(tx)
    mtu = sdr.getStreamMTU(tx)
    mtu = mtu if mtu > 0 else 4096

    print("Controls:")
    print("  p     : Flip FM polarity (+/-)        - / = : Dev 2.0 to 8.0 MHz")
    print("  [ / ] : Freq -/+ 0.5 MHz              , / . : Freq -/+ 0.1 MHz")
    print("  h / j : fH down/up ~25 Hz             k / l : fV down/up")
    print("  s     : Sync depth (30% / 45%)        u     : VSYNC (serrated/none)")
    print("  t     : Pattern (asym/bars)           v / b : Gain -/+ 5 dB | q : Quit")
    status_line(freq, line_len, total_lines, DEV_STEPS[dev_idx], polarity, gain, blank_val, VSYNC_MODES[vsync_idx], PATTERNS[pat_idx], underflows)

    is_tty = sys.stdin.isatty()
    old_term = termios.tcgetattr(sys.stdin.fileno()) if is_tty else None
    key_q: queue.Queue = queue.Queue()
    stop_ev = threading.Event()
    if is_tty:
        tty.setcbreak(sys.stdin.fileno())
        threading.Thread(target=key_reader, args=(key_q, stop_ev), daemon=True).start()

    pos = 0
    writes = 0
    try:
        while True:
            chunk = min(mtu, total)
            sr = sdr.writeStream(tx, [buf2[2 * pos : 2 * (pos + chunk)]], chunk, timeoutUs=500000)
            if sr.ret > 0:
                pos = (pos + sr.ret) % total
            elif sr.ret < 0:
                print("TX err:", sr.ret)

            writes += 1
            if writes % 256 == 0:
                try:
                    st = sdr.readStreamStatus(tx, timeoutUs=0)
                    if st.ret == SOAPY_SDR_UNDERFLOW:
                        underflows += 1
                        print(f"[!] Hardware TX underflow count: {underflows}")
                except Exception:
                    pass

            if not key_q.empty():
                ch = key_q.get_nowait()
                rebuild = False
                if ch == "q":
                    break
                elif ch == "p":
                    polarity *= -1
                    rebuild = True
                elif ch == "-":
                    dev_idx = max(0, dev_idx - 1)
                    rebuild = True
                elif ch == "=":
                    dev_idx = min(len(DEV_STEPS) - 1, dev_idx + 1)
                    rebuild = True
                elif ch == "[":
                    freq -= 0.5e6
                    sdr.setFrequency(SOAPY_SDR_TX, 0, freq)
                elif ch == "]":
                    freq += 0.5e6
                    sdr.setFrequency(SOAPY_SDR_TX, 0, freq)
                elif ch == ",":
                    freq -= 0.1e6
                    sdr.setFrequency(SOAPY_SDR_TX, 0, freq)
                elif ch == ".":
                    freq += 0.1e6
                    sdr.setFrequency(SOAPY_SDR_TX, 0, freq)
                elif ch == "h":
                    line_len = min(700, line_len + 1)
                    rebuild = True
                elif ch == "j":
                    line_len = max(580, line_len - 1)
                    rebuild = True
                elif ch == "k":
                    total_lines = min(330, total_lines + 1)
                    rebuild = True
                elif ch == "l":
                    total_lines = max(220, total_lines - 1)
                    rebuild = True
                elif ch == "s":
                    blank_val = 0.45 if blank_val < 0.35 else 0.30
                    rebuild = True
                elif ch == "u":
                    vsync_idx = (vsync_idx + 1) % len(VSYNC_MODES)
                    rebuild = True
                elif ch == "t":
                    pat_idx = (pat_idx + 1) % len(PATTERNS)
                    rebuild = True
                elif ch == "v":
                    gain = max(10.0, gain - 5.0)
                    sdr.setGain(SOAPY_SDR_TX, 0, gain)
                elif ch == "b":
                    gain = min(65.0, gain + 5.0)
                    sdr.setGain(SOAPY_SDR_TX, 0, gain)
                else:
                    continue

                if rebuild:
                    buf2, total = build_iq_buf(
                        line_len, total_lines, DEV_STEPS[dev_idx], polarity, blank_val, VSYNC_MODES[vsync_idx], PATTERNS[pat_idx]
                    )
                    pos = 0
                status_line(freq, line_len, total_lines, DEV_STEPS[dev_idx], polarity, gain, blank_val, VSYNC_MODES[vsync_idx], PATTERNS[pat_idx], underflows)
    except KeyboardInterrupt:
        pass
    finally:
        stop_ev.set()
        if is_tty and old_term is not None:
            termios.tcsetattr(sys.stdin.fileno(), termios.TCSADRAIN, old_term)
        sdr.deactivateStream(tx)
        sdr.closeStream(tx)


if __name__ == "__main__":
    main()
