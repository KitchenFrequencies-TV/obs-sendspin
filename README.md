# obs-sendspin

An OBS Studio plugin that streams OBS audio (track 1 by default) over the
[Sendspin](https://www.sendspin-audio.com/) protocol, so any Sendspin player can
receive it on the local network, for example [LedFx](https://www.ledfx.app/) for
audio-reactive LED effects driven by your stream audio.

The plugin runs a small Sendspin server inside OBS:

- WebSocket on `ws://<your-ip>:8927/sendspin`. It is advertised over mDNS as
  `_sendspin-server._tcp` on macOS and on Linux with avahi-compat.
- Encrypted with Noise `KKpsk2` (25519/ChaChaPoly/SHA256), as Sendspin requires.
  Clients connect with *unpaired access*.
- Uncompressed 16-bit PCM at 48 kHz, mono or stereo depending on what the client asks for.
- Works with both protocol generations: aiosendspin 9.x, which LedFx 2.2.x uses, and the
  current spec (rc1+).

> Status: early. Requires OBS 31.1 or newer. Tested on macOS (Apple Silicon) with OBS 33 and LedFx 2.2.1.

## Install

Download the package for your OS from the [Releases](https://github.com/KitchenFrequencies-TV/obs-sendspin/releases)
page (macOS `.pkg`, Windows installer/`.zip`, Ubuntu `.deb`), or build it yourself (see below).
A manual macOS install is copying `obs-sendspin.plugin` to
`~/Library/Application Support/obs-studio/plugins/`.

Restart OBS. The OBS log should contain:

```
[obs-sendspin] listening on ws://0.0.0.0:8927/sendspin (server_id ...)
[obs-sendspin] streaming audio track 1
```

## Connect a client (LedFx example)

LedFx **2.2.1 or newer** is required. 2.2.0 has a broken Sendspin implementation.

1. In LedFx go to **Settings → Features → Sendspin → Manage**, then click **Auto-discover**
   or **Add server** with `ws://<obs-machine-ip>:8927/sendspin`.
2. Select the server under **Settings → Audio**.

Clients connect and stream immediately. Nothing needs to be started in OBS.

## Configuration

Open **Tools → Sendspin Settings** in OBS. The dialog shows the URLs clients can use and the
connected clients, and changes apply immediately (the server restarts; clients reconnect).

Settings are stored in `plugin_config/obs-sendspin/config.json` inside the OBS config directory
(on macOS `~/Library/Application Support/obs-studio/`). You can also edit it while OBS is closed:

| key           | default | meaning                                                        |
|---------------|---------|----------------------------------------------------------------|
| `enabled`     | `true`  | start the server when OBS loads                                |
| `port`        | `8927`  | TCP port                                                       |
| `name`        | `OBS`   | server name shown to clients / mDNS                            |
| `mix`         | `0`     | OBS audio track to send (0 = track 1 … 5 = track 6)            |
| `lead_ms`     | `300`   | how far ahead audio is scheduled; raised automatically if a client needs more |
| `mdns`        | `true`  | advertise via mDNS                                             |
| `private_key` | random  | server identity (X25519); keep it so clients see a stable server |

Latency: clients play, or visualise, audio `lead_ms` after OBS mixes it. That keeps
players in sync with each other, but your LEDs trail OBS by that amount.

## Build

The project uses the official [obs-plugintemplate](https://github.com/obsproject/obs-plugintemplate)
build system. CMake downloads the matching OBS sources and prebuilt dependencies (Qt 6 included)
automatically. Requirements: CMake 3.28–3.30, plus Xcode 16 on macOS, Visual Studio 2022 on Windows,
or GCC/Clang with `ninja` on Ubuntu.

```sh
cmake --preset macos            # or windows-x64, ubuntu-x86_64
cmake --build --preset macos
```

**macOS without Xcode** (Command Line Tools only): a development build against your installed
`/Applications/OBS.app`, for local testing. It is not for distribution (single architecture, unsigned):

```sh
cmake -S dev/macos -B dev/macos/build -G Ninja
cmake --build dev/macos/build
cp -R dev/macos/build/obs-sendspin.plugin ~/Library/Application\ Support/obs-studio/plugins/
```

Pushing a semver tag (e.g. `0.1.0`) makes GitHub Actions build all platforms and create a draft
release. Code must pass `clang-format` 19.1.1 and `gersemi`, which CI checks.

The Sendspin server itself (`src/sendspin/`) has no OBS dependency. To build just it and the
standalone test server, with any generator and no Xcode:

```sh
cmake -S tools -B tools/build -G Ninja && cmake --build tools/build
```

## Testing

**Without OBS.** `sendspin-test-server` (built from `tools/`, see above) is the same server, fed with a test tone:

```sh
tests/run_e2e.sh        # real aiosendspin clients (9.1.1 and 14.x) verify handshake, format, timing, 440 Hz tone
```

**With LedFx in Docker:**

```sh
tools/build/sendspin-test-server --beat --freq 80    # 120 BPM pulse, easy to see on LEDs
docker compose -f tests/docker-compose.ledfx.yml up -d
# add ws://host.docker.internal:8927/sendspin in LedFx (see compose file), select it as audio input
```

## Limitations / roadmap

- PCM only; no FLAC/Opus encoding. No resampling, so the client must accept 48 kHz.
- ChaChaPoly cipher suite only (AES-GCM not implemented); all known clients default to ChaChaPoly.
- No Sendspin pairing; clients must allow unpaired access (LedFx does).
- No mDNS on Windows yet; enter the URL manually.
- Only macOS has been tested so far; Windows/Linux builds are untested.

## License

GPL-2.0-or-later (it links libobs). Bundled/fetched third-party code:
[Monocypher](https://monocypher.org/) (BSD-2-Clause / CC0),
[IXWebSocket](https://github.com/machinezone/IXWebSocket) (BSD-3-Clause),
[nlohmann/json](https://github.com/nlohmann/json) (MIT).
