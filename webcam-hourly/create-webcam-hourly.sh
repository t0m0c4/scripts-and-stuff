mkdir -p ~/webcam-hourly/systemd
cat <<'EOF' > ~/webcam-hourly/webcam-hourly.sh
#!/usr/bin/env bash
set -euo pipefail

OUT_DIR="/var/lib/webcam-captures"
mkdir -p "$OUT_DIR"

# Ottawa, ON coordinates
LAT="45.4215"
LON="-75.6972"

SUN_JSON=$(curl -fsS "https://api.open-meteo.com/v1/forecast?latitude=${LAT}&longitude=${LON}&daily=sunrise,sunset&timezone=auto&forecast_days=1")
NOW_EPOCH=$(date +%s)
SUNRISE_EPOCH=$(date -d "$(echo "$SUN_JSON" | python3 -c 'import sys,json; d=json.load(sys.stdin)["daily"]; print(d["sunrise"][0])')" +%s)
SUNSET_EPOCH=$(date -d "$(echo "$SUN_JSON" | python3 -c 'import sys,json; d=json.load(sys.stdin)["daily"]; print(d["sunset"][0])')" +%s)

if (( NOW_EPOCH < SUNRISE_EPOCH || NOW_EPOCH > SUNSET_EPOCH )); then
  exit 0
fi

STAMP=$(date +%Y-%m-%d_%H-%M-%S)
fswebcam -d /dev/video0 -r 1280x720 -S 5 --no-banner "$OUT_DIR/photo_${STAMP}.jpg"
EOF
chmod +x ~/webcam-hourly/webcam-hourly.sh

cat <<'EOF' > ~/webcam-hourly/systemd/webcam-hourly.service
[Unit]
Description=Capture hourly webcam photo during daylight

[Service]
Type=oneshot
ExecStart=/usr/local/bin/webcam-hourly.sh
EOF

cat <<'EOF' > ~/webcam-hourly/systemd/webcam-hourly.timer
[Unit]
Description=Run webcam capture hourly

[Timer]
OnCalendar=*-*-* *:00:00
Persistent=true

[Install]
WantedBy=timers.target
EOF

cat <<'EOF' > ~/webcam-hourly/README.md
# Webcam Hourly Daylight Capture

Captures a frame from `/dev/video0` every hour between sunrise and sunset on Ubuntu using `fswebcam` and a `systemd` timer.

## Install
```bash
sudo cp webcam-hourly.sh /usr/local/bin/webcam-hourly.sh
sudo chmod +x /usr/local/bin/webcam-hourly.sh
sudo cp systemd/webcam-hourly.service systemd/webcam-hourly.timer /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now webcam-hourly.timer