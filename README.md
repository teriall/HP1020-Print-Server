# HP1020 Print Server

Turn an HP LaserJet 1020 into a Wi-Fi printer with an ESP32-S3. The board loads the printer firmware over USB and accepts jobs from the local network. Once set up, it works without a computer or a cloud account.

**Tested with a Google Pixel 9 and macOS.** Android sends a PWG Raster job over IPP. The ESP32-S3 converts it to monochrome, compresses it with JBIG and streams ZjStream to the printer.

| Service | Address | Purpose |
| --- | --- | --- |
| Web interface | [hp1020.local](http://hp1020.local/) | Check USB status, scan nearby networks, manage up to five Wi-Fi profiles |
| IPP | `ipp://hp1020.local:631/ipp/print` | Android system printing, A4 at 300 or 600 dpi |
| RAW | `socket://hp1020.local:9100` | Send printer-ready ZjStream from a host driver |

## Hardware

- ESP32-S3-WROOM-1 N16R8 board with 16 MB flash, 8 MB Octal PSRAM, USB OTG and a separate USB-to-UART port.
- HP LaserJet 1020 (USB ID `03f0:2b17`), its own mains power and a USB-B printer cable.
- USB host connection with 5 V VBUS. Check that the board supports sourcing VBUS on its native USB connector. A powered USB host adapter may be needed. A data-only connection without VBUS failed on the test printer.
- 2.4 GHz WPA2 or WPA3 network. Keep the printer and clients on the same LAN.

Connect the computer to **COM/UART** for flashing and the printer to **USB/OTG** for printing. Use the board manufacturer's power arrangement. Avoid connecting two USB hosts or feeding power back into the computer.

## Build with ESP-IDF

Open an [ESP-IDF](https://github.com/espressif/esp-idf/releases/tag/v6.1.1) terminal with Python and the ESP32-S3 tools installed. Run these commands from the repository root. The HP device firmware is downloaded separately and verified locally before being embedded in the build. Review the applicable HP terms before use.

```sh
curl -fL https://www.openprinting.org/download/printdriver/auxfiles/HP/plugins/hp_laserjet_1020.plugin -o hp_laserjet_1020.plugin
python tools/setup.py firmware hp_laserjet_1020.plugin
idf.py set-target esp32s3
idf.py build
```

## First installation on a blank board

Back up any existing firmware before flashing. Replace the example port with your board's COM/UART path.

```sh
PORT=/dev/cu.YOUR_BOARD
python tools/setup.py settings
idf.py -p "$PORT" -b 115200 flash
python -m esptool --chip esp32s3 -p "$PORT" -b 115200 write-flash 0x310000 private/settings.bin
idf.py -p "$PORT" monitor
```

The settings command prompts for your network and a new web password. Keep the generated `private/` folder confidential. A blank board needs both writes. It may restart before the settings partition is written. The offset above matches the included [partition table](partitions.csv).

**Updating an existing installation with the same partition layout** — run `idf.py -p "$PORT" -b 115200 app-flash` after building. Skip the settings write to preserve saved networks and the administrator password.

## Connect and print

1. Open [hp1020.local](http://hp1020.local/) or use the Wi-Fi IP shown in the serial monitor. Sign in as `admin` with the password you chose.
2. If Wi-Fi is unavailable, join **HP1020-Setup** using the password in `private/setup-password.txt`. Open [192.168.4.1](http://192.168.4.1/), select **Scan networks**, enter your Wi-Fi password and select **Save and connect**. Switch your phone back to the same network.
3. Turn on the printer. When it needs firmware, allow about 35 seconds after upload. Wait for **Ready to print**.
4. On Android enable the default print service. Open a document, choose **Print → HP LaserJet 1020** and select A4. If discovery fails, try the board's IP address.
5. For the tested macOS RAW queue, follow the [filter installation guide](macos/README.md).

## Limits and privacy

- One active print job, monochrome A4, single-sided. IPP accepts PWG Raster. Clients must rasterize PDF files before sending. RAW expects printer-ready data. AirPrint and Mopria certification are not claimed.
- Use only a trusted LAN. HTTP Basic and IPP are unencrypted. Both print ports accept jobs without a password. Do not expose them to the Internet. Device settings are stored in unencrypted flash.
- The web status reports USB transfers. It cannot confirm paper output, toner level or jams.

## Checks

With CUPS ipptool installed, query the printer and validate a job without using paper.

```sh
ipptool -tv ipp://hp1020.local:631/ipp/print get-printer-attributes.test tests/validate.test
```

To print one A4 PWG Raster file, run `ipptool -C -tv -f sample.pwg ipp://hp1020.local:631/ipp/print tests/mobile.test`. For an offline conversion, compile `cc -O2 -Imain tests/native.c main/raster.c main/jbig/*.c -o /tmp/hp1020-convert` and pipe a PWG Raster file into it. Standard output is a binary ZjStream job.

## Credits

The USB print server builds on the supplied hp1020_printserver project. The JBIG encoder by Markus Kuhn comes from [OpenPrinting/foo2zjs](https://github.com/OpenPrinting/foo2zjs/tree/80499ed5bf6caa2963ad337e37cfda78a80aab1e). The embedded encoder yields periodically to FreeRTOS. See [the bundled copyright and license notices](main/jbig/COPYING) and the original source headers. The HP printer firmware is separate from this source tree.
