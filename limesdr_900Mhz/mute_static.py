import argparse
import select
import sys
import termios
import tty
import numpy as np
import SoapySDR
from SoapySDR import SOAPY_SDR_TX, SOAPY_SDR_CS16

# python3 mute_static.py --freq 910.7e6 --gain 55

DEVICE_ARGS = "driver=lime,serial=1D4C1F8F90A58D,addr=24607:1027,module=FT601"
FS = 12_000_000  # 12 MSPS (48 MB/s CS16), leaves headroom for optional 5.5 MHz subcarrier


def build_buffer(length: int, tone_hz: float, tone_amp: float, carrier_offset_hz: float):
    t = np.arange(length, dtype=np.float64) / FS
    phase = 2.0 * np.pi * carrier_offset_hz * t

    if tone_hz > 0.0 and tone_amp > 0.0:
        # Light FM modulation on the audio subcarrier (keeps main RF carrier centered)
        sub_phase = 2.0 * np.pi * tone_hz * t
        baseband = tone_amp * np.cos(sub_phase)
        phase += (2.0 * np.pi * 25_000.0 / FS) * np.cumsum(baseband)

    iq = np.empty(2 * length, dtype=np.int16)
    iq[0::2] = np.round(24000.0 * np.cos(phase)).astype(np.int16)
    iq[1::2] = np.round(24000.0 * np.sin(phase)).astype(np.int16)
    return np.concatenate([iq, iq]), length


def status_line(freq, gain, offset_hz, tone_hz, tone_amp):
    tone_str = f"{tone_hz/1e6:.1f}M({tone_amp:.2f})" if tone_hz > 0 else "OFF"
    print(
        f"FREQ={(freq + offset_hz)/1e6:7.3f} MHz | GAIN={gain:2.0f} dB | "
        f"OFFSET={offset_hz/1e3:+6.1f} kHz | SUB={tone_str}"
    )


def main():
    parser = argparse.ArgumentParser(description="Transmit a quiet carrier to mute FM static on LimeSDR Mini")
    parser.add_argument("--freq", type=float, default=910.7e6, help="Center frequency in Hz")
    parser.add_argument("--gain", type=float, default=55.0, help="TX gain in dB")
    parser.add_argument("--tone", type=float, default=0.0, help="Optional subcarrier in Hz (e.g. 5.5e6)")
    parser.add_argument("--tone-amp", type=float, default=0.15, help="Subcarrier amplitude (0.0 to 0.5)")
    args = parser.parse_args()

    freq = args.freq
    gain = args.gain
    offset_hz = 0.0
    tone_hz = args.tone
    tone_amp = args.tone_amp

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

    buf_len = mtu * 64
    buf2, total = build_buffer(buf_len, tone_hz, tone_amp, offset_hz)

    print("Controls:")
    print("  [ / ] : Freq -/+ 0.5 MHz      , / . : Freq -/+ 0.1 MHz")
    print("  v / b : Gain -/+ 5 dB         t     : Toggle 5.5 MHz subcarrier")
    print("  q     : Quit")
    status_line(freq, gain, offset_hz, tone_hz, tone_amp)

    is_tty = sys.stdin.isatty()
    old_term = termios.tcgetattr(sys.stdin.fileno()) if is_tty else None
    if is_tty:
        tty.setcbreak(sys.stdin.fileno())

    pos = 0
    try:
        while True:
            sr = sdr.writeStream(tx, [buf2[2 * pos : 2 * (pos + mtu)]], mtu, timeoutUs=500000)
            if sr.ret > 0:
                pos = (pos + sr.ret) % total
            elif sr.ret < 0:
                print("TX err:", sr.ret)
                break

            if is_tty and select.select([sys.stdin], [], [], 0)[0]:
                ch = sys.stdin.read(1)
                rebuild = False
                if ch == "q":
                    break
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
                elif ch == "v":
                    gain = max(5.0, gain - 5.0)
                    sdr.setGain(SOAPY_SDR_TX, 0, gain)
                elif ch == "b":
                    gain = min(65.0, gain + 5.0)
                    sdr.setGain(SOAPY_SDR_TX, 0, gain)
                elif ch == "t":
                    tone_hz = 0.0 if tone_hz > 0.0 else 5.5e6
                    rebuild = True
                else:
                    continue

                if rebuild:
                    buf2, total = build_buffer(buf_len, tone_hz, tone_amp, offset_hz)
                    pos = 0
                status_line(freq, gain, offset_hz, tone_hz, tone_amp)
    except KeyboardInterrupt:
        pass
    finally:
        if is_tty and old_term is not None:
            termios.tcsetattr(sys.stdin.fileno(), termios.TCSADRAIN, old_term)
        sdr.deactivateStream(tx)
        sdr.closeStream(tx)


if __name__ == "__main__":
    main()
