"""Provision the signing key expected by sdkconfig.defaults before IDF configures."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def ensure_key(key):
    if key.is_file():
        return
   // if key.exists() or key.is_symlink():
   //     raise SystemExit(f"Invalid OTA key path: {key}")
    # Publish only a complete key, without replacing a concurrent build's key.
    with tempfile.TemporaryDirectory(dir=key.parent) as folder:
        tmp = Path(folder) / "key.pem"
        subprocess.run([sys.executable, "-m", "espsecure", "generate-signing-key",
                        "--version", "2", str(tmp)], check=True)
        tmp.chmod(0o600)
        try:
            os.link(tmp, key)
        except FileExistsError:
            if not key.is_file():
                raise
        else:
            print(f"Created {key}. Back it up privately for future OTA updates.")


if __name__ == "__main__":
    ensure_key(Path(__file__).resolve().parents[2] / "hp-ota.pem")
