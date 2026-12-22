#!/bin/sh
cd "$(dirname "$0")" || exit 1
export PATH="/opt/homebrew/bin:/usr/local/bin:$PATH"
for py in /opt/homebrew/bin/python3 /usr/local/bin/python3 python3; do
    if command -v "$py" >/dev/null 2>&1; then
        exec "$py" "$(dirname "$0")/cith_launcher.py" "$@"
    fi
done
echo "Python 3.10+ is required. Install it from https://www.python.org/ or 'brew install python'."
read -r _
exit 1
