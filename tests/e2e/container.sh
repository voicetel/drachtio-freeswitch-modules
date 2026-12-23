#!/usr/bin/env bash
# Runs inside the FreeSWITCH container (started by run.sh): build, install, test.
set -e
FS=/usr/local/freeswitch
SAN=""
[ -n "${SANITIZE:-}" ] && SAN="-fsanitize=address,undefined -fno-omit-frame-pointer"
cp -r /src /build && cd /build
flags="$SAN -fPIC -g -O2 -Wall $(pkg-config --cflags libwebsockets) -I$FS/include/freeswitch"
gcc $flags -c mod_deepgram_transcribe.c
for f in dg_transcribe_glue audio_pipe parser; do g++ -std=c++11 $flags -c $f.cpp; done
g++ $SAN -shared -o $FS/lib/freeswitch/mod/mod_deepgram_transcribe.so ./*.o \
  -L$FS/lib -lfreeswitch $(pkg-config --libs libwebsockets) -lspeexdsp
if [ -n "$SAN" ]; then
  gcc -shared -fPIC -o /build/leakcheck.so /e2e/leakcheck.c
  export FS_PRELOAD="$(gcc -print-file-name=libasan.so) $(gcc -print-file-name=libubsan.so) /build/leakcheck.so"
fi

rc=0
python3 /e2e/run.py || rc=1
if [ -n "$SAN" ]; then
  echo "== sanitizer"
  if grep -E 'AddressSanitizer|LeakSanitizer|runtime error' /t/out.log; then
    grep -A25 -E 'ERROR: (Address|Leak)Sanitizer|runtime error' /t/out.log | head -120; rc=1
  fi
  grep 'LEAKCHECK ran rc=0' /t/out.log || { echo "FAIL: leak check did not run clean"; rc=1; }
fi
[ $rc -eq 0 ] && echo "E2E PASS" || echo "E2E FAIL"
exit $rc
