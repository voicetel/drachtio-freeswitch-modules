#!/usr/bin/env bash
# Run mod_deepgram_transcribe in a real FreeSWITCH against a local stand-in for
# api.deepgram.com. See README.md.
#
#   FS_IMAGE=<image> tests/e2e/run.sh              plain
#   FS_IMAGE=<image> SANITIZE=1 tests/e2e/run.sh   module under ASan/UBSan/LSan
set -eu
: "${FS_IMAGE:?set FS_IMAGE to an image with FreeSWITCH in /usr/local/freeswitch}"
root=$(cd "$(dirname "$0")/../.." && pwd)
# no network: the hosts entry plus the throwaway certificate make the mock the
# only api.deepgram.com the module can reach. SYS_PTRACE is for LeakSanitizer.
exec docker run --rm --network none --cap-add SYS_PTRACE \
  --add-host api.deepgram.com:127.0.0.1 -e SANITIZE="${SANITIZE:-}" \
  -v "${MODULE_SRC:-$root/modules/mod_deepgram_transcribe}:/src:ro" \
  -v "$root/tests/e2e:/e2e:ro" --entrypoint bash "$FS_IMAGE" /e2e/container.sh
