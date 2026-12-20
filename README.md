# ELMA-IoT · JC4880P443C_I_W

Firmware for the **480 × 800 JC4880P443C_I_W touchscreen**. The ESP32-P4 runs the LVGL launcher, audio, storage and applications. A separate ESP32-C6 handles radio services over SDIO.

[Download firmware](https://github.com/elma-iot/JC4880P443C_I_W/releases/latest) · [Hardware guide](User_Manual/Getting%20started%20JC4880P443C_I_W.pdf) · [Schematic](User_Manual/Schematic/JC4880P443_V1.0.pdf) · [Controller and wiring](docs/hardware.md)

<p align="center">
  <img src="docs/startup.gif" width="336" alt="ELMA-IoT MIE startup sequence decoded from the firmware">
</p>

## Install 1.5.4

Choose the image for the processor you are updating. The P4 and C6 have separate flash layouts.

| File ending | Use |
| --- | --- |
| `_v1.5.4_ota.bin` | P4 application update through **Settings → Firmware** on ELMA-IoT builds |
| `_W_v1.5.4_full_flash.zip` | P4 installation over USB, including the bootloader and partition table |
| `_C6_v1.5.4_full_flash.zip` | C6 installation via its own serial connection |
| `_C6_v1.5.4_merged.bin` | Complete C6 image for flashing at offset `0x0` |

**LoRa Mesh users should update both P4 boards before sending private messages.** Earlier versions could replace the encrypted payload with the original text during transmission. Version 1.5.2 fixes that error and recovers existing pairings after missed packets. The C6 firmware is unchanged.

**Migrating from ESP32P4_Remote 1.4.2?** Use USB for the first installation. The previous firmware checks a different project name and GitHub repository. Full flashing replaces OTA metadata and SPIFFS contents. Back up local files first. The P4 layout uses 16 MB of flash, two `0x7D0000` app slots, NVS, a crash dump partition and 128 KiB of SPIFFS.

For a full P4 installation, extract the P4 ZIP, open an ESP-IDF 5.5.4 terminal in the extracted directory and replace `COM3` with the board port.

```powershell
python -m esptool --chip esp32p4 -p COM3 write_flash "@flash_args"
```

The C6 uses ESP-Hosted 2.12.3. Use the [C6 instructions](docs/hardware.md#esp32-c6) when installing radio firmware. Keep the P4 USB and C6 UART targets separate.

## What changed

- The 1.5.5 source build adds [Camera](docs/hardware.md#camera) for the OV02C10 board. Preview works without a card. The shutter saves a 720p JPEG to the Image gallery on microSD.
- Music Player skips embedded MP3 cover art before decoding, buffers playback and avoids rewriting the playlist during song starts. See [Music Player checks](docs/hardware.md#music-player).
- Version 1.5.4 fixes the blank split-screen demo in Sonic the Hedgehog 2. The SEGA emulator uses buffered audio to pace gameplay and keeps generating sound while the display catches up. See [SEGA playback checks](docs/hardware.md#sega-playback).
- Version 1.5.2 verifies the E22-400T22S configuration at startup and receives messages split across radio packets. Delivery receipts preserve earlier chat history. See the [two-board LoRa test](docs/hardware.md#lora-mesh).
- Version 1.5.1 keeps the C6 Wi-Fi connection alive when a microSD mount fails. The gallery scans in the background while visible, and Music Player uses less stack when loading playlists. Only the P4 needs this update.
- The ELMA-IoT logo plays the 2.175-second MIE sequence on startup. All 66 frames are embedded, so the animation works without a network or microSD card. The last frame stays visible until the launcher is ready.
- The updater follows stable [ELMA-IoT releases](https://github.com/elma-iot/JC4880P443C_I_W/releases). It selects P4 files ending in `_ota.bin` and skips C6 images.
- The USB console waits for input. The local controller stops polling when inactive, and the LED task sleeps between changes for static colors.
- Disabled LoRa leaves the joystick bus alone during boot. The P4 factory MAC supplies a stable LoRa node ID.
- Wi-Fi startup waits for the station to start before scanning. A single saved network connects directly. The status bar, hardware monitor and updater avoid offline signal queries.
- Settings and startup code use size optimization. Display rendering, media and emulation retain the performance profile.

## Applications

| Area | Included features |
| --- | --- |
| Connectivity | Wi-Fi client and access point, BLE controller, MQTT, web server, LoRa Mesh, RS-485 HMI |
| Media | Music Player, Internet Radio, AAC Recorder, Camera, Image Viewer, Files, E-Reader |
| Device | Settings, hardware history, display rotation, IMU calibration, audio levels, Calculator |
| Games | Labyrinth and SEGA emulator with local or BLE controller support |

The launcher works without a card. For media, use a FAT32 microSD card. Put tracks under `/music` and JPEG or PNG files directly in `/image` or `/imagefolder`. Recordings go to `/record`, RS-485 exports to `/rs485`, and the web server uses `/web`. Put your own compatible ROMs in `/sega_games`. Save states use `/saved_games`. Local P4 updates are read from `/firmware`. Power down before removing a mounted card.

An unrecognized microSD card prompts you at startup or after insertion. You can also open **Settings → Hardware → SD Card Storage → Format SD Card**. [Check the formatting precautions](docs/hardware.md#microsd-card) before confirming.

## Build from source

Use **ESP-IDF 5.5.4** and Python 3.11 with Pillow. The checked-in `sdkconfig` selects ESP32-P4 revision 1.x. Audio codec 2.5.0 is pinned because 2.6 and later require P4 revision 3.0 or newer.

```powershell
git clone https://github.com/elma-iot/JC4880P443C_I_W.git
cd JC4880P443C_I_W
python -m pip install Pillow
python tools/check_boot.py
idf.py build
```

The output is `build/ELMA_IoT_JC4880P443C_I_W.bin`. To install the full build, use `idf.py -p COM3 flash monitor`. The optional VS Code tasks use the active ESP-IDF environment and prompt for the serial port. Launch VS Code from that environment to inherit `IDF_PATH` and Python.

Use `idf.py menuconfig` → **JC4880 Modular Configuration** for launcher and feature switches. The `full`, `media` and `minimal` profiles can use a separate configuration and build directory. For example, in PowerShell:

```powershell
idf.py -B build-media -D SDKCONFIG=sdkconfig.media -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.defaults.media" build
```

To build the coprocessor, run `idf.py build` inside `coprocessor_c6/`. Its output is `build/network_adapter.bin`. From the repository root, run `./tools/package_current_release.ps1` after building both targets. Use `./tools/package_current_release.ps1 -P4Only` to package just the P4. Packages go into `release/v1.5.5/`.

### Boot animation

[The decoder](main/elma_boot.cpp) uses the P4 ROM inflater and one temporary PSRAM workspace. It schedules frames against elapsed time and releases the workspace when the launcher replaces the final frame. The GIF above is decoded from the same [embedded data](main/elma_boot.bin), with a pause at the end for viewing.

```powershell
python tools/check_boot.py --preview docs/startup.gif
```

To replace the animation, supply your own 66 opaque 384 × 384 PNG renders on a `#101820` background. Name them `frame000.png` through `frame065.png` and keep the artwork inside the crop in [pack_boot.py](tools/pack_boot.py). Run `python tools/pack_boot.py PATH_TO_FRAMES`, check the result, then rebuild.

### USB diagnostics

Open the serial console at 115200 baud. Use `help`, `display.status`, `app.list`, `web.status`, `radio.status`, `camera.status`, `recorder.status`, `rs485.status` or `lora.status`. The [smoke test](tools/serial_smoke.py) checks boot and read-only status responses. Serial logs can contain network names and device identifiers. Keep raw captures private.

To reproduce the storage checks, start at the launcher with no card, close any serial monitor and run the first command below. Insert a FAT32 card before running the second command. The [app test](tools/serial_apps.py) uses pyserial, opens and closes each installed app on the display task and checks the active app, uptime and SDMMC slots. It takes control of the screen during the test.

```powershell
python tools/serial_apps.py COM3 --card absent
python tools/serial_apps.py COM3 --card present
```

Use `app.start Music Player`, `app.list` and `app.close` to check a single app manually. With the C6 running, `sd.status` should report one slot before a card mounts and two afterward.

## Credits

This is the ELMA-IoT continuation of [JC4880P443C_I_W_Remote](https://github.com/elik745i/JC4880P443C_I_W_Remote/tree/ba8267173ba930b0363c4ba21a917250d91f748b). See [hardware, controller tools and upstream credits](docs/hardware.md) for the board references and component sources. Bundled third-party code retains its own notices and licenses.
