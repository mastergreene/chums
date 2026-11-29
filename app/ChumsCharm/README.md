# Chums Charm: an agent on the Waveshare ESP32-S3-Touch-LCD-1.85B

Firmware that turns the Waveshare ESP32-S3-Touch-LCD-1.85B into a Chums device for one agent, Garfield by default.
Hold the screen (or BOOT) to talk. Let go to send. The hub transcribes the clip, the agent answers, and the board shows
the answer and says it in the agent's voice.

Status: GitHub builds it (`.github/workflows/charm.yml`), but it has not yet run on a board. Problems on the first try
are expected; `idf.py monitor` (or any serial monitor at 115200) shows the board's log.

## What it borrows from Muse

The [Muse Gadget SDK](https://github.com/facebookincubator/muse-gadget-sdk) (Apache-2.0) already supports this board.
Chums Charm takes from it:

| From the SDK | Here |
| --- | --- |
| The 1.85B board file: pins, the ST77916 panel's two init sequences (from Waveshare's BSP), the ES8311/ES7210 codec setup, the BQ27220 battery reading | `main/board.c`, `main/waveshare_185b_init.h` |
| The sdkconfig for the board: 16 MB flash, 8 MB octal PSRAM, TLS buffers in PSRAM | `sdkconfig.defaults` |
| One firmware for every board, its settings written beside it at flash time or on its setup page | `main/config.c` (the NVS namespace `charm`), `main/setup.c`, `bin/chums-charm-flash` |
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

## Flash it from a browser

No tools on the Mac needed, only Chrome or Edge and a USB-C data cable.

1. Download **chums-charm-185b.bin** from the repository's
   [charm-latest release](https://github.com/mastergreene/chums/releases/tag/charm-latest).
2. Open Espressif's web flasher, [espressif.github.io/esptool-js](https://espressif.github.io/esptool-js/), plug the
   board in, click **Connect** and choose the board's port (USB JTAG/serial debug unit).
3. Under Program, set the flash address to **0x0**, choose chums-charm-185b.bin, and click **Program**. When it's done,
   press the board's RESET button.
4. The board shows **SETUP** with a Wi-Fi name (`Chums-Charm-XXXX`) and a password. Join that Wi-Fi from your phone
   and open **http://192.168.4.1**. Fill in your Wi-Fi network and password, the hub address (`publicURL` in
   `~/.chums/config.json`) and the watch token (the page shows a Terminal command that prints it), then **Save and
   restart**.

This replaces Muse on the board without a backup. To keep a copy of Muse first, use `bin/chums-charm-flash` below
instead: it saves one. To get back to setup later (a new Wi-Fi or token), press BOOT while the board says "Press BOOT
now for setup", in the first 2 seconds after it starts.

If Connect finds nothing: hold BOOT, press and release RESET, let go of BOOT, and click Connect again.

## Flash it from the Mac

You need the hub running with Tailscale Funnel (steps 1 to 5 of [docs/setup.md](../../docs/setup.md)), uv
(`brew install uv`), a 2.4 GHz Wi-Fi network and a USB-C data cable. You don't need ESP-IDF: GitHub builds the
firmware.

1. Add the agent to `~/.chums/agents.json` if it isn't there. [docs/other-agents.md](../../docs/other-agents.md) shows
   a Garfield entry. Restart the hub and run `bin/chums-doctor`: section 3 checks the file.
2. Plug the board into the Mac and run (it downloads the latest firmware from the charm-latest release):

   ```bash
   bin/chums-charm-flash
   ```

   It asks for the Wi-Fi network and its password once (kept in `~/.chums/charm.json`, readable by you only). The first
   time, it saves everything on the board to `~/.chums/charm-backup-<board>.bin` (a few minutes), so Muse can go back
   on. Then it writes the firmware and the board's settings: the Wi-Fi, the hub's address, the watch's token and the
   agent. The firmware file itself holds no token.

How to know it worked: the board restarts and shows the time and "Garfield - here". Hold the screen, say "What folder
are you in?", and let go. The hub's log shows `utterance … -> order`, and the board says the answer.

If the board isn't found or doesn't answer: hold BOOT, press and release RESET, let go of BOOT, and run it again.

| To | Run |
| --- | --- |
| Change the Wi-Fi, after a new token, or for another agent | `bin/chums-charm-flash --settings` (delete `~/.chums/charm.json` first for a new Wi-Fi; `--agent ID` for another agent) |
| Put Muse (or Waveshare's firmware) back | `bin/chums-charm-flash --restore ~/.chums/charm-backup-<board>.bin` |
| Flash a firmware you built yourself | `cd app/ChumsCharm && idf.py set-target esp32s3 && idf.py build`, then `bin/chums-charm-flash` (it uses `app/ChumsCharm/build`) |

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
