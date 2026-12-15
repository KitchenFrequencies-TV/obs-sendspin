"""End-to-end check: a real aiosendspin client (what LedFx uses) against our server.

Run the test server first, then:
    uv run --python 3.12 --with 'aiosendspin==9.1.1' tests/e2e_client.py ws://127.0.0.1:8927/sendspin

Pass --expect-freq to check the tone frequency (default 440 Hz).
"""

import argparse
import asyncio
import dataclasses
import struct
import sys

from aiosendspin.client import SendspinClient
from aiosendspin.models import AudioCodec, Roles
from aiosendspin.models.player import ClientHelloPlayerSupport, SupportedAudioFormat
from aiosendspin.noise import Identity, InMemoryClientPairingStore


async def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("url")
    ap.add_argument("--seconds", type=float, default=3.0)
    ap.add_argument("--expect-freq", type=float, default=440.0)
    args = ap.parse_args()

    store = InMemoryClientPairingStore()
    cfg = await store.get_pairing_config()
    await store.store_pairing_config(dataclasses.replace(cfg, unpaired_access_enabled=True))

    # Same hello LedFx sends: mono 48 kHz 16-bit PCM.
    client = SendspinClient(
        identity=Identity.generate(),
        client_name="e2e-test",
        roles=[Roles.PLAYER, Roles.METADATA],
        pairing_store=store,
        player_support=ClientHelloPlayerSupport(
            supported_formats=[
                SupportedAudioFormat(codec=AudioCodec.PCM, channels=1, sample_rate=48000, bit_depth=16)
            ],
            buffer_capacity=384000,
            supported_commands=[],
        ),
    )

    chunks: list[tuple[int, bytes]] = []
    formats = set()

    def on_chunk(ts: int, data: bytes, fmt, *_send_ahead) -> None:  # aiosendspin>=10 adds send_ahead
        chunks.append((ts, data))
        formats.add((fmt.codec, fmt.pcm_format.sample_rate, fmt.pcm_format.channels, fmt.pcm_format.bit_depth))

    client.add_audio_chunk_listener(on_chunk)
    await client.connect(args.url)
    await asyncio.sleep(args.seconds)
    await client.disconnect()

    failures = []
    if not chunks:
        print("FAIL: no audio chunks received")
        return 1
    if formats != {(AudioCodec.PCM, 48000, 1, 16)}:
        failures.append(f"unexpected formats {formats}")

    ts = [t for t, _ in chunks]
    if any(b <= a for a, b in zip(ts, ts[1:])):
        failures.append("timestamps not strictly increasing")
    gaps = [b - a for a, b in zip(ts, ts[1:])]
    # 1024 frames at 48 kHz = 21333 us
    if gaps and not all(21000 <= g <= 21700 for g in gaps):
        failures.append(f"unexpected timestamp gaps: min={min(gaps)} max={max(gaps)}")

    pcm = b"".join(d for _, d in chunks)
    samples = struct.unpack(f"<{len(pcm) // 2}h", pcm)
    secs = len(samples) / 48000
    crossings = sum(1 for a, b in zip(samples, samples[1:]) if a < 0 <= b)
    freq = crossings / secs
    peak = max(abs(s) for s in samples)
    print(f"chunks={len(chunks)} audio={secs:.2f}s freq~{freq:.1f}Hz peak={peak} formats={formats}")
    if abs(freq - args.expect_freq) > args.expect_freq * 0.05:
        failures.append(f"frequency {freq:.1f} Hz, expected ~{args.expect_freq}")
    if secs < args.seconds * 0.5:
        failures.append(f"only {secs:.2f}s of audio in {args.seconds}s")

    for f in failures:
        print("FAIL:", f)
    if not failures:
        print("PASS")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(asyncio.run(main()))
