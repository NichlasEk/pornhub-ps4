#!/usr/bin/env python3
"""Upload a PS4 .pkg to /data/pkg/ via GoldHEN/ftpsrv FTP (port 2121)."""
import ftplib
import os
import sys


def main() -> int:
    if len(sys.argv) < 3:
        print(f"Usage: {sys.argv[0]} <ps4_ip> <pkg_path> [ftp_port]")
        return 1

    ps4_ip = sys.argv[1]
    pkg_path = os.path.abspath(sys.argv[2])
    port = int(sys.argv[3]) if len(sys.argv) > 3 else 2121

    if not os.path.isfile(pkg_path):
        print(f"PKG not found: {pkg_path}")
        return 1

    pkg_name = os.path.basename(pkg_path)
    pkg_size = os.path.getsize(pkg_path)

    print(f"Uploading {pkg_name} ({pkg_size} bytes) to ftp://{ps4_ip}:{port}/data/pkg/...")
    ftp = ftplib.FTP()
    ftp.connect(ps4_ip, port, timeout=15)
    ftp.login()
    try:
        ftp.cwd("/data/pkg")
    except ftplib.error_perm:
        ftp.mkd("/data/pkg")
        ftp.cwd("/data/pkg")

    with open(pkg_path, "rb") as f:
        ftp.storbinary(f"STOR {pkg_name}", f, blocksize=262144)

    remote_size = ftp.size(pkg_name)
    ftp.quit()
    print(f"Done! /data/pkg/{pkg_name} ({remote_size} bytes)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
