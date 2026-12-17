# Usage: source ./env.sh   — puts the local particle CLI and Python venv on PATH.
_here="$(cd "$(dirname "${BASH_SOURCE[0]:-$0}")" && pwd)"
export PATH="$_here/node_modules/.bin:$PATH"
[ -f "$_here/.venv/bin/activate" ] && . "$_here/.venv/bin/activate"
unset _here
