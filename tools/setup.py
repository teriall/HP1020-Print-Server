"""Generate a private settings image or extract the verified HP firmware."""
import argparse
import base64
import csv
import getpass
import gzip
import hashlib
import os
from pathlib import Path
import secrets
import subprocess
import sys
import tarfile
import tempfile

ROOT = Path(__file__).resolve().parents[1]
DIGEST = "9a6d03c858d9cf64ba86fdbe6cf0beec1297d2e45e606162b19f3857efae4ff4"


def firmware(plugin):
    with tarfile.open(plugin, "r:gz") as archive:
        with archive.extractfile("hp_laserjet_1020.fw.gz") as compressed:
            data = gzip.GzipFile(fileobj=compressed).read(129000)
    if hashlib.sha256(data).hexdigest() != DIGEST:
        raise SystemExit("Unexpected HP firmware. Check the source before building.")
    (ROOT / "main/sihp1020.dl").write_bytes(data)
    print("HP firmware verified.")


def settings():
    folder = ROOT / "private"
    folder.mkdir(mode=0o700, exist_ok=True)
    target = folder / "settings.bin"
    if target.exists():
        raise SystemExit("Existing settings preserved. Back up the private directory first.")
    ssid = input("Wi-Fi SSID (leave empty for setup AP): ").encode()
    password = getpass.getpass("Wi-Fi password: ").encode() if ssid else b""
    if len(ssid) > 32 or (ssid and not 8 <= len(password) <= 63):
        raise SystemExit("SSID must fit 32 bytes. Password must be 8–63 bytes.")
    admin = getpass.getpass("Choose web admin password (8–63 bytes): ")
    if not 8 <= len(admin.encode()) <= 63 or admin != getpass.getpass("Repeat: "):
        raise SystemExit("Invalid password or mismatch.")
    auth = base64.b64encode(("admin:" + admin).encode()).decode()
    ap = secrets.token_urlsafe(15)
    profiles = (ssid.ljust(33, b"\0") + password.ljust(65, b"\0")).ljust(490, b"\0")
    with tempfile.TemporaryDirectory(dir=folder) as temp:
        path = Path(temp) / "settings.csv"
        with path.open("w", newline="") as out:
            csv.writer(out).writerows([
                ["key", "type", "encoding", "value"],
                ["portal", "namespace", "", ""],
                ["admin_v2", "data", "string", "Basic " + auth],
                ["ap", "data", "string", ap],
                ["profiles", "data", "hex2bin", profiles.hex()],
            ])
        result = Path(temp) / "settings.bin"
        subprocess.run([sys.executable, "-m", "esp_idf_nvs_partition_gen",
                        "generate", str(path), str(result), "0x6000"], check=True)
        if result.stat().st_size != 0x6000:
            raise SystemExit("Unexpected NVS image size.")
        (folder / "setup-password.txt").write_text(ap + "\n")
        result.replace(target)
    print("Keep private/ local. HP1020-Setup password saved to private/setup-password.txt.")


if __name__ == "__main__":
    os.umask(0o077)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=["firmware", "settings"])
    parser.add_argument("plugin", type=Path, nargs="?")
    args = parser.parse_args()
    if args.action == "firmware":
        if not args.plugin:
            parser.error("Provide the path to hp_laserjet_1020.plugin")
        firmware(args.plugin)
    else:
        settings()
