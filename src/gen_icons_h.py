"""
Run this script before building to embed .ico files into icons_data.h
Usage: python gen_icons_h.py
"""
import os, sys, re
from PIL import Image

SIZES = [16, 24, 32, 48, 64, 128, 256]
SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
ICO_DIR    = os.path.join(SCRIPT_DIR, "icons")
OUT_H      = os.path.join(SCRIPT_DIR, "icons_data.h")

def make_full_ico(src_path: str) -> bytes:
    img = Image.open(src_path)
    frames = []
    try:
        while True:
            frames.append(img.copy().convert("RGBA"))
            img.seek(img.tell() + 1)
    except EOFError:
        pass
    if not frames:
        frames = [img.convert("RGBA")]
    src = max(frames, key=lambda f: f.width)
    images = [src.resize((s, s), Image.LANCZOS) for s in SIZES]
    import io
    buf = io.BytesIO()
    images[-1].save(buf, format="ICO",
                    sizes=[(s, s) for s in SIZES],
                    append_images=images[:-1])
    return buf.getvalue()

def to_c_array(name: str, data: bytes) -> str:
    hex_bytes = ", ".join(f"0x{b:02x}" for b in data)
    return (f"static const unsigned char {name}_data[] = {{\n"
            f"    {hex_bytes}\n}};\n"
            f"static const unsigned int {name}_size = {len(data)};\n")

def safe_name(filename: str) -> str:
    name = os.path.splitext(filename)[0]
    # Remove trailing numeric IDs like _186046, _99347
    name = re.sub(r'_\d+$', '', name)
    # Remove duplicate underscores
    name = re.sub(r'_+', '_', name).strip('_')
    return "".join(c if c.isalnum() else '_' for c in name)

def main():
    ico_files = sorted(f for f in os.listdir(ICO_DIR) if f.lower().endswith(".ico"))
    if not ico_files:
        print("No .ico files found in", ICO_DIR); sys.exit(1)

    entries = []  # (safe_name, original_filename)
    chunks  = []

    for fname in ico_files:
        path = os.path.join(ICO_DIR, fname)
        sname = safe_name(fname)
        print(f"  Processing {fname} -> {sname}")
        data = make_full_ico(path)
        chunks.append(to_c_array(sname, data))
        entries.append((sname, fname))

    # Build header
    lines = ["#pragma once", "#include <cstddef>", ""]
    lines += chunks

    # Index table
    lines.append("struct IcoResource { const unsigned char* data; unsigned int size; const char* name; };")
    lines.append(f"static const IcoResource g_ico_resources[] = {{")
    for sname, fname in entries:
        display = os.path.splitext(fname)[0]
        display = re.sub(r'_\d+$', '', display).replace('_', ' ').strip()
        lines.append(f'    {{ {sname}_data, {sname}_size, "{display}" }},')
    lines.append("};")
    lines.append(f"static const int g_ico_count = {len(entries)};")

    with open(OUT_H, "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")
    print(f"\nDone: {OUT_H}  ({len(entries)} icons)")

if __name__ == "__main__":
    main()
