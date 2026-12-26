# Build from source

Open an [ESP-IDF](https://github.com/espressif/esp-idf/releases/tag/v6.1.1) terminal with Python and the ESP32-S3 tools installed. Run these commands from the repository root. The HP device firmware is downloaded separately and verified locally before being embedded in the build. Review the applicable HP terms before use.

## First installation

```sh
curl -fL https://www.openprinting.org/download/printdriver/auxfiles/HP/plugins/hp_laserjet_1020.plugin -o hp_laserjet_1020.plugin
python tools/setup.py firmware hp_laserjet_1020.plugin
idf.py set-target esp32s3
idf.py build
```


For a blank board run `idf.py -p PORT -b 115200 flash monitor`. Replace PORT with the COM/UART device. Continue with [Wi-Fi setup](../README.md#connect-to-wi-fi).

## Existing boards

For pre-OTA boards, check the 16 MB flash size and back up your settings before migrating. Use the full USB flash command above once to install the bootloader, partition table and application. An application-only write cannot add OTA partitions.


## Checks

Run `cc -Imain tests/telemetry.c -o /tmp/hp1020-check && /tmp/hp1020-check` to test the parser and counters.

With CUPS ipptool installed, query the printer and validate a job without using paper.

```sh
ipptool -tv ipp://hp1020.local:631/ipp/print get-printer-attributes.test tests/validate.test
```

To print one A4 PWG Raster file, run `ipptool -C -tv -f sample.pwg ipp://hp1020.local:631/ipp/print tests/mobile.test`. For an offline conversion, compile `cc -O2 -Imain tests/native.c main/raster.c main/jbig/*.c -o /tmp/hp1020-convert` and pipe a PWG Raster file into it. Standard output is a binary ZjStream job.


## Version 1.2.0 checks

The dashboard is embedded from `main/index.html`. Run `idf.py build` after UI changes. No separate web deployment is needed.

Open **Maintenance → Server settings → Update over Wi-Fi**. On the older single-page dashboard, expand **Server settings** instead. Both layouts report 1.2.0. After reboot, reload the page and verify the five tabs and the printer icon. This upgrade was tested over Wi-Fi on an ESP32-S3.

Upload only `build/hp1020_printserver.bin` from the home LAN. The dashboard accepts 8192–3145728 bytes including a partial final block. The ESP32 checks the project and validates the image before selecting it. Older dashboards may require a one-time USB installation. Back up settings first and avoid writing a merged image over an existing installation.

To regenerate the embedded A4 pattern, run `cc -Imain tools/testpage.c main/jbig/*.c -o /tmp/hp-page && /tmp/hp-page > main/testpage.h`. Normal builds use the checked-in header.

On the board, verify the USB firmware string, print one test sheet, check PJL results and export CSV. Reopen USB while idle. Test cancellation on a multi-page transfer. Check that the selected host name survives restart and resolves for IPP. Install a second build by OTA and test rollback before relying on it. Wait for printing to finish before rebooting.
