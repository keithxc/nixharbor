#!/usr/bin/env python3
"""Check relationships between desktop assets beyond the standard XML validators."""

import argparse
import configparser
from pathlib import Path
import struct
from urllib.parse import urlsplit
import xml.etree.ElementTree as ET


def check(condition, message):
    if not condition:
        raise ValueError(message)


def validate(root, prefix):
    desktop = root / "packaging/nixharbor.desktop"
    parser = configparser.ConfigParser(interpolation=None)
    parser.optionxform = str
    parser.read(desktop, encoding="utf-8")
    entry = parser["Desktop Entry"]

    metainfo, = desktop.parent.glob("*.metainfo.xml")
    component = ET.parse(metainfo).getroot()
    check(metainfo.name == component.findtext("id") + ".metainfo.xml", "Component ID mismatch")
    check(component.findtext("launchable[@type='desktop-id']") == desktop.name, "Launcher mismatch")
    check(component.findtext("icon[@type='stock']") == entry["Icon"], "Icon name mismatch")
    for suffix, selector in [("", ""), ("[zh_CN]", "[@{http://www.w3.org/XML/1998/namespace}lang='zh_CN']")]:
        check(component.findtext("name" + selector) == entry["Name" + suffix], "App name mismatch")
        check(entry["Comment" + suffix].strip(), "Missing desktop description")
    release = component.find("releases/release")
    check(release.get("version") == (root / "VERSION").read_text().strip(), "Release version mismatch")
    svg = desktop.with_name(entry["Icon"] + ".svg")
    check(ET.parse(svg).getroot().get("viewBox"), "Missing scalable icon")

    for image in component.findall("screenshots/screenshot/image"):
        # The public screenshot URLs map to the corresponding files in this checkout.
        url = urlsplit(image.text)
        check(url.scheme == "https" and "/docs/screenshots/" in url.path, "Unexpected screenshot URL")
        path = root / "docs/screenshots" / Path(url.path).name
        with path.open("rb") as png:
            header = png.read(24)
        check(header.startswith(b"\x89PNG\r\n\x1a\n") and header[12:16] == b"IHDR", f"Invalid PNG: {path}")
        size = struct.unpack(">II", header[16:24])
        check(size == (int(image.get("width")), int(image.get("height"))), f"Wrong screenshot size: {path}")

    if prefix:
        check((prefix / "bin" / entry["Exec"]).is_file(), "Missing launcher binary")
        for directory, asset in [("applications", desktop), ("metainfo", metainfo),
                                 ("icons/hicolor/scalable/apps", svg)]:
            installed = prefix / "share" / directory / asset.name
            check(installed.read_bytes() == asset.read_bytes(), f"Installed asset mismatch: {installed}")
    print("Desktop metadata, icon and screenshot references agree.")


if __name__ == "__main__":
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument("--source-root", type=Path, required=True)
    args.add_argument("--installed-prefix", type=Path)
    options = args.parse_args()
    validate(options.source_root, options.installed_prefix)
