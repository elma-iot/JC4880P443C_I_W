# Hardware and accessories

## Display and enclosure

The board uses a 480 × 800 MIPI-DSI panel with software rotation. See the [board schematic](../User_Manual/Schematic/JC4880P443_V1.0.pdf) and [getting started guide](../User_Manual/Getting%20started%20JC4880P443C_I_W.pdf).

| Front | Back |
| --- | --- |
| ![Display module](../3D/r1.jpg) | ![Board detail](../3D/r2.jpg) |
| ![Battery enclosure](../3D/r3.jpg) | ![Speaker enclosure](../3D/r4.jpg) |

The [3D folder](../3D/) includes the available V1, V2 and V3 printable parts, renders, joystick parts and reference models. Some later CAD revisions and module models in the original repository could only be retrieved as Git LFS pointers. Those placeholders are omitted here. All included files can be cloned with regular Git.

## ESP32-C6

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

## Upstream components

- [Espressif ESP-Brookesia](https://github.com/espressif/esp-brookesia) and [LVGL](https://github.com/lvgl/lvgl) provide the launcher and interface.
- The [P4 Function EV Board BSP](https://components.espressif.com/components/espressif/esp32_p4_function_ev_board) was adapted for this panel, touch controller and wiring.
- [ESP-Hosted](https://github.com/espressif/esp-hosted-mcu), [Wi-Fi Remote](https://components.espressif.com/components/espressif/esp_wifi_remote) and [WiFi Remote over EPPP](https://components.espressif.com/components/espressif/wifi_remote_over_eppp) supply connectivity components.
- [Bluepad32](https://github.com/ricardoquesada/bluepad32) and [BTstack](https://github.com/bluekitchen/btstack) provide controller support.
- The emulator integration adapts [Retro-Go](https://github.com/ducalex/retro-go), [SMS Plus GX](https://github.com/ekeeke/smsplus-gx) and Gwenesis for the launcher, controls and SD storage.

[Original hardware development article](https://www.drive2.ru/c/731630706236595501/)
