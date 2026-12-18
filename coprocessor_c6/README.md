# ELMA-IoT · ESP32-C6 coprocessor

This is the radio firmware for the [JC4880P443C_I_W](../README.md). It uses ESP-Hosted 2.12.3 with SDIO, hosted Wi-Fi, BLE controller input through Bluepad32, and a native Zigbee coordinator on the C6. These services share one 2.4 GHz radio. The C6 supports BLE, with no Classic Bluetooth support.

## Build

Start an ESP-IDF 5.5.4 terminal in this directory. The checked-in configuration selects the C6 target and the board-specific partition table. Keep the adjacent `third_party` directory in place.

```powershell
idf.py build
```

The application image is `build/network_adapter.bin`. For a new C6, connect the external UART bridge following the [programming instructions](../docs/hardware.md#esp32-c6), then run `idf.py -p PORT flash` using the bridge port. This installs the C6 bootloader, partition table, OTA data and application.

To create the standalone merged image, build the P4 and C6, then run `./tools/package_current_release.ps1` from the repository root. Use the C6 merged image at address `0x0` only on the C6.

See the [ESP-Hosted MCU project](https://github.com/espressif/esp-hosted-mcu) for transport documentation.
