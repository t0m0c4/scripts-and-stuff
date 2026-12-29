# Running the Achiever 900 MHz WBFM CRT Scripts on a New Computer

This guide lists everything required to set up a fresh Linux machine (tested on Ubuntu/Debian) to run `fm_tv_test.py`, `fm_tv_play.py`, and `mute_static.py` with a LimeSDR Mini and an Achiever 900 MHz receiver monitor.

## 1. Hardware Requirements
- **SDR:** LimeSDR Mini (USB 3.0) with a TX antenna connected to **TX1_2 / BAND2** (the scripts explicitly select `BAND2` when available).
- **Host Port:** A native **USB 3.0** port and cable (required for 10–16 MSPS interleaved `CS16` streaming without constant underflows).
- **Receiver:** Achiever 900 MHz analog CRT receiver monitor (set to the locked channel, e.g., Channel A).
- **Media (for `fm_tv_play.py`):** A local video/audio file such as `looney_tunes.mp4`.

## 2. Operating System & System Packages
Install SoapySDR, the LimeSuite SoapySDR support module, `ffmpeg`, and Python 3 bindings:

```bash
sudo apt update
sudo apt install -y \
  python3 \
  python3-numpy \
  python3-soapysdr \
  soapysdr-tools \
  soapysdr-module-lms7 \
  ffmpeg
```

> **Note on custom builds:** If your LimeSDR Mini uses a source-built LimeSuite/SoapySDR plugin outside `/usr/lib`, verify `SoapySDRUtil --find` sees the board before running Python, or export `SOAPY_SDR_PLUGIN_PATH` as needed.

## 3. USB / udev Permissions
Ensure your user account can access the LimeSDR Mini over USB without needing `sudo` (which can strip environment variables):

1. Check that udev rules for LimeSDR/FT601 are installed (typically under `/etc/udev/rules.d/` or `/lib/udev/rules.d/`).
2. Add your user to the `plugdev` group if not already present:
   ```bash
   sudo usermod -aG plugdev "$USER"
   ```
3. Reload udev rules and replug the LimeSDR Mini:
   ```bash
   sudo udevadm control --reload-rules && sudo udevadm trigger
   ```

## 4. Script Files to Copy
Copy the scripts you want to use onto the new machine:
- `fm_tv_test.py` — Interactive WBFM/AM bar, grid, and sync-lock tuner.
- `fm_tv_play.py` — Loops an MP4 video + 5.5 MHz FM audio subcarrier over WBFM.
- `mute_static.py` — Transmits a quiet carrier (and optional 5.5 MHz subcarrier) to capture/mute FM static.

### Device Serial Check
The scripts hardcode `DEVICE_ARGS` for a specific LimeSDR Mini serial (`1D4C1F8F90A58D`). If you use a **different** LimeSDR Mini on the new computer:
1. Run `SoapySDRUtil --find` to get the new `serial` (and `addr` if different).
2. Update `DEVICE_ARGS` in each script to match.

## 5. Verification Steps (Before Streaming)
1. Confirm no stale SDR/streaming processes are running:
   ```bash
   pgrep -a -f "hacktv|fm_tv_|mute_static" || true
   ```
2. Confirm SoapySDR enumerates the LimeSDR Mini:
   ```bash
   SoapySDRUtil --find
   python3 -c "import SoapySDR; print(SoapySDR.Device.enumerate())"
   ```
3. Confirm `ffmpeg` is available:
   ```bash
   ffmpeg -version | head -n 1
   ```

## 6. Running the Scripts

### Play Video + 5.5 MHz Audio (`fm_tv_play.py`)
```bash
python3 fm_tv_play.py looney_tunes.mp4
```
Default parameters in the script:
- `FREQ = 910.500 MHz`
- `fH ≈ 15,151.5 Hz` (`line_len = 792` at `12 MSPS`)
- `fV ≈ 60.13 Hz` (`total_lines = 252`)
- `DEV = -2.5 MHz` (negative FM polarity)
- `GAIN = 55 dB`
- `SYNC = 30%`, `VSYNC = SIMPLE`, `AUD = 5.5M(0.15)`

### Mute Static / Carrier Test (`mute_static.py`)
```bash
python3 mute_static.py --freq 910.5e6 --gain 55
```

### Sync & Polarity Tuner (`fm_tv_test.py`)
```bash
python3 fm_tv_test.py --freq 910.5e6 --dev -2.5e6 --gain 55
```

## 7. Quick Troubleshooting
- **`SoapySDR::Device::make() no match`:** Another app (such as `hacktv`) holds the USB handle, the serial in `DEVICE_ARGS` doesn't match, or `sudo` stripped plugin paths.
- **Frequent `U` (underflows) or horizontal step jumps:** Move to a native USB 3.0 port, close heavy background tasks, or avoid running multiple SDR processes at once.
- **Inverted brightness / won't lock sync:** Flip FM polarity (`p` in interactive scripts or negate `--dev`).