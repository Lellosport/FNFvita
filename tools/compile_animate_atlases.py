import os
import json
import math
import glob
from PIL import Image

def mat_mul(m1, m2):
    # Matrice 2D affine [a, b, c, d, tx, ty]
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
    inv_det = 1.0 / det
    ia = d * inv_det
    ib = -b * inv_det
    ic = -c * inv_det
    id_ = a * inv_det
    itx = -(ia*tx + ic*ty)
    ity = -(ib*tx + id_*ty)
    return [ia, ib, ic, id_, itx, ity]

def parse_matrix(node):
    if "M3D" in node:
        m = node["M3D"]
        return [m[0], m[1], m[4], m[5], m[12], m[13]]
    if "MX" in node:
        return list(node["MX"])
    return [1.0, 0.0, 0.0, 1.0, 0.0, 0.0]

class AnimateAtlasCompiler:
    def __init__(self, folder):
        self.folder = folder
        with open(os.path.join(folder, "Animation.json"), "r", encoding="utf-8-sig") as f:
            self.anim_data = json.load(f)

        self.sprites = {}
        self.sheets = {}
        for sm_json in sorted(glob.glob(os.path.join(folder, "spritemap*.json"))):
            base = os.path.splitext(sm_json)[0]
            sm_png = base + ".png"
            if not os.path.exists(sm_png):
                continue
            sheet_idx = len(self.sheets)
            self.sheets[sheet_idx] = Image.open(sm_png).convert("RGBA")
            with open(sm_json, "r", encoding="utf-8-sig") as f:
                sdata = json.load(f)
            for item in sdata.get("ATLAS", {}).get("SPRITES", []):
                sp = item["SPRITE"]
                self.sprites[sp["name"]] = (sheet_idx, sp)

        self.symbols = {}
        for sym in self.anim_data.get("SD", {}).get("S", []):
            self.symbols[sym["SN"]] = sym["TL"]

    def get_tl_length(self, tl):
        max_f = 1
        for layer in tl.get("L", []):
            for fr in layer.get("FR", []):
                max_f = max(max_f, fr.get("I", 0) + fr.get("DU", 1))
        return max_f

    def collect_draws(self, tl, frame_idx, parent_mat, out_list):
        layers = tl.get("L", [])
        # In Adobe Animate i layer sono dall'alto verso il basso: disegniamo al contrario (dal fondo)
        for layer in reversed(layers):
            for fr in layer.get("FR", []):
                start = fr.get("I", 0)
                dur = fr.get("DU", 1)
                if start <= frame_idx < start + dur:
                    rel_f = frame_idx - start
                    for elem in fr.get("E", []):
                        if "ASI" in elem:
                            asi = elem["ASI"]
                            m = mat_mul(parent_mat, parse_matrix(asi))
                            out_list.append((asi["N"], m))
                        elif "SI" in elem:
                            si = elem["SI"]
                            sn = si.get("SN", "")
                            if sn in self.symbols:
                                sub_tl = self.symbols[sn]
                                sub_len = max(1, self.get_tl_length(sub_tl))
                                ff = si.get("FF", 0)
                                lp = si.get("LP", "LP")
                                if lp == "SF":
                                    sub_f = ff
                                elif lp == "PO":
                                    sub_f = min(sub_len - 1, ff + rel_f)
                                else:
                                    sub_f = (ff + rel_f) % sub_len
                                m = mat_mul(parent_mat, parse_matrix(si))
                                self.collect_draws(sub_tl, sub_f, m, out_list)

    def render_frame(self, main_tl, frame_idx):
        draws = []
        self.collect_draws(main_tl, frame_idx, [1, 0, 0, 1, 0, 0], draws)
        if not draws:
            return None

        # Calcola bounding box globale del frame
        min_x, min_y = 1e9, 1e9
        max_x, max_y = -1e9, -1e9
        prepared = []
        for sp_name, m in draws:
            if sp_name not in self.sprites:
                continue
            sheet_idx, sp = self.sprites[sp_name]
            sheet = self.sheets[sheet_idx]
            crop = sheet.crop((sp["x"], sp["y"], sp["x"] + sp["w"], sp["y"] + sp["h"]))
            if sp.get("rotated", False):
                crop = crop.rotate(90, expand=True)
            cw, ch = crop.size
            corners = [(0, 0), (cw, 0), (0, ch), (cw, ch)]
            for cx, cy in corners:
                px = m[0]*cx + m[2]*cy + m[4]
                py = m[1]*cx + m[3]*cy + m[5]
                min_x = min(min_x, px)
                min_y = min(min_y, py)
                max_x = max(max_x, px)
                max_y = max(max_y, py)
            prepared.append((crop, m))

        if not prepared or max_x <= min_x or max_y <= min_y:
            return None

        ox = math.floor(min_x) - 2
        oy = math.floor(min_y) - 2
        ow = min(1024, max(4, int(math.ceil(max_x - ox)) + 4))
        oh = min(1024, max(4, int(math.ceil(max_y - oy)) + 4))
        canvas = Image.new("RGBA", (ow, oh), (0, 0, 0, 0))

        for crop, m in prepared:
            # Trasla nello spazio del canvas
            m_local = [m[0], m[1], m[2], m[3], m[4] - ox, m[5] - oy]
            inv = mat_inv(m_local)
            # PIL AFFINE richiede (a, c, tx, b, d, ty) dalla destinazione alla sorgente
            pil_coeffs = (inv[0], inv[2], inv[4], inv[1], inv[3], inv[5])
            warped = crop.transform((ow, oh), Image.Transform.AFFINE, pil_coeffs, resample=Image.Resampling.BILINEAR)
            canvas = Image.alpha_composite(canvas, warped)

        return (canvas, ox, oy)

def compile_folder(folder, out_base):
    comp = AnimateAtlasCompiler(folder)
    main_tl = comp.anim_data.get("AN", {}).get("TL", {})
    labels = []
    for layer in main_tl.get("L", []):
        for fr in layer.get("FR", []):
            if "N" in fr and fr["N"]:
                labels.append((fr["N"], fr.get("I", 0), fr.get("DU", 1)))

    if not labels:
        # Fallback: usa il simbolo principale SN se non ci sono label esplicite
        sn = comp.anim_data.get("AN", {}).get("SN", "idle")
        total = comp.get_tl_length(main_tl)
        labels.append((sn, 0, total))

    frames = []
    for label, start, dur in labels:
        step = 2 if dur > 16 else 1
        idx_out = 0
        for f in range(start, start + dur, step):
            res = comp.render_frame(main_tl, f)
            if res is not None:
                img, ox, oy = res
                frames.append((f"{label}{idx_out:04d}", img, ox, oy))
                idx_out += 1

    if not frames:
        return False

    # Impacchettamento shelf-packing in un singolo atlas <= 2048x2048
    total_area = sum(im.width * im.height for _, im, _, _ in frames)
    scale = 1.0
    if total_area > 2048 * 2048 * 0.72:
        scale = math.sqrt((2048 * 2048 * 0.72) / total_area)

    packed = []
    cur_x, cur_y, row_h = 2, 2, 0
    max_w = 2048
    for name, im, ox, oy in frames:
        if scale < 0.99:
            nw = max(2, int(round(im.width * scale)))
            nh = max(2, int(round(im.height * scale)))
            im = im.resize((nw, nh), Image.Resampling.LANCZOS)
            ox = int(round(ox * scale))
            oy = int(round(oy * scale))
        if cur_x + im.width + 2 > max_w:
            cur_x = 2
            cur_y += row_h + 2
            row_h = 0
        if cur_y + im.height + 2 > 2048:
            break
        packed.append((name, im, cur_x, cur_y, ox, oy))
        cur_x += im.width + 2
        row_h = max(row_h, im.height)

    final_h = min(2048, cur_y + row_h + 2)
    atlas_img = Image.new("RGBA", (max_w, max(4, final_h)), (0, 0, 0, 0))
    xml_lines = ['<?xml version="1.0" encoding="utf-8"?>', f'<TextureAtlas imagePath="{os.path.basename(out_base)}.png">']
    for name, im, px, py, ox, oy in packed:
        atlas_img.paste(im, (px, py))
        xml_lines.append(f'  <SubTexture name="{name}" x="{px}" y="{py}" width="{im.width}" height="{im.height}" frameX="{ox}" frameY="{oy}" frameWidth="{im.width}" frameHeight="{im.height}"/>')
    xml_lines.append('</TextureAtlas>')

    atlas_img.save(out_base + ".png", "PNG")
    with open(out_base + ".xml", "w", encoding="utf-8") as f:
        f.write("\n".join(xml_lines))
    return True

def main():
    count = 0
    for root, _, files in os.walk("vita_assets"):
        if "Animation.json" in files and "spritemap1.png" in files:
            # Genera out_base.png e out_base.xml allo stesso percorso della cartella
            out_base = root
            try:
                if compile_folder(root, out_base):
                    count += 1
                    print(f"[OK] Compilato Sparrow v2: {out_base}.png/.xml")
            except Exception as e:
                print(f"[WARN] Saltato {root}: {e}")
    print(f"Totale AnimateAtlas convertiti in Sparrow v2: {count}")

if __name__ == "__main__":
    main()
