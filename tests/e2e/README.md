# End-to-end test: mod_deepgram_transcribe in FreeSWITCH

Builds the module, loads it into a real FreeSWITCH, places loopback calls and
drives the API over the event socket. A local TLS server stands in for
`api.deepgram.com`; the container has no network.

```sh
FS_IMAGE=<image> tests/e2e/run.sh              # plain
FS_IMAGE=<image> SANITIZE=1 tests/e2e/run.sh   # module under ASan/UBSan/LSan
```

`FS_IMAGE` needs FreeSWITCH installed in `/usr/local/freeswitch` with its headers
and mod_loopback, mod_event_socket and mod_tone_stream, plus g++, pkg-config,
python3, openssl and the libwebsockets and speexdsp development packages. The
image from the Docker build in [`docs/TESTING.md`](../../docs/TESTING.md)
(layer 3) is meant to fit.

## What it checks

- Flux: request path, event delivery, 80 ms chunks, the flush of a partial chunk
  before `CloseStream`, refused starts, a refused upgrade, far-end drop
- 40 rapid restarts, and 16 kHz audio through the resampler
- nova-3 mono and stereo: unchanged request and per-frame audio

## What it does not

- Deepgram itself. The stand-in follows the published contract, so it cannot show
  where the service differs.
- Data races in the glue. That needs FreeSWITCH built with TSan; `tests/soak`
  covers the transport.

## Traps

- A stereo capture of a parked call sends nothing: a parked leg has no write
  audio. The stereo case runs audio on both sides for that reason.
- `loopback_initial_codec` set in the originate string is applied too late, so
  the 16 kHz case sets it globally and checks the log for the resampler.
- Prove it by negation after changing it. `MODULE_SRC=<copy>` runs a modified
  copy of the module: removing the flush in `audio_pipe.cpp` must fail "a partial
  tail chunk was flushed", and a planted overflow or leak must fail `SANITIZE=1`.
