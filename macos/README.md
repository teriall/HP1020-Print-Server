# macOS RAW queue

Run from this directory on a Mac with the Command Line Tools installed. The web interface should show **Ready to print**.

```sh
git clone https://github.com/OpenPrinting/foo2zjs.git foo2zjs-src
git -C foo2zjs-src checkout 80499ed5bf6caa2963ad337e37cfda78a80aab1e
make -C foo2zjs-src jbig.o jbig_ar.o
make -C foo2zjs-src LIBJBG='jbig.o jbig_ar.o' foo2zjs
cp foo2zjs-src/foo2zjs .
xcrun clang -O2 -o raster raster.c -lcups
sudo /bin/bash ./install.sh hp1020.local
```

The installer checks port 9100, copies the filter to `/Library/Printers/HP1020` and creates or updates the queue `HP1020_ESP32`. If mDNS is unavailable, substitute the board's current IPv4 address. The filter handles A4 at 600 dpi. This setup uses legacy CUPS PPD support.
