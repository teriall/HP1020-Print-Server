#!/bin/bash
set -eu
cd "$(dirname "$0")"
[[ "${1:-}" == hp1020.local ]] || echo "${1:-}" | awk -F. 'NF!=4{exit 1}{for(i=1;i<=4;i++)if($i!~/^[0-9]+$/ || $i>255)exit 1}' || exit 1
nc -G 4 -z "$1" 9100 || { echo 'Порт 9100 недоступен'; exit 1; }
d=/Library/Printers/HP1020
install -d -o root -g wheel -m 755 "$d"
install -o root -g wheel -m 755 raster rastertohp1020 foo2zjs "$d/"
cupstestppd HP1020.ppd
lpadmin -p HP1020_ESP32 -D 'HP LaserJet 1020 Wi-Fi' -E -v "socket://$1:9100" -P HP1020.ppd
