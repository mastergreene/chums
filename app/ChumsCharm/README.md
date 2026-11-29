# Chums Charm: an agent on the Waveshare ESP32-S3-Touch-LCD-1.85B

Firmware that turns the Waveshare ESP32-S3-Touch-LCD-1.85B into a Chums device for one agent, Garfield by default.
Hold the screen (or BOOT) to talk. Let go to send. The hub transcribes the clip, the agent answers, and the board shows
the answer and says it in the agent's voice.

Status: written for the board but not yet built or run on one. Build errors and hardware problems are expected on the
first try; report them with the `idf.py monitor` output.

## What it borrows from Muse

The [Muse Gadget SDK](https://github.com/facebookincubator/muse-gadget-sdk) (Apache-2.0) already supports this board.
Chums Charm takes from it:

| From the SDK | Here |
| --- | --- |
| The 1.85B board file: pins, the ST77916 panel's two init sequences (from Waveshare's BSP), the ES8311/ES7210 codec setup, the BQ27220 battery reading | `main/board.c`, `main/waveshare_185b_init.h` |
| The sdkconfig for the board: 16 MB flash, 8 MB octal PSRAM, TLS buffers in PSRAM | `sdkconfig.defaults` |
| The home screen's layout and palette: battery at the top, the time, a state line, the character at about half the screen with a hold region over it, the mic ring on the rim, a caption below; the 250 ms hold before talking | `main/ui.c` |

It does not take Muse's runtime, its pairing, its servers or the Muse character. The board talks only to your Chums
hub, and the character is Chums's Garfield (`tools/charm-sprites.mjs` draws it from the Android rig's shapes).

## What it shows

| Garfield | When |
| --- | --- |
| Outline, breathing | the hub can't be reached, or the agent isn't running |
| Idle, blinking | the agent is idle; tap it and it blinks |
| Ears up, big eyes, the mic ring on the rim | you hold the screen or BOOT |
| An orange arc lapping the rim | your clip is on its way, or the agent works |
| Happy eyes, talking, a hop and a bubble | a reply arrives and plays |
| Ears and tail up, a blue ring | the agent is blocked or needs you; with a house over its head and a card (Allow, Deny) for an approval |

The caption under it is the agent's latest line, or what you said. Replies to what you said on the board are said on
the board. Replies to the watch or the iPhone are shown here but not said here.

## Set it up

You need the hub running with Tailscale Funnel (steps 1 to 5 of [docs/setup.md](../../docs/setup.md)), a 2.4 GHz
Wi-Fi network, a USB-C data cable, and ESP-IDF v6.0 or v5.5
([install guide](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/get-started/)).

1. Add the agent to `~/.chums/agents.json` if it isn't there. [docs/other-agents.md](../../docs/other-agents.md) shows
   a Garfield entry. Restart the hub and run `bin/chums-doctor`: section 3 checks the file.
2. Back up the firmware on the board (Muse, or Waveshare's), so you can put it back:

   ```bash
   esptool.py --chip esp32s3 read_flash 0 0x1000000 charm-backup.bin
   ```

3. Write the board's config. It asks for the Wi-Fi network and its password, and writes
   `app/ChumsCharm/main/charm_config.h` (git-ignored: it holds the watch token and the Wi-Fi password):

   ```bash
   tools/gen-charm-config.sh garfield
   ```

4. Build, flash and watch the log:

   ```bash
   cd app/ChumsCharm && idf.py set-target esp32s3 && idf.py build flash monitor
   ```

How to know it worked: the screen shows the time and "Garfield - here". Hold the screen, say "What folder are you
in?", and let go. The hub's log shows `utterance … -> order`, and the board says the answer.

To put the old firmware back: `esptool.py --chip esp32s3 write_flash 0 charm-backup.bin`.

## How it talks to the hub

It uses the watch API, with the watch's token, as device `charm`:

- `GET /v1/state?since=<rev>&agent=<id>&audio=0`: the long poll, with only that agent's lines and no voices inlined
- `POST /v1/utterance` with a 16 kHz mono WAV and `X-Chums-Agent`, `X-Chums-Device: charm`
- `GET /v1/speech/<id>?format=wav`: a reply's voice as 16 kHz mono 16-bit WAV (the board has no AAC decoder)
- `POST /v1/verdict` for the approval card

Agents keep replies to the board as short as replies to the watch (15 words).

## Changing Garfield

The sprites in `main/sprites/` are drawn by `tools/charm-sprites.mjs` from the shapes in
`app/ChumsAndroid/.../character/GarfieldRig.kt`. After changing it:

```bash
node tools/charm-sprites.mjs
```

It needs Playwright with Chromium (`npm i -g playwright && npx playwright install chromium`).
