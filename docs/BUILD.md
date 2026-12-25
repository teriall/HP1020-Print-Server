# Build from source

Open an [ESP-IDF](https://github.com/espressif/esp-idf/releases/tag/v6.1.1) terminal with Python and the ESP32-S3 tools installed. Run these commands from the repository root. The HP device firmware is downloaded separately and verified locally before being embedded in the build. Review the applicable HP terms before use.

## First installation

Generate a signing key once with `espsecure generate-signing-key --version 2 ../hp-ota.pem`. The build expects this private key one directory above the repository. Keep a secure backup and reuse it for every update. Never commit it.

```sh
curl -fL https://www.openprinting.org/download/printdriver/auxfiles/HP/plugins/hp_laserjet_1020.plugin -o hp_laserjet_1020.plugin
python tools/setup.py firmware hp_laserjet_1020.plugin
idf.py set-target esp32s3
idf.py build
```

For a blank board run `idf.py -p PORT -b 115200 flash monitor`. Replace PORT with the COM/UART device. Continue with [Wi-Fi setup](../README.md#connect-to-wi-fi). The optional offline provisioning tool `python tools/setup.py settings` generates private files locally, including `private/setup-password.txt`. The normal installation skips this tool.

## Existing boards

For pre-OTA boards, check the 16 MB flash size and back up your settings before migrating. Use the full USB flash command above once to install the bootloader, partition table and application. An application-only write cannot add OTA partitions.

For subsequent updates, build with the same key and follow [Update over Wi-Fi](../README.md#update-over-wi-fi). Select only the signed application. Never upload the bootloader, a merged flash image or an unsigned build.

## Checks

With CUPS ipptool installed, query the printer and validate a job without using paper.

```sh
ipptool -tv ipp://hp1020.local:631/ipp/print get-printer-attributes.test tests/validate.test
```

To print one A4 PWG Raster file, run `ipptool -C -tv -f sample.pwg ipp://hp1020.local:631/ipp/print tests/mobile.test`. For an offline conversion, compile `cc -O2 -Imain tests/native.c main/raster.c main/jbig/*.c -o /tmp/hp1020-convert` and pipe a PWG Raster file into it. Standard output is a binary ZjStream job.

