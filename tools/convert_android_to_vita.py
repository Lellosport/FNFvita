import os
import shutil
import struct
import json
import xml.etree.ElementTree as ET
from concurrent.futures import ThreadPoolExecutor
from PIL import Image
import texture2ddecoder

SRC_DIR = "android_assets/assets"
DST_DIR = "vita_assets"

SKIP_EXTS = {".mp4", ".mkv", ".fla", ".hxc", ".frag", ".srt"}

def decode_astc_to_pil(astc_path):
    with open(astc_path, "rb") as f:
        header = f.read(16)
        data = f.read()
    magic, bx, by, bz, wx, wy, wz = struct.unpack("<IBBB3s3s3s", header)
    if magic != 0x5CA1AB13:
        raise ValueError(f"Header ASTC non valido in {astc_path}")
    w = int.from_bytes(wx, "little")
    h = int.from_bytes(wy, "little")
    rgba_bytes = texture2ddecoder.decode_astc(data, w, h, bx, by)
    # texture2ddecoder restituisce BGRA8888; Pillow "RGBA" con raw decoder "BGRA" converte al volo!
    img = Image.frombytes("RGBA", (w, h), rgba_bytes, "raw", "BGRA")
    return img

def process_file(rel_path):
    src_path = os.path.join(SRC_DIR, rel_path)
    ext = os.path.splitext(rel_path)[1].lower()
    if ext in SKIP_EXTS:
        return "skipped"

    dst_path = os.path.join(DST_DIR, rel_path)
    os.makedirs(os.path.dirname(dst_path), exist_ok=True)

    # Caso 1: File .astc -> decodifica in .png, ridimensiona per PS Vita e scala XML/JSON
    if ext == ".astc":
        base_no_ext = os.path.splitext(dst_path)[0]
        out_png = base_no_ext + ".png"
        src_base = os.path.splitext(src_path)[0]
        has_xml = os.path.exists(src_base + ".xml")
        has_json = os.path.exists(src_base + ".json")

        img = decode_astc_to_pil(src_path)
        w, h = img.size
        max_dim = 2048 if (has_xml or has_json) else 1024
        scale = 1.0
        if w > max_dim or h > max_dim:
            scale = max_dim / max(w, h)
            img = img.resize((max(1, int(round(w * scale))), max(1, int(round(h * scale)))), Image.Resampling.LANCZOS)
        img.save(out_png, "PNG")

        if has_xml:
            scale_xml(src_base + ".xml", base_no_ext + ".xml", scale)
        if has_json:
            scale_spritemap_json(src_base + ".json", base_no_ext + ".json", scale)
        return "astc_converted"

    # Caso 2: File .png nativo -> verifica se c'è un .astc gemello (priorità a PNG o ASTC), ridimensiona per PS Vita
    if ext == ".png":
        src_base = os.path.splitext(src_path)[0]
        base_no_ext = os.path.splitext(dst_path)[0]
        has_xml = os.path.exists(src_base + ".xml")
        has_json = os.path.exists(src_base + ".json")

        img = Image.open(src_path).convert("RGBA")
        w, h = img.size
        max_dim = 2048 if (has_xml or has_json) else 1024
        scale = 1.0
        if w > max_dim or h > max_dim:
            scale = max_dim / max(w, h)
            img = img.resize((max(1, int(round(w * scale))), max(1, int(round(h * scale)))), Image.Resampling.LANCZOS)
        img.save(dst_path, "PNG")

        if has_xml and not os.path.exists(base_no_ext + ".xml"):
            scale_xml(src_base + ".xml", base_no_ext + ".xml", scale)
        if has_json and not os.path.exists(base_no_ext + ".json"):
            scale_spritemap_json(src_base + ".json", base_no_ext + ".json", scale)
        return "png_processed"

    # Caso 3: XML/JSON associati a un'immagine vengono già scalati insieme all'immagine; gli altri JSON (chart, metadata, levels, characters) si copiano intatti
    if ext == ".xml":
        src_base = os.path.splitext(src_path)[0]
        if os.path.exists(src_base + ".astc") or os.path.exists(src_base + ".png"):
            return "xml_handled"
        shutil.copy2(src_path, dst_path)
        return "copied"

    if ext == ".json":
        src_base = os.path.splitext(src_path)[0]
        if os.path.basename(src_path).startswith("spritemap") and (os.path.exists(src_base + ".astc") or os.path.exists(src_base + ".png")):
            return "json_handled"
        shutil.copy2(src_path, dst_path)
        return "copied"

    # Caso 4: OGG, TXT, ecc. -> copia diretta
    shutil.copy2(src_path, dst_path)
    return "copied"

import re
def scale_xml(src_xml, dst_xml, scale):
    with open(src_xml, "r", encoding="utf-8-sig", errors="replace") as f:
        txt = f.read()
    if abs(scale - 1.0) > 1e-5:
        def repl(m):
            attr, val = m.group(1), float(m.group(2))
            return f'{attr}="{int(round(val * scale))}"'
        txt = re.sub(r'\b(x|y|width|height|frameX|frameY|frameWidth|frameHeight)="([-0-9.]+)"', repl, txt)
    with open(dst_xml, "w", encoding="utf-8") as f:
        f.write(txt)

def scale_spritemap_json(src_json, dst_json, scale):
    with open(src_json, "r", encoding="utf-8-sig") as f:
        data = json.load(f)
    if abs(scale - 1.0) > 1e-5 and "ATLAS" in data and "SPRITES" in data["ATLAS"]:
        for item in data["ATLAS"]["SPRITES"]:
            sp = item.get("SPRITE", {})
            for k in ["x", "y", "w", "h"]:
                if k in sp:
                    sp[k] = int(round(sp[k] * scale))
    with open(dst_json, "w", encoding="utf-8") as f:
        json.dump(data, f, separators=(",", ":"))

def main():
    if os.path.exists(DST_DIR):
        shutil.rmtree(DST_DIR)
    os.makedirs(DST_DIR, exist_ok=True)

    all_files = []
    for root, _, files in os.walk(SRC_DIR):
        for fn in files:
            full = os.path.join(root, fn)
            all_files.append(os.path.relpath(full, SRC_DIR))

    print(f"Avvio conversione multithread di {len(all_files)} file da Android a PS Vita...")
    stats = {}
    with ThreadPoolExecutor() as ex:
        for res in ex.map(process_file, all_files):
            stats[res] = stats.get(res, 0) + 1

    print("Conversione completata! Statistiche:", stats)

if __name__ == "__main__":
    main()
