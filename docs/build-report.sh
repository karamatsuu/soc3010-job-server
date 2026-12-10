#!/bin/sh
# Print docs/report.html to report.pdf with headless Chrome/Chromium.
#   sh docs/build-report.sh          (CHROME=/path/to/chrome to pick one)
cd "$(dirname "$0")/.." || exit 1

for b in "$CHROME" \
         "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome" \
         google-chrome google-chrome-stable chromium chromium-browser; do
    [ -n "$b" ] && command -v "$b" > /dev/null 2>&1 && break
    b=
done
if [ -z "$b" ]; then
    echo "build-report: no Chrome or Chromium found; set CHROME=" >&2
    exit 1
fi

"$b" --headless --disable-gpu --no-pdf-header-footer \
     --print-to-pdf=report.pdf "file://$PWD/docs/report.html" 2> /dev/null
if command -v pdfinfo > /dev/null; then
    pdfinfo report.pdf | grep Pages
fi
