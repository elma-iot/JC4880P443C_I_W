# Hardware and accessories

## Display and enclosure

The board uses a 480 × 800 MIPI-DSI panel with software rotation. See the [board schematic](../User_Manual/Schematic/JC4880P443_V1.0.pdf) and [getting started guide](../User_Manual/Getting%20started%20JC4880P443C_I_W.pdf).

| Front | Back |
| --- | --- |
| ![Display module](../3D/r1.jpg) | ![Board detail](../3D/r2.jpg) |
| ![Battery enclosure](../3D/r3.jpg) | ![Speaker enclosure](../3D/r4.jpg) |

The [3D folder](../3D/) includes the available V1, V2 and V3 printable parts, renders, joystick parts and reference models. Some later CAD revisions and module models in the original repository could only be retrieved as Git LFS pointers. Those placeholders are omitted here. All included files can be cloned with regular Git.

## microSD card

The launcher checks the slot at startup and every few seconds. A readable FAT card mounts automatically. If the board can read the card but finds no supported FAT filesystem twice, it offers to format the card. A damaged card or one formatted as exFAT can also trigger this prompt.

**Choose Cancel if you need files from the card.** Formatting replaces the partition table and erases access to all files. Cancel dismisses the offer for this insertion. A missing card or a read error does not authorize formatting.

To format a card later, including one that already mounts, open **Settings → Hardware → SD Card Storage → Format SD Card**. If Settings is PIN protected, unlock it to format the card there. Stop recording, playback, games and the web server and wait for indexing, downloads and firmware updates to finish.

Check the capacity, choose **Format...**, then **Erase and format**. The device checks the card identity and filesystem again before writing. Keep the card inserted and the power on until the result appears. This quick format creates one FAT partition and does not securely overwrite old data.

The progress bar tracks the filesystem sectors written and read back. The last few percent cover remounting the card. **100%** means the same card mounted successfully. If verification fails, avoid storing files on that card until you have checked it with another reader.

The read-only USB command `sd.detail` shows the detected card state, capacity, current dialog, progress and latest format result. You can use it while formatting.

## Camera

The camera-equipped board uses an OV02C10 on a dedicated MIPI CSI lane. It shares the touch controller’s I²C bus on SDA 7 and SCL 8. Opening **Camera** checks address `0x36` and sensor ID `0x5602` before configuring the sensor. A board without this module can still run the same firmware. Close Camera with **×** or tap retry if detection fails.

- Use the circular arrow to turn the live preview in 90° steps. Photos follow the preview orientation.
- Tap the white shutter to save a 1280 × 720 or 720 × 1280 JPEG in `/image` on a FAT32 microSD card. Wait for the saved filename, then open **Image** to view the photo.
- Preview works without a card. Leaving Camera stops the sensor and releases its capture buffers. The app never streams images over USB or Wi-Fi.

The full and media profiles enable `CONFIG_JC4880_APP_CAMERA`. To check a camera board over USB, return to the unlocked launcher, close any serial monitor and run the following command with the P4 port.

```powershell
python tools/serial_camera.py COM5
```

The test opens Camera, checks for changing frames, verifies JPEG encoding in all four orientations and reopens the app twice. It checks JPEGs in memory and leaves the card untouched. For a manual test, use `app.start Camera`, `camera.status`, `camera.rotate`, `camera.check` and `app.close`. Check the shutter and gallery separately on the device.

## ESP32-C6

Camera works with the factory C6 firmware. Factory ESP-Hosted 2.3.0 lacks the ELMA-IoT BLE joypad extension. To use that controller feature, install the project’s C6 build using its separate UART.

The ESP32-C6 provides hosted Wi-Fi and BLE over SDIO, plus native Zigbee support. Its three wireless features share the same 2.4 GHz radio. The C6 uses a different flash layout and a separate programming connection.

![C6 flashing reference](../3D/C6_Flash.jpeg)

Use the board schematic to identify the C6 UART and boot pads. Connect the UART bridge with TX and RX crossed and a shared ground. Use the board USB connection for power.

1. Hold C6_IO9 low while resetting the C6.
2. Keep the P4 in its bootloader by holding BOOT while pressing and releasing RST.
3. Release C6_IO9 and identify the external bridge port.
4. From the extracted C6 ZIP, run `python -m esptool --chip esp32c6 -p PORT write_flash "@flash_args"` using that port.
5. Return the boot pins to normal and power-cycle the board.

To build from source, use [coprocessor_c6](../coprocessor_c6/). In its directory, run `idf.py build` followed by `idf.py -p PORT flash`.

## Controllers and IMU

A local controller uses two analog inputs and an MCP23017 I²C expander. Check the pin assignments in Settings before enabling additional accessories. The default LoRa, IMU and joystick profiles share pins.

| Local controller function | Default |
| --- | --- |
| Y and X axes | GPIO 50 and 51 |
| MCP23017 SDA and SCL | GPIO 30 and 31 |
| A, B and C | B2, B1 and B0 |
| Start, Exit and Key | B5, B3 and B4 |
| Save and Load | B7 and B6 |

The BMI160 profile uses SDA on GPIO 31 and SCL on GPIO 30. Optional INT1 and INT2 use GPIO 50 and GPIO 51. Use Settings → IMU to check readings and calibrate the sensor. Settings → Display lets you choose the autorotation axis and confirm a new orientation.

[Joystick render](../3D/joystick.jpg) · [Joystick schematic](../User_Manual/Joystick_circuit.png) · [MCP23017 schematic](../User_Manual/Joystick_MCP_circuit.png) · [Wiring example](../3D/wiring.jpeg)

For a TOBO BSP-D9, enable **BLE Controller** in Settings and press **HOME + X** on the controller. See the [controller manual](../User_Manual/Tobo%20BSP%20D9.pdf).

### Joypad layout configurator

From the project root, run `python tools/joypad_layout/server.py` with Pillow installed. Open [the local configurator](http://127.0.0.1:8765). Use **Read** to load BLE and local layouts from [SettingJoypadLayout.hpp](../components/apps/setting/joypad/SettingJoypadLayout.hpp). **Apply** writes the layout files and regenerates the header. **Replace Background PNG** updates both the preview and the LVGL asset. Rebuild and flash the P4 to use the changes. Stop the server with Ctrl+C.

![Joypad layout configurator](../User_Manual/webconfigurator.jpg)

## Speaker volume

**Media** sets playback volume for songs, radio, recordings and SEGA. **System Sounds** sets the volume of taps and alerts. Setting either slider to zero silences just that source. The Quick Access mute button still mutes both. Releasing the System Sounds slider previews a tone.

The mixer scales the two sources separately before sending PCM samples to the speaker. The codec stays at its reference level while playing. The sliders use a quadratic curve and reserve enough room for music and the loudest built-in alert to play together.

To check a tap during playback, run `audio.status`, `audio.tap` and `audio.status` again after a second on the USB console. The `mixed` frame counter should increase while `media_q15` and `codec` stay constant. With playback paused the `standalone` counter should increase instead. The codec value reports the driver's setting. These counters do not measure acoustic output.

```powershell
cmake -S tests/audio_mix -B build/audio_mix
cmake --build build/audio_mix --config Release
ctest --test-dir build/audio_mix -C Release --output-on-failure
```

## Music Player

Version 1.5.4 skips embedded ID3v2 pictures and other metadata before decoding MP3 audio. The player buffers decoded stereo samples ahead of the speaker and applies each track's sample rate to the codec. The current track is saved when Music Player closes. A power loss before closing can restore the previous selection. Free-format MP3 files without a declared bitrate are unsupported.

For seekable M4A files with a single media section (`mdat`) before the movie metadata (`moov`), Music Player reads up to 1 MiB of metadata into PSRAM, adjusts the chunk offsets and feeds it to the decoder first. The audio streams from the original file. This leaves the file on the card unchanged. Files that already have metadata first go directly to the decoder. This feature does not add new audio codecs or support for rearranging fragmented movies.

Selecting an unplayable track directly shows the reason. During automatic advance, or when pressing Next or Previous while playing, the player skips unsupported or malformed tracks. After the first choice, including a shuffled choice, it tries neighboring entries in order for at most one pass. Storage, memory and audio output errors stop playback and show a message.

To check playback, open **Music Player** with a populated playlist. Start a track with cover art, switch between 44.1 and 48 kHz files, pause, resume, and let a song finish. Listen for gaps at startup and verify that the next song plays at the correct speed. The USB console can run the same controls while the app is open. Track numbers start at 1.

```text
music.status
music.play 1
music.pause
music.resume
music.next
music.previous
```

The console reports the local MP3 audio offset and output rate. At the end of each playback segment, `max_gap_ms` measures the longest interval between a completed audio write and the next write. A failed write sets `failed=1`. These measurements do not capture the speaker's sound.

For M4A, check for `M4A metadata relocated in memory` or `M4A metadata already first`, followed by the output rate. The PCM summary reports the frame count, natural end of track (`eof=1`) and any failure.

The native checks exercise the bundled Helix decoder and M4A reader. To check a local file that has its metadata at the end, add `-DM4A_SAMPLE="path/to/file.m4a"` to the M4A configure command. This optional test compares the media bytes in the virtual stream with the original file. Decoder playback requires the board.

```powershell
cmake -S tests/music_mp3 -B build/music_mp3
cmake --build build/music_mp3 --config Release
ctest --test-dir build/music_mp3 -C Release --output-on-failure
cmake -S tests/music_m4a -B build/music_m4a
cmake --build build/music_m4a --config Release
ctest --test-dir build/music_m4a -C Release --output-on-failure
```

## SEGA playback

Enable **Show FPS Overlay** in the game list. **EMU** measures the speed of the emulated console. It should stay near 60 for NTSC or 50 for PAL. **DRW** measures video frames. The player can skip a redraw while it keeps the CPU and sound chips running.

To check Mega Drive interlace mode 2, let Sonic the Hedgehog 2 run past the title screen without pressing Start. Both halves of the two-player demo should stay visible and move independently. The renderer reads the appropriate even or odd rows of each 8 × 16 tile and sprite for the current field. No games are included with the firmware.

To measure an indexed game over USB, open **SEGA Emulator** and leave it on the game list. Use the 115200 baud console and replace `<title>` with a distinctive part of the game name.

```text
sega.bench <title>
sega.stop
```

The first command starts the first matching title and reports two-second timing windows. The second ends the benchmark. Benchmark mode skips the recently played update and automatic battery save. **PCM rate** counts stereo frames accepted per second by the audio driver, with a target of 44,100. **gap_max_us** measures the longest time between the end of one audio write and the start of the next. **errors** counts failed or incomplete writes. These values measure software timing. Check the speaker as well.

In a Mega Drive benchmark, **Game image changes** counts changes at sampled points in the game image during each reporting window. It can read zero on a static screen. Check the actual display for correct colors, orientation and motion.

To test PAL and NTSC audio timing, buffer limits, progressive video and interlaced video, use CMake with a native C compiler.

```powershell
cmake -S tests/sega_audio -B build/sega_audio
cmake --build build/sega_audio --config Release
ctest --test-dir build/sega_audio -C Release --output-on-failure
cmake -S tests/sega_video -B build/sega_video
cmake --build build/sega_video --config Release
ctest --test-dir build/sega_video -C Release --output-on-failure
```

## LoRa Mesh

LoRa Mesh exchanges messages between devices running compatible ELMA-IoT firmware. It uses its own packet format. It has no Meshtastic, MeshCore, LoRaWAN or internet gateway support.

1. Update the P4 on **both boards** before using private chat. Keep your existing pairing for the first test.
2. In Device Settings select **E22-400T22S** and enable LoRa. The tested P4 connections were TX 30, RX 31, M0 51, M1 29 and AUX 33. Cross the UART signals between the board and module. Local Controller shares these pins. Use Settings to switch between them.
3. Match channel, air data rate, address, network ID and transmission mode on both radios. The tested configuration used transparent mode, channel 23, 2.4 kbps and 9600 baud UART. Use frequencies and power allowed at your location. The app verifies the module and applies temporary settings at startup, preserving its network ID and hardware encryption keys.
4. Check `lora.status` on both USB consoles at 115200 baud. Look for `radio_ready=yes` and `rx_task=set`. Close the consoles before starting the Python test.

With Python and pyserial installed, substitute the two P4 ports in this command.

```powershell
python tools/serial_lora.py COM3 COM4
```

The test transmits two short packets and one long packet in each direction. It checks each token on the receiving board without opening a chat or changing pairings. Use a paired conversation to check private message delivery separately. A receipt means that the peer acknowledged the message. It does not indicate that a person read it.

Private messages can retry up to three times during the current session while the app is active. Reopening stored history after a reboot does not resend messages. Chat files under `/radio/chats` contain readable text and can include earlier revisions of a message. Keep cards and serial captures private.

The [native tests](../tests/lora_packets/CMakeLists.txt) exercise packet encoding, pairing, skipped counters, tampering and replay. Run them with a host C++ compiler and `IDF_PATH` pointing to ESP-IDF 5.5.4.

```powershell
cmake -S tests/lora_packets -B build/lora_packets
cmake --build build/lora_packets --config Release
ctest --test-dir build/lora_packets -C Release --output-on-failure
```

## Upstream components

- [Espressif ESP-Brookesia](https://github.com/espressif/esp-brookesia) and [LVGL](https://github.com/lvgl/lvgl) provide the launcher and interface.
- The [P4 Function EV Board BSP](https://components.espressif.com/components/espressif/esp32_p4_function_ev_board) was adapted for this panel, touch controller and wiring.
- [ESP-Hosted](https://github.com/espressif/esp-hosted-mcu), [Wi-Fi Remote](https://components.espressif.com/components/espressif/esp_wifi_remote) and [WiFi Remote over EPPP](https://components.espressif.com/components/espressif/wifi_remote_over_eppp) supply connectivity components.
- [Bluepad32](https://github.com/ricardoquesada/bluepad32) and [BTstack](https://github.com/bluekitchen/btstack) provide controller support.
- The emulator integration adapts [Retro-Go](https://github.com/ducalex/retro-go), [SMS Plus GX](https://github.com/ekeeke/smsplus-gx) and Gwenesis for the launcher, controls and SD storage.

[Original hardware development article](https://www.drive2.ru/c/731630706236595501/)
