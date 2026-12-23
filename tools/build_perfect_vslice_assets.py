import os
import re
import glob
import json
import math
import struct
import shutil
from concurrent.futures import ThreadPoolExecutor
from PIL import Image
import texture2ddecoder

SRC_DIR = "android_assets/assets"
DST_DIR = "vita_assets"

# Conserva il fattore di riduzione (orig_w / vita_w) di ogni immagine per compensarlo nei JSON!
RESIZE_RATIOS = {}

def get_image_Key(rel_no_ext):
    return rel_no_ext.replace("\\", "/")

def decode_astc_to_pil(astc_path):
    with open(astc_path, "rb") as f:
        header = f.read(16)
        data = f.read()
    magic, bx, by, bz, wx, wy, wz = struct.unpack("<IBBB3s3s3s", header)
    if magic != 0x5CA1AB13:
        raise ValueError(f"Invalid ASTC: {astc_path}")
    w = int.from_bytes(wx, "little")
    h = int.from_bytes(wy, "little")
    rgba = texture2ddecoder.decode_astc(data, w, h, bx, by)
    return Image.frombytes("RGBA", (w, h), rgba, "raw", "BGRA")

def scale_xml_file(src_xml, dst_xml, scale):
    with open(src_xml, "r", encoding="utf-8-sig", errors="replace") as f:
        txt = f.read()
    if abs(scale - 1.0) > 1e-5:
        def repl(m):
            attr, val = m.group(1), float(m.group(2))
            if attr in ("width", "height", "frameWidth", "frameHeight"):
                return f'{attr}="{max(1, int(round(val * scale)))}"'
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
                    sp[k] = max(1, int(round(sp[k] * scale))) if k in ("w", "h") else int(round(sp[k] * scale))
    with open(dst_json, "w", encoding="utf-8") as f:
        json.dump(data, f, separators=(",", ":"))

# ---------------------------------------------------------
# Compilatore Adobe Animate Texture Atlas -> Sparrow v2
# Con rotazione corretta (270 deg) e Transformation Point!
# ---------------------------------------------------------
def mat_mul(m1, m2):
    a1, b1, c1, d1, tx1, ty1 = m1
    a2, b2, c2, d2, tx2, ty2 = m2
    return [
        a1*a2 + c1*b2,
        b1*a2 + d1*b2,
        a1*c2 + c1*d2,
        b1*c2 + d1*d2,
        a1*tx2 + c1*ty2 + tx1,
        b1*tx2 + d1*ty2 + ty1
    ]

def mat_inv(m):
    a, b, c, d, tx, ty = m
    det = a*d - b*c
    if abs(det) < 1e-9:
        return [1, 0, 0, 1, 0, 0]
    inv = 1.0 / det
    ia, ib, ic, id_ = d*inv, -b*inv, -c*inv, a*inv
    return [ia, ib, ic, id_, -(ia*tx + ic*ty), -(ib*tx + id_*ty)]

def parse_matrix(node):
    if "M3D" in node:
        m = node["M3D"]
        return [m[0], m[1], m[4], m[5], m[12], m[13]]
    if "MX" in node:
        return list(node["MX"])
    return [1.0, 0.0, 0.0, 1.0, 0.0, 0.0]

class AnimateCompiler:
    def __init__(self, folder):
        with open(os.path.join(folder, "Animation.json"), "r", encoding="utf-8-sig") as f:
            self.anim_data = json.load(f)
        self.sprites = {}
        self.sheets = {}
        for sm_json in sorted(glob.glob(os.path.join(folder, "spritemap*.json"))):
            base = os.path.splitext(sm_json)[0]
            sm_png = base + ".png"
            if not os.path.exists(sm_png):
                continue
            idx = len(self.sheets)
            self.sheets[idx] = Image.open(sm_png).convert("RGBA")
            with open(sm_json, "r", encoding="utf-8-sig") as f:
                sdata = json.load(f)
            for item in sdata.get("ATLAS", {}).get("SPRITES", []):
                sp = item["SPRITE"]
                self.sprites[sp["name"]] = (idx, sp)
        self.symbols = {}
        for sym in self.anim_data.get("SD", {}).get("S", []):
            self.symbols[sym["SN"]] = sym["TL"]

    def get_tl_len(self, tl):
        mx = 1
        for l in tl.get("L", []):
            for fr in l.get("FR", []):
                mx = max(mx, fr.get("I", 0) + fr.get("DU", 1))
        return mx

    def collect(self, tl, f_idx, p_mat, out):
        for layer in reversed(tl.get("L", [])):
            for fr in layer.get("FR", []):
                st = fr.get("I", 0)
                du = fr.get("DU", 1)
                if st <= f_idx < st + du:
                    rel = f_idx - st
                    for el in fr.get("E", []):
                        if "ASI" in el:
                            asi = el["ASI"]
                            out.append((asi["N"], mat_mul(p_mat, parse_matrix(asi))))
                        elif "SI" in el:
                            si = el["SI"]
                            sn = si.get("SN", "")
                            if sn in self.symbols:
                                sub_tl = self.symbols[sn]
                                slen = max(1, self.get_tl_len(sub_tl))
                                ff = si.get("FF", 0)
                                lp = si.get("LP", "LP")
                                sf = ff if lp == "SF" else (min(slen - 1, ff + rel) if lp == "PO" else (ff + rel) % slen)
                                self.collect(sub_tl, sf, mat_mul(p_mat, parse_matrix(si)), out)

    def render_frame(self, main_tl, f_idx):
        draws = []
        self.collect(main_tl, f_idx, [1, 0, 0, 1, 0, 0], draws)
        if not draws:
            return None
        min_x, min_y, max_x, max_y = 1e9, 1e9, -1e9, -1e9
        prep = []
        for name, m in draws:
            if name not in self.sprites:
                continue
            s_idx, sp = self.sprites[name]
            crop = self.sheets[s_idx].crop((sp["x"], sp["y"], sp["x"] + sp["w"], sp["y"] + sp["h"]))
            if sp.get("rotated", False):
                # In Adobe Animate spritemap, rotated=true significa ruotato di 90 gradi orari: per raddrizzarlo serve 270 (-90)!
                crop = crop.rotate(90, expand=True)
            cw, ch = crop.size
            for cx, cy in ((0, 0), (cw, 0), (0, ch), (cw, ch)):
                px = m[0]*cx + m[2]*cy + m[4]
                py = m[1]*cx + m[3]*cy + m[5]
                min_x, min_y = min(min_x, px), min(min_y, py)
                max_x, max_y = max(max_x, px), max(max_y, py)
            prep.append((crop, m))
        if not prep or max_x <= min_x or max_y <= min_y:
            return None
        ox = int(math.floor(min_x)) - 2
        oy = int(math.floor(min_y)) - 2
        ow = min(1200, max(4, int(math.ceil(max_x - ox)) + 4))
        oh = min(1200, max(4, int(math.ceil(max_y - oy)) + 4))
        canvas = Image.new("RGBA", (ow, oh), (0, 0, 0, 0))
        for crop, m in prep:
            ml = [m[0], m[1], m[2], m[3], m[4] - ox, m[5] - oy]
            inv = mat_inv(ml)
            warped = crop.transform((ow, oh), Image.Transform.AFFINE, (inv[0], inv[2], inv[4], inv[1], inv[3], inv[5]), resample=Image.Resampling.BILINEAR)
            canvas = Image.alpha_composite(canvas, warped)
        return (canvas, ox, oy)

def compile_animate_folder(folder):
    comp = AnimateCompiler(folder)
    main_tl = comp.anim_data.get("AN", {}).get("TL", {})
    labels = []
    for l in main_tl.get("L", []):
        for fr in l.get("FR", []):
            if fr.get("N"):
                labels.append((fr["N"], fr.get("I", 0), fr.get("DU", 1)))
    if not labels:
        sn = comp.anim_data.get("AN", {}).get("SN", "idle")
        labels.append((sn, 0, comp.get_tl_len(main_tl)))

    raw_frames = []
    min_ox, min_oy = 1e9, 1e9
    max_rx, max_ry = -1e9, -1e9
    for label, start, dur in labels:
        step = 2 if dur > 16 else 1
        idx = 0
        for f in range(start, start + dur, step):
            res = comp.render_frame(main_tl, f)
            if res:
                im, ox, oy = res
                raw_frames.append((f"{label}{idx:04d}", im, ox, oy))
                min_ox = min(min_ox, ox)
                min_oy = min(min_oy, oy)
                max_rx = max(max_rx, ox + im.width)
                max_ry = max(max_ry, oy + im.height)
                idx += 1
    if not raw_frames:
        return None

    ref_fw = max(1, int(max_rx - min_ox))
    ref_fh = max(1, int(max_ry - min_oy))

    total_area = sum(im.width * im.height for _, im, _, _ in raw_frames)
    pack_scale = 1.0
    if total_area > 2048 * 2048 * 0.72:
        pack_scale = math.sqrt((2048 * 2048 * 0.72) / total_area)

    packed = []
    cx, cy, rh = 2, 2, 0
    for name, im, ox, oy in raw_frames:
        # frameX e frameY in Sparrow v2 sono -(offset rispetto all'origine comune del personaggio)
        fx = -(ox - min_ox)
        fy = -(oy - min_oy)
        fw, fh = ref_fw, ref_fh
        if pack_scale < 0.99:
            nw = max(2, int(round(im.width * pack_scale)))
            nh = max(2, int(round(im.height * pack_scale)))
            im = im.resize((nw, nh), Image.Resampling.LANCZOS)
            fx = int(round(fx * pack_scale))
            fy = int(round(fy * pack_scale))
            fw = max(2, int(round(fw * pack_scale)))
            fh = max(2, int(round(fh * pack_scale)))
        if cx + im.width + 2 > 2048:
            cx = 2
            cy += rh + 2
            rh = 0
        if cy + im.height + 2 > 2048:
            break
        packed.append((name, im, cx, cy, fx, fy, fw, fh))
        cx += im.width + 2
        rh = max(rh, im.height)

    atlas_h = min(2048, max(4, cy + rh + 2))
    atlas = Image.new("RGBA", (2048, atlas_h), (0, 0, 0, 0))
    xml = ['<?xml version="1.0" encoding="utf-8"?>', f'<TextureAtlas imagePath="{os.path.basename(folder)}.png">']
    for name, im, px, py, fx, fy, fw, fh in packed:
        atlas.paste(im, (px, py))
        xml.append(f'  <SubTexture name="{name}" x="{px}" y="{py}" width="{im.width}" height="{im.height}" frameX="{fx}" frameY="{fy}" frameWidth="{fw}" frameHeight="{fh}"/>')
    xml.append('</TextureAtlas>')
    atlas.save(folder + ".png", "PNG")
    with open(folder + ".xml", "w", encoding="utf-8") as f:
        f.write("\n".join(xml))
    return 1.0 / pack_scale

def main():
    print("1. Ricalcolo rapporti di scala per tutte le immagini in vita_assets...")
    for root, _, files in os.walk(SRC_DIR):
        for fn in files:
            ext = os.path.splitext(fn)[1].lower()
            if ext not in (".astc", ".png"):
                continue
            src_full = os.path.join(root, fn)
            rel_no_ext = get_image_Key(os.path.splitext(os.path.relpath(src_full, SRC_DIR))[0])
            dst_png = os.path.join(DST_DIR, rel_no_ext + ".png")
            if not os.path.exists(dst_png):
                continue

            if ext == ".astc":
                with open(src_full, "rb") as f:
                    hdr = f.read(16)
                _, _, _, _, wx, wy, _ = struct.unpack("<IBBB3s3s3s", hdr)
                orig_w = int.from_bytes(wx, "little")
            else:
                with Image.open(src_full) as im:
                    orig_w = im.width

            with Image.open(dst_png) as vim:
                vita_w = vim.width

            if vita_w > 0 and orig_w > vita_w:
                RESIZE_RATIOS[rel_no_ext] = float(orig_w) / float(vita_w)

    print(f"   Trovate {len(RESIZE_RATIOS)} texture ridimensionate da compensare nei JSON!")

    print("2. Ricompilazione AnimateAtlas con frameX/frameY nativi...")
    for root, _, files in os.walk(SRC_DIR):
        if "Animation.json" in files:
            rel_dir = get_image_Key(os.path.relpath(root, SRC_DIR))
            dst_dir = os.path.join(DST_DIR, rel_dir)
            os.makedirs(dst_dir, exist_ok=True)
            # Ripristina temporaneamente Animation.json e spritemap in dst_dir se erano stati puliti
            for fn in files:
                sf = os.path.join(root, fn)
                ext = os.path.splitext(fn)[1].lower()
                if fn == "Animation.json":
                    shutil.copy2(sf, os.path.join(dst_dir, fn))
                elif fn.startswith("spritemap") and ext == ".astc":
                    im = decode_astc_to_pil(sf)
                    im.save(os.path.join(dst_dir, os.path.splitext(fn)[0] + ".png"), "PNG")
                elif fn.startswith("spritemap") and ext in (".png", ".json"):
                    shutil.copy2(sf, os.path.join(dst_dir, fn))
            try:
                inv_scale = compile_animate_folder(dst_dir)
                if inv_scale and inv_scale > 1.001:
                    RESIZE_RATIOS[rel_dir] = inv_scale
                shutil.rmtree(dst_dir, ignore_errors=True)
            except Exception as e:
                print(f"   [WARN] {rel_dir}: {e}")

    print("3. Baking dei fattori di scala originali nei JSON di stage e personaggi...")
    def resolve_ratio(raw_path, stage_dir="shared"):
        lib = stage_dir
        sub = raw_path
        if ":" in raw_path:
            lib, sub = raw_path.split(":", 1)
        for cand in [f"{lib}/images/{sub}", f"shared/images/{sub}", f"images/{sub}"]:
            if cand in RESIZE_RATIOS:
                return RESIZE_RATIOS[cand]
        return 1.0

    for st_file in glob.glob(os.path.join(SRC_DIR, "data/stages/*.json")):
        with open(st_file, "r", encoding="utf-8-sig") as f:
            data = json.load(f)
        sdir = data.get("directory", "shared")
        for p in data.get("props", []):
            ap = p.get("assetPath", "")
            r = resolve_ratio(ap, sdir)
            sc = p.get("scale", [1.0, 1.0])
            if isinstance(sc, (int, float)):
                sc = [float(sc), float(sc)]
            p["scale"] = [round(sc[0] * r, 4), round(sc[1] * r, 4)]
        dst_st = os.path.join(DST_DIR, "data/stages", os.path.basename(st_file))
        with open(dst_st, "w", encoding="utf-8") as f:
            json.dump(data, f, indent=2)

    for ch_file in glob.glob(os.path.join(SRC_DIR, "data/characters/*.json")):
        with open(ch_file, "r", encoding="utf-8-sig") as f:
            data = json.load(f)
        ap = data.get("assetPath", "")
        r = 1.0
        for wk in ["shared", "week1", "week2", "week3", "week4", "week5", "week6", "week7", "weekend1", "sserafim"]:
            r = resolve_ratio(ap, wk)
            if r != 1.0:
                break
        sc = float(data.get("scale", 1.0))
        data["scale"] = round(sc * r, 4)
        dst_ch = os.path.join(DST_DIR, "data/characters", os.path.basename(ch_file))
        with open(dst_ch, "w", encoding="utf-8") as f:
            json.dump(data, f, indent=2)

    print("COMPLETATO! Tutti i JSON in vita_assets/data/ ora hanno le scale compensate al pixel!")

if __name__ == "__main__":
    main()
