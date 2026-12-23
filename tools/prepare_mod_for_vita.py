#!/usr/bin/env python3
"""
Prepara una mod V-Slice (PC/Android, es. DDTO++_V10_RELEASE) per PS Vita:
1. Decodifica le texture Android .astc in .png (usando texture2ddecoder + Pillow),
   ridimensionandole a <= MAX_TEX_DIM (default 1024px = max 4 MB VRAM ciascuna).
2. Ridimensiona eventuali .png > MAX_TEX_DIM a <= MAX_TEX_DIM.
3. Aggiorna i corrispondenti Sparrow .xml scalando le coordinate e aggiungendo vitaScale="..."
   cosi' il motore FNFVita disegna gli sprite alla dimensione originale 1:1.
4. Rimuove file inutili/incompatibili (.astc dopo conversione, .pdn, .psd, .gif, desktop.ini).
5. Scrive il marker .vita_optimized (v2, max_dim=1024).

Uso:
  python3 tools/prepare_mod_for_vita.py /percorso/alla/mod [--max-dim 1024] [--dry-run]
"""

import argparse
import os
import sys
import xml.etree.ElementTree as ET
from PIL import Image

try:
    import texture2ddecoder
except ImportError:
    texture2ddecoder = None


def update_sparrow_xml(png_path: str, div: int) -> bool:
    if div <= 1:
        return False
    base = os.path.splitext(png_path)[0]
    xml_path = base + ".xml"
    if not os.path.exists(xml_path):
        xml_path = base + ".XML"
        if not os.path.exists(xml_path):
            return False
    try:
        tree = ET.parse(xml_path)
        root = tree.getroot()
        if root.tag != "TextureAtlas":
            return False
        prev_scale = float(root.attrib.get("vitaScale", "1.0"))
        if prev_scale <= 0.0:
            prev_scale = 1.0
        root.attrib["vitaScale"] = f"{prev_scale * div:g}"

        for st in root.findall("SubTexture"):
            for attr, clamp_pos in (
                ("x", False), ("y", False),
                ("width", True), ("height", True),
                ("frameX", False), ("frameY", False),
                ("frameWidth", True), ("frameHeight", True),
            ):
                if attr in st.attrib:
                    v = int(st.attrib[attr])
                    nv = int(round(v / div))
                    if clamp_pos and v > 0 and nv < 1:
                        nv = 1
                    st.attrib[attr] = str(nv)
        tree.write(xml_path, encoding="utf-8", xml_declaration=True)
        return True
    except Exception as e:
        print(f"  [WARN] XML update failed for {xml_path}: {e}")
        return False


def decode_astc_to_png(astc_path: str, max_dim: int, dry_run: bool) -> tuple[bool, int]:
    if texture2ddecoder is None:
        print(f"  [WARN] texture2ddecoder non installato, impossibile convertire {astc_path}")
        return False, 1
    with open(astc_path, "rb") as f:
        data = f.read()
    if len(data) < 16 or data[:4] != b"\x13\xab\xa1\x5c":
        return False, 1

    bw, bh = data[4], data[5]
    w = int.from_bytes(data[7:10], "little")
    h = int.from_bytes(data[10:13], "little")
    div = 1
    while (w // div) > max_dim or (h // div) > max_dim:
        div *= 2

    png_path = os.path.splitext(astc_path)[0] + ".png"
    if dry_run:
        print(f"  [DRY] ASTC {w}x{h} (block {bw}x{bh}) -> PNG {w//div}x{h//div} (div={div}): {png_path}")
        return True, div

    raw = texture2ddecoder.decode_astc(data[16:], w, h, bw, bh)
    img = Image.frombytes("RGBA", (w, h), raw, "raw", "BGRA")
    if div > 1:
        img = img.resize((max(1, w // div), max(1, h // div)), Image.Resampling.LANCZOS)
    img.save(png_path, "PNG", optimize=False, compress_level=3)
    update_sparrow_xml(png_path, div)
    return True, div


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("mod_dir", help="Cartella della mod da convertire/ottimizzare")
    ap.add_argument("--max-dim", type=int, default=1024, help="Dimensione massima texture per PS Vita (default 1024)")
    ap.add_argument("--dry-run", action="store_true", help="Mostra cosa verrebbe fatto senza modificare i file")
    args = ap.parse_args()

    mod_dir = os.path.abspath(args.mod_dir)
    if not os.path.isdir(mod_dir):
        print(f"Errore: cartella non trovata: {mod_dir}")
        sys.exit(1)

    astc_converted = 0
    astc_removed = 0
    png_resized = 0
    xml_updated = 0
    junk_removed = 0

    for dp, _, fns in os.walk(mod_dir):
        fnset = set(fns)
        for fn in sorted(fns):
            full = os.path.join(dp, fn)
            ext = os.path.splitext(fn)[1].lower()

            if ext in (".pdn", ".psd", ".gif", ".ini"):
                junk_removed += 1
                if not args.dry_run:
                    os.remove(full)
                continue

            if ext == ".astc":
                base = fn[:-5]
                has_png = (base + ".png") in fnset or (base + ".PNG") in fnset
                if not has_png:
                    ok, div = decode_astc_to_png(full, args.max_dim, args.dry_run)
                    if ok:
                        astc_converted += 1
                astc_removed += 1
                if not args.dry_run:
                    os.remove(full)
                continue

            if ext == ".png":
                try:
                    with Image.open(full) as im:
                        w, h = im.size
                        if w > args.max_dim or h > args.max_dim:
                            div = 1
                            while (w // div) > args.max_dim or (h // div) > args.max_dim:
                                div *= 2
                            if not args.dry_run:
                                resized = im.convert("RGBA").resize(
                                    (max(1, w // div), max(1, h // div)), Image.Resampling.LANCZOS
                                )
                                resized.save(full, "PNG", optimize=False, compress_level=3)
                                if update_sparrow_xml(full, div):
                                    xml_updated += 1
                            png_resized += 1
                except Exception as e:
                    print(f"  [WARN] PNG skip {full}: {e}")

    if not args.dry_run:
        marker = os.path.join(mod_dir, ".vita_optimized")
        with open(marker, "w") as mf:
            mf.write(f"version=2\nmax_dim={args.max_dim}\noptimized=1\nresized={png_resized}\nastc_converted={astc_converted}\n")

    print(
        f"Completato ({'DRY-RUN' if args.dry_run else 'APPLICATO'}): "
        f"ASTC->PNG={astc_converted}, ASTC rimossi={astc_removed}, "
        f"PNG ridimensionati={png_resized}, XML aggiornati={xml_updated}, junk rimossi={junk_removed}"
    )


if __name__ == "__main__":
    main()
