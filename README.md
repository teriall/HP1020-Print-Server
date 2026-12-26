# HP1020 Print Server

[Инструкция на русском](README.ru.md) · **Version 1.2.0**

Print over Wi-Fi from Android, Windows 11 or macOS with an ESP32-S3 and an HP LaserJet 1020. The board loads the printer firmware on power-up. You can save five Wi-Fi networks and check USB status in your browser.

Based on the original project shared by Roman Pankov, [@pankovr_tech](https://t.me/pankovr_tech).

Use the top-right menu to switch between English and Russian. The dashboard shows printer status, the last job result, the lifetime page count and daily, monthly and yearly totals.

![Dashboard with sample data in Russian](docs/dashboard.png)

[Mobile view](docs/mobile.png) · Both screenshots show sample data.

| Tab | Available controls |
| --- | --- |
| Home | Status, counters, last job, test page, transfer cancellation and USB reconnection |
| Information | Print history, CSV export, diagnostics and event log |
| Settings | Saved Wi-Fi networks, scanning and connection |
| Security | Administrator and HP1020-Setup passwords |
| Maintenance | Device name, restart, Wi-Fi update and rollback |

Connection details and quick links appear on the right, or below the main content on narrow screens.

Already running an OTA build? [Update over Wi-Fi](#update-over-wi-fi).

## Build and flash

Use an **ESP32-S3 N16R8** with separate USB and COM ports. Connect COM/UART with a data cable. Follow the [ESP-IDF 6.1.1 build and flashing guide](docs/BUILD.md), then return here for Wi-Fi setup. This source package excludes prebuilt images and HP firmware. Download the HP plugin separately as described in the guide and review its LICENSE before use.

## Connect to Wi-Fi

1. Join **HP1020-Setup** without a password. The setup page opened automatically on a Pixel 9. If it does not open, tap the sign-in notification or visit [192.168.4.1](http://192.168.4.1/).
2. A fresh board opens the dashboard directly. Under **Settings → Connect to home Wi-Fi**, choose **Scan networks**, select your 2.4 GHz WPA2/WPA3 network, enter its password and click **Save and connect**.
3. The hotspot closes when the board connects. Rejoin your home Wi-Fi and open [hp1020.local](http://hp1020.local/) or use the IP address from your router.

### Security → Optional security

Both protections start off. Anyone who can reach the board can change settings until you set an admin password. HTTP is unencrypted. Use a trusted network.

- **Protect setup Wi-Fi** sets a WPA2 password for HP1020-Setup. Use 8–63 printable ASCII characters. Restart the board with RST to apply changes.
- **Protect printer settings** sets the admin password for the web dashboard. Changes apply immediately. Sign in as admin next time you open the page.

If saved networks are unavailable, HP1020-Setup appears after about 22 seconds. Join it to add a network. If all five slots are full, forget one network first.

## Connect the printer

Disconnect power before wiring. Choose one method. The printer needs its own mains power.

![COM for power and USB for the printer](docs/otg.png)

Use a USB-C OTG adapter and a USB-A to USB-B printer cable. Check that the host port supplies 5 V on VBUS.

![Four hardwired USB connections](docs/wiring.png)

For permanent wiring, verify the USB-B pins by continuity with power disconnected. Never connect another host to the hardwired USB bus.

## Print

Power on both devices and wait for **Ready to print**. Allow about 35 seconds after the printer firmware loads.

- **Windows 11** — printer installation and printing were tested successfully on hardware.
- **Android** — enable the default print service. Open a document and choose **Print → HP LaserJet 1020 → A4**. Printing was tested on two Android phones, including a Google Pixel 9. IPP uses `ipp://hp1020.local:631/ipp/print` and PWG Raster.
- **macOS** — follow the [Mac driver guide](macos/README.md) to create a RAW queue on port 9100.

Single-sided monochrome A4, one job at a time. Use a trusted LAN only. HTTP and IPP are unencrypted, print ports accept unauthenticated jobs and flash settings are unencrypted.

The JBIG encoder by Markus Kuhn comes from [foo2zjs](https://github.com/OpenPrinting/foo2zjs/tree/80499ed5bf6caa2963ad337e37cfda78a80aab1e) with FreeRTOS scheduling changes. See [license](main/jbig/COPYING). Review HP firmware redistribution terms before sharing the binary.

## Update over Wi-Fi

1. Update the source and run `idf.py build`. Boards without OTA partitions need a one-time [full USB installation](docs/BUILD.md).
2. On your trusted LAN, open [hp1020.local](http://hp1020.local/) → **Maintenance → Server settings → Update over Wi-Fi**. Sign in if you set an administrator password. Updates are unavailable on HP1020-Setup.
3. Choose `build/hp1020_printserver.bin` and select **Install and restart**. Any printer state is allowed. **Restarting interrupts active print jobs.** Keep power connected.
4. Reopen the dashboard and check the version. Wi-Fi profiles and settings are retained. If the new application fails to confirm startup, the board rolls back on the next boot.


The five-tab dashboard was installed successfully over Wi-Fi on an ESP32-S3. In the previous single-page interface, open **Server settings** directly. Both builds report version 1.2.0. After reboot, reload the page and check for five tabs and a printer icon next to the model name.

Version 1.2.0 accepts application images without 4096-byte padding. If the previous dashboard rejects the file, back up your settings and install this version once via COM/UART using `idf.py -p PORT flash`. Use only the application for OTA. A merged factory image is for USB installation and can overwrite settings.

## Reading the counters

The printer confirms job completion separately from the computer queue. The last result stays visible until restart. The printer reports an empty tray after a failed feed attempt.

The lifetime count comes from the printer. Period totals track increases from the first reading, using the observation date in Europe/Warsaw. Undated pages appear separately.

## Dashboard controls

Use the home LAN. Anyone on this network can control and update the device unless you set an administrator password.

- **Print test page** prints an A4 sheet with an HP 1020 label, border and line patterns. **Reconnect USB** reopens the interface of a ready printer and checks HP firmware. It does not cycle power or interrupt a stalled USB transfer.
- **Cancel transfer** stops further transmission when the current operation returns. Pages already buffered may still print.
- **Server settings** lets you restart the ESP32 and change the host name. Use 1–31 ASCII letters, digits or internal hyphens without the .local suffix. Visit the new name with .local after reboot. Update saved printer queues if needed.
- **Roll back** becomes available after an update from this dashboard when the previous image is still available. Settings stay unchanged. Let jobs finish before restarting or rolling back.
- **Diagnostics** shows uptime, reset reason, free RAM and PSRAM, Wi-Fi signal, HP firmware, USB reconnections and the last 32 events since boot.
- **Print history** persists 20 recent PJL outcomes, cumulative completed, interrupted and unconfirmed counts, and up to 12 recorded months of page totals. Results depend on printer feedback. A cancel request alone does not confirm an interruption. Timestamps may be unavailable before clock sync. Month boundaries use CET/CEST. **Download CSV** exports counts and job timestamps in UTC. No document names or contents are stored.
