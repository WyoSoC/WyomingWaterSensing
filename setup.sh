#!/usr/bin/env bash
# One-time (per machine) setup for the Particle Muon dev environment.
# Works on macOS and Linux. Safe to re-run.
set -euo pipefail
cd "$(dirname "$0")"

# node_modules and .venv contain OS-specific native binaries, so each machine
# builds its own. Tell Dropbox not to sync them (before they get filled).
dropbox_ignore() {
  mkdir -p "$1"
  case "$(uname -s)" in
    Darwin) xattr -w com.dropbox.ignored 1 "$1" ;;
    Linux)  if command -v attr >/dev/null; then attr -q -s com.dropbox.ignored -V 1 "$1";
            else setfattr -n user.com.dropbox.ignored -v 1 "$1" 2>/dev/null || \
                 echo "warn: install 'attr' to keep $1 out of Dropbox"; fi ;;
  esac
}
dropbox_ignore node_modules
dropbox_ignore .venv

command -v node >/dev/null || { echo "Node.js >= 20 is required (brew install node / apt install nodejs npm)"; exit 1; }

echo "==> Installing particle-cli (local, in node_modules)"
npm ci --no-audit --no-fund

echo "==> Creating Python venv with pyserial"
if [ ! -x .venv/bin/python ]; then
  # A venv copied from another OS will not run: rebuild it.
  rm -rf .venv/*; python3 -m venv .venv
fi
.venv/bin/pip install -q --upgrade pip -r requirements.txt

if [ "$(uname -s)" = Linux ] && [ ! -f /etc/udev/rules.d/50-particle.rules ]; then
  echo "==> Installing udev rules so Particle devices work without sudo (needs sudo once)"
  sudo cp udev/50-particle.rules /etc/udev/rules.d/
  sudo udevadm control --reload-rules && sudo udevadm trigger
  echo "    Replug the board. If serial still fails: sudo usermod -aG dialout \$USER (then log out/in)"
fi

echo
echo "Done. Run:  source ./env.sh   then   particle usb list"
