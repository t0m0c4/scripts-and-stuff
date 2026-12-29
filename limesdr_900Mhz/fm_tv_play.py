#!/usr/bin/env python3
"""
fm_tv_play.py
-------------
Streams a video file (default: looney_tunes.mp4) with its audio track to a
LimeSDR Mini via SoapySDR as a custom wideband FM (WBFM) composite-like RF
signal tailored for an Achiever 900 MHz receiver monitor whose horizontal
oscillator has drifted away from broadcast NTSC.

Signal architecture at a glance:
  1. ffmpeg decodes the input file into:
       - Grayscale raw video frames scaled to (VID_W x VID_H) at the computed fV.
       - Mono 48 kHz float32 PCM audio samples.
  2. build_composite_frame() constructs a line-by-line raster with horizontal
     sync, back porch, active video, and one of three vertical-sync styles
     (SERRATED, SIMPLE, or NONE).
  3. The producer thread optionally FM-modulates the audio onto a subcarrier
     (default 5.5 MHz, +/-50 kHz deviation) and adds it to the centered video
     baseband, then integrates instantaneous frequency into phase and maps it
     through a 4096-entry cos/sin LUT into interleaved CS16 (int16 I/Q) samples.
  4. A bounded queue decouples ffmpeg/DSP work from the writer thread, which
     feeds SoapySDR writeStream() in MTU-sized chunks while periodically polling
     for hardware TX underflows.
  5. A background stdin reader thread supports live keyboard tuning without
     stalling the RF stream.
"""

import argparse
import queue
import subprocess
import sys
import termios
import threading
import tty
import numpy as np
import SoapySDR
from SoapySDR import SOAPY_SDR_CS16, SOAPY_SDR_TX, SOAPY_SDR_UNDERFLOW

# ---------------------------------------------------------------------------
# Hardware & RF Timing Constants
# ---------------------------------------------------------------------------

# Pin to the specific LimeSDR Mini serial/USB bridge so SoapySDR does not
# waste time probing or accidentally bind to another SDR on the host.
DEVICE_ARGS = "driver=lime,serial=1D4C1F8F90A58D,addr=24607:1027,module=FT601"

# 12 MSPS (24 MB/s of int16 values = 48 MB/s interleaved CS16) gives Nyquist =
# 6.0 MHz, leaving just enough headroom above the 5.5 MHz FM audio subcarrier
# to avoid severe aliasing while staying manageable over USB 3.0.
FS = 12_000_000

# Standard PCM audio decoding rate requested from ffmpeg before subcarrier FM.
AUDIO_SR = 48_000

# Target pixel dimensions before stretching/sampling across each active scanline
# and active field height.
VID_W, VID_H = 640, 233

# Discrete deviation magnitudes (Hz) cycled by '-' and '='; sign is controlled
# separately by `polarity` ('p' key) so negative FM polarity is preserved.
DEV_STEPS = [1.0e6, 1.5e6, 2.0e6, 2.5e6, 3.0e6, 4.0e6, 5.0e6, 6.0e6]

# Audio subcarrier center frequencies (Hz) cycled by 'a'; 0.0 mutes audio.
AUDIO_FREQS = [5.5e6, 6.0e6, 4.5e6, 0.0]

# Vertical blanking/sync strategies cycled by 'u'.
VSYNC_MODES = ["serrated", "simple", "none"]

# ---------------------------------------------------------------------------
# Phase-to-IQ Lookup Table (LUT)
# ---------------------------------------------------------------------------
# Computing np.cos/np.sin per frame in Python adds unnecessary CPU latency.
# A power-of-two LUT lets us wrap phase indices with a cheap bitwise AND.
LUT_SIZE = 4096
LUT_MASK = LUT_SIZE - 1
_angles = np.arange(LUT_SIZE, dtype=np.float64) * (2.0 * np.pi / LUT_SIZE)

# Scaled to 22000 (well inside int16 [-32768, 32767]) to leave DAC/headroom
# margin and avoid clipping transients.
COS_I16 = np.round(22000.0 * np.cos(_angles)).astype(np.int16)
SIN_I16 = np.round(22000.0 * np.sin(_angles)).astype(np.int16)

# Float32 cosine table used when synthesizing the audio subcarrier into baseband.
COS_F32 = np.cos(_angles).astype(np.float32)

# Scale factor converting radians [0, 2*pi) into LUT indices [0, LUT_SIZE).
PHASE_TO_IDX = LUT_SIZE / (2.0 * np.pi)


def read_exact(stream, nbytes: int):
    """
    Read exactly `nbytes` from a pipe/stream, looping across short reads.

    Returns:
        bytes: Exact buffer of length `nbytes`, or None if EOF is hit before
        any/all requested bytes arrive.
    """
    buf = bytearray()
    while len(buf) < nbytes:
        chunk = stream.read(nbytes - len(buf))
        if not chunk:
            return None
        buf.extend(chunk)
    return bytes(buf)


def build_composite_frame(
    gray_u8: np.ndarray,
    line_len: int,
    total_lines: int,
    blank_val: float,
    vsync_mode: str,
):
    """
    Pack a 2D grayscale video frame into a 1D analog-style luminance raster.

    Timing proportions are scaled relative to a nominal 63.556 us NTSC line,
    then quantized to integer sample counts for the current `line_len`
    (e.g., 792 samples -> fH = 12,000,000 / 792 = 15,151.5 Hz).

    Amplitude convention (before centering around 0.5):
      - 0.0       : sync tip (deepest excursion)
      - blank_val : blanking / reference black (default 0.30 -> SYNC=30%)
      - 1.0       : peak white
    """
    sync = max(1, round(line_len * 4.7 / 63.556))
    back = max(1, round(line_len * 4.7 / 63.556))
    front = max(1, round(line_len * 1.5 / 63.556))
    active = line_len - sync - back - front
    h1 = line_len // 2
    eq = max(1, round(line_len * 2.35 / 63.556))

    # Initialize every line to blanking level with a horizontal sync pulse at
    # the start of each line.
    frame = np.full((total_lines, line_len), blank_val, dtype=np.float32)
    frame[:, :sync] = 0.0

    # Reserve 20 lines for vertical blanking interval (VBI) unless V-sync is
    # disabled completely for horizontal-only diagnostics.
    vbi_lines = 0 if vsync_mode == "none" else 20
    act_lines = total_lines - vbi_lines

    # Nearest-neighbor index maps for fast per-frame resizing into the active
    # raster window without allocating a separate image-resizing library.
    row_idx = np.linspace(0, gray_u8.shape[0] - 1, act_lines).astype(np.int32)
    col_idx = np.linspace(0, gray_u8.shape[1] - 1, active).astype(np.int32)
    scaled = (
        gray_u8[row_idx][:, col_idx].astype(np.float32)
        * ((1.0 - blank_val) / 255.0)
        + blank_val
    )
    frame[vbi_lines:, sync + back : sync + back + active] = scaled

    if vsync_mode == "serrated":
        # Equalizing pulses (narrow low pulses at 0 and mid-line) plus broad
        # serrated vertical sync pulses to preserve horizontal line edges.
        eq_line = np.full(line_len, blank_val, dtype=np.float32)
        eq_line[:eq] = 0.0
        eq_line[h1 : h1 + eq] = 0.0

        broad_line = np.zeros(line_len, dtype=np.float32)
        broad_line[h1 - sync : h1] = blank_val
        broad_line[line_len - sync : line_len] = blank_val

        frame[0:3] = eq_line
        frame[3:6] = broad_line
        frame[6:9] = eq_line
    elif vsync_mode == "simple":
        # Single wide low-going vertical sync pulse across lines 3..5; matches
        # the VSYNC=SIMPLE lock observed on the Achiever monitor.
        vsync_line = np.full(line_len, blank_val, dtype=np.float32)
        vsync_line[: line_len - sync] = 0.0
        frame[3:6] = vsync_line

    return frame.ravel()


def key_reader(key_q: queue.Queue, stop_ev: threading.Event):
    """Daemon thread that reads single characters from cbreak stdin."""
    while not stop_ev.is_set():
        ch = sys.stdin.read(1)
        if not ch:
            break
        key_q.put(ch)
        if ch == "q":
            break


def main():
    parser = argparse.ArgumentParser(
        description="Play MP4 video + 5.5 MHz FM audio subcarrier over WBFM to CRT"
    )
    parser.add_argument(
        "file", nargs="?", default="looney_tunes.mp4", help="Input video file"
    )
    # Defaults match the verified Achiever lock:
    # FREQ=910.500 MHz | fH=15151.5 Hz | fV=60.13 Hz | DEV=-2.5 MHz | GAIN=55 dB
    parser.add_argument("--freq", type=float, default=910.5e6)
    parser.add_argument("--dev", type=float, default=-2.5e6)
    parser.add_argument("--gain", type=float, default=55.0)
    args = parser.parse_args()

    # line_len = 792 -> 12,000,000 / 792 = 15,151.515 Hz (fH)
    # total_lines = 252 -> 15,151.515 / 252 = 60.125 Hz (fV, closest to 60.13 Hz)
    state = {
        "freq": args.freq,
        "line_len": 792,
        "total_lines": 252,
        "polarity": -1 if args.dev < 0 else 1,
        "dev_idx": min(
            range(len(DEV_STEPS)), key=lambda i: abs(DEV_STEPS[i] - abs(args.dev))
        ),
        "gain": args.gain,
        "blank_val": 0.30,     # SYNC=30%
        "vsync_idx": 1,        # VSYNC=SIMPLE
        "audio_idx": 0,        # 5.5 MHz subcarrier
        "audio_amp": 0.15,     # AUD=5.5M(0.15)
        "underflows": 0,       # U=0 initially
    }
    lock = threading.Lock()
    stop_ev = threading.Event()

    # Small bounded queue prevents unbounded RAM growth if ffmpeg/DSP ever
    # outpaces the SDR, while absorbing brief scheduling jitter.
    tx_q: queue.Queue = queue.Queue(maxsize=4)

    def print_status():
        with lock:
            fh = FS / state["line_len"]
            fv = fh / state["total_lines"]
            dev = DEV_STEPS[state["dev_idx"]] * state["polarity"]
            af = AUDIO_FREQS[state["audio_idx"]]
            a_str = f"{af/1e6:.1f}M({state['audio_amp']:.2f})" if af > 0 else "OFF"
            print(
                f"FREQ={state['freq']/1e6:7.3f} MHz | fH={fh:7.1f} Hz | fV={fv:5.2f} Hz | "
                f"DEV={dev/1e6:+4.1f} MHz | GAIN={state['gain']:2.0f} dB | "
                f"SYNC={int(state['blank_val']*100)}% | "
                f"VSYNC={VSYNC_MODES[state['vsync_idx']].upper():8s} | "
                f"AUD={a_str:11s} | U={state['underflows']}"
            )

    # Launch two independent ffmpeg pipelines with infinite looping so video and
    # audio stay continuously available without manual restarts.
    init_fps = (FS / state["line_len"]) / state["total_lines"]
    v_proc = subprocess.Popen(
        [
            "ffmpeg",
            "-loglevel",
            "error",
            "-stream_loop",
            "-1",
            "-i",
            args.file,
            "-vf",
            f"scale={VID_W}:{VID_H}:flags=bilinear,format=gray",
            "-r",
            f"{init_fps:.3f}",
            "-f",
            "rawvideo",
            "-pix_fmt",
            "gray",
            "-",
        ],
        stdout=subprocess.PIPE,
    )
    a_proc = subprocess.Popen(
        [
            "ffmpeg",
            "-loglevel",
            "error",
            "-stream_loop",
            "-1",
            "-i",
            args.file,
            "-vn",
            "-ac",
            "1",
            "-ar",
            str(AUDIO_SR),
            "-f",
            "f32le",
            "-",
        ],
        stdout=subprocess.PIPE,
    )

    # Configure LimeSDR Mini TX channel and analog filter bandwidth.
    sdr = SoapySDR.Device(DEVICE_ARGS)
    if "BAND2" in sdr.listAntennas(SOAPY_SDR_TX, 0):
        sdr.setAntenna(SOAPY_SDR_TX, 0, "BAND2")
    sdr.setSampleRate(SOAPY_SDR_TX, 0, FS)
    sdr.setBandwidth(SOAPY_SDR_TX, 0, 15_000_000)
    sdr.setFrequency(SOAPY_SDR_TX, 0, state["freq"])
    sdr.setGain(SOAPY_SDR_TX, 0, state["gain"])

    tx = sdr.setupStream(SOAPY_SDR_TX, SOAPY_SDR_CS16, [0])
    sdr.activateStream(tx)
    mtu = sdr.getStreamMTU(tx)
    mtu = mtu if mtu > 0 else 4096

    def producer():
        """
        Pulls one decoded video frame + matching PCM audio slice, builds the
        composite baseband, adds optional FM subcarrier audio, integrates RF
        phase continuously across frame boundaries, and enqueues CS16 I/Q.
        """
        rf_phase_last = 0.0
        aud_phase_last = 0.0
        aud_frac = 0.0  # Fractional PCM sample accumulator to prevent drift.
        frame_bytes = VID_W * VID_H

        while not stop_ev.is_set():
            raw_v = read_exact(v_proc.stdout, frame_bytes)
            if raw_v is None:
                stop_ev.set()
                break
            gray = np.frombuffer(raw_v, dtype=np.uint8).reshape((VID_H, VID_W))

            # Snapshot mutable tuning parameters atomically for this frame.
            with lock:
                line_len = state["line_len"]
                total_lines = state["total_lines"]
                blank_val = state["blank_val"]
                vsync_mode = VSYNC_MODES[state["vsync_idx"]]
                dev_hz = DEV_STEPS[state["dev_idx"]] * state["polarity"]
                aud_freq = AUDIO_FREQS[state["audio_idx"]]
                aud_amp = state["audio_amp"]

            comp = build_composite_frame(gray, line_len, total_lines, blank_val, vsync_mode)
            n_rf = len(comp)

            # Match decoded audio duration to this frame's exact RF sample count.
            exact_aud = n_rf * (AUDIO_SR / FS) + aud_frac
            n_aud = int(exact_aud)
            aud_frac = exact_aud - n_aud
            raw_a = read_exact(a_proc.stdout, n_aud * 4) if n_aud > 0 else b""
            if raw_a is None or len(raw_a) < n_aud * 4:
                aud_pcm = np.zeros(max(1, n_aud), dtype=np.float32)
            else:
                aud_pcm = np.frombuffer(raw_a, dtype=np.float32)

            # Center luminance around 0.0 so zero deviation sits at carrier center.
            baseband = comp - 0.5

            if aud_freq > 0.0 and aud_amp > 0.0:
                # Nearest-index upsampling from 48 kHz to 12 MHz, then narrow FM
                # modulation (+/-50 kHz) onto the audio subcarrier (e.g. 5.5 MHz).
                idx_a = (np.arange(n_rf, dtype=np.int64) * len(aud_pcm)) // n_rf
                aud_up = aud_pcm[idx_a]
                dphi_a = (2.0 * np.pi / FS) * (aud_freq + 50_000.0 * aud_up)
                phi_a = aud_phase_last + np.cumsum(dphi_a, dtype=np.float64)
                aud_phase_last = float(phi_a[-1] % (2.0 * np.pi))
                idx_lut_a = (phi_a * PHASE_TO_IDX).astype(np.int64) & LUT_MASK
                baseband += aud_amp * COS_F32[idx_lut_a]

            # Main RF WBFM phase integration with continuous carry-over.
            dphi_rf = (2.0 * np.pi * dev_hz / FS) * baseband.astype(np.float64)
            phi_rf = rf_phase_last + np.cumsum(dphi_rf)
            rf_phase_last = float(phi_rf[-1] % (2.0 * np.pi))

            # Interleave I and Q int16 samples: [I0, Q0, I1, Q1, ...].
            idx_lut = (phi_rf * PHASE_TO_IDX).astype(np.int64) & LUT_MASK
            iq = np.empty(2 * n_rf, dtype=np.int16)
            iq[0::2] = COS_I16[idx_lut]
            iq[1::2] = SIN_I16[idx_lut]

            while not stop_ev.is_set():
                try:
                    tx_q.put(iq, timeout=0.1)
                    break
                except queue.Full:
                    continue

    def writer():
        """Drains queued CS16 buffers into SoapySDR writeStream() in MTU blocks."""
        writes = 0
        while not stop_ev.is_set():
            try:
                iq = tx_q.get(timeout=0.1)
            except queue.Empty:
                continue
            total = len(iq) // 2
            sent = 0
            while sent < total and not stop_ev.is_set():
                n = min(mtu, total - sent)
                sr = sdr.writeStream(
                    tx, [iq[2 * sent : 2 * (sent + n)]], n, timeoutUs=500000
                )
                if sr.ret > 0:
                    sent += sr.ret
                elif sr.ret < 0:
                    print("TX err:", sr.ret)
                    break
                writes += 1
                # Poll stream status occasionally rather than every packet to
                # keep USB throughput high.
                if writes % 512 == 0:
                    try:
                        st = sdr.readStreamStatus(tx, timeoutUs=0)
                        if st.ret == SOAPY_SDR_UNDERFLOW:
                            with lock:
                                state["underflows"] += 1
                    except Exception:
                        pass

    print("Controls:")
    print("  h / j : fH down/up (~19 Hz)           k / l : fV down/up (more/fewer lines)")
    print("  u     : VSYNC (serrated/simple/none)   s : Sync depth (30% / 45%)")
    print("  a     : Audio (5.5 / 6.0 / 4.5 / OFF)  z / x : Audio level down/up")
    print("  - / = : Dev 1.0 to 6.0 MHz             p : Flip FM polarity (+/-)")
    print("  , / . : Freq -/+ 0.1 MHz               v / b : Gain -/+ 5 dB | q : Quit")
    print_status()

    t_prod = threading.Thread(target=producer, daemon=True)
    t_writ = threading.Thread(target=writer, daemon=True)
    t_prod.start()
    t_writ.start()

    # Switch terminal to cbreak mode so single-key tuning works immediately;
    # always restore original termios settings in `finally`.
    is_tty = sys.stdin.isatty()
    old_term = termios.tcgetattr(sys.stdin.fileno()) if is_tty else None
    key_q: queue.Queue = queue.Queue()
    if is_tty:
        tty.setcbreak(sys.stdin.fileno())
        threading.Thread(target=key_reader, args=(key_q, stop_ev), daemon=True).start()

    try:
        while not stop_ev.is_set():
            try:
                ch = key_q.get(timeout=0.1)
            except queue.Empty:
                continue
            with lock:
                if ch == "q":
                    stop_ev.set()
                    break
                elif ch == "h":
                    state["line_len"] = min(840, state["line_len"] + 1)
                elif ch == "j":
                    state["line_len"] = max(720, state["line_len"] - 1)
                elif ch == "k":
                    state["total_lines"] = min(320, state["total_lines"] + 1)
                elif ch == "l":
                    state["total_lines"] = max(220, state["total_lines"] - 1)
                elif ch == "u":
                    state["vsync_idx"] = (state["vsync_idx"] + 1) % len(VSYNC_MODES)
                elif ch == "s":
                    state["blank_val"] = 0.45 if state["blank_val"] < 0.35 else 0.30
                elif ch == "a":
                    state["audio_idx"] = (state["audio_idx"] + 1) % len(AUDIO_FREQS)
                elif ch == "z":
                    state["audio_amp"] = max(0.05, round(state["audio_amp"] - 0.05, 2))
                elif ch == "x":
                    state["audio_amp"] = min(0.45, round(state["audio_amp"] + 0.05, 2))
                elif ch == "-":
                    state["dev_idx"] = max(0, state["dev_idx"] - 1)
                elif ch == "=":
                    state["dev_idx"] = min(len(DEV_STEPS) - 1, state["dev_idx"] + 1)
                elif ch == "p":
                    state["polarity"] *= -1
                elif ch == ",":
                    state["freq"] -= 0.1e6
                    sdr.setFrequency(SOAPY_SDR_TX, 0, state["freq"])
                elif ch == ".":
                    state["freq"] += 0.1e6
                    sdr.setFrequency(SOAPY_SDR_TX, 0, state["freq"])
                elif ch == "v":
                    state["gain"] = max(10.0, state["gain"] - 5.0)
                    sdr.setGain(SOAPY_SDR_TX, 0, state["gain"])
                elif ch == "b":
                    state["gain"] = min(65.0, state["gain"] + 5.0)
                    sdr.setGain(SOAPY_SDR_TX, 0, state["gain"])
                else:
                    continue
            print_status()
    except KeyboardInterrupt:
        stop_ev.set()
    finally:
        stop_ev.set()
        if is_tty and old_term is not None:
            termios.tcsetattr(sys.stdin.fileno(), termios.TCSADRAIN, old_term)
        for p in (v_proc, a_proc):
            try:
                p.terminate()
            except Exception:
                pass
        sdr.deactivateStream(tx)
        sdr.closeStream(tx)


if __name__ == "__main__":
    main()
