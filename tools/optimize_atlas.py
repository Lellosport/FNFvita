import os
import xml.etree.ElementTree as ET
from PIL import Image

def optimize_all(images_dir="assets/images"):
    for fname in sorted(os.listdir(images_dir)):
        if not fname.endswith(".png"):
            continue
        base = os.path.splitext(fname)[0]
        png_path = os.path.join(images_dir, fname)
        xml_path = os.path.join(images_dir, f"{base}.xml")

        img = Image.open(png_path).convert("RGBA")
        w, h = img.size
        has_xml = os.path.exists(xml_path)
        max_dim = 2048 if has_xml else 1024

        if w > max_dim or h > max_dim:
            scale = max_dim / max(w, h)
            new_w = int(w * scale)
            new_h = int(h * scale)
            print(f"[RESIZE] {fname}: {w}x{h} -> {new_w}x{new_h} (scale {scale:.4f})")
            img = img.resize((new_w, new_h), Image.Resampling.LANCZOS)
            img.save(png_path, "PNG")

            if has_xml:
                tree = ET.parse(xml_path)
                root = tree.getroot()
                for st in root.findall("SubTexture"):
                    for attr in ["x", "y", "width", "height", "frameX", "frameY", "frameWidth", "frameHeight"]:
                        val = st.get(attr)
                        if val is not None:
                            st.set(attr, str(int(round(float(val) * scale))))
                tree.write(xml_path, encoding="utf-8", xml_declaration=True)
        else:
            img.save(png_path, "PNG")
            print(f"[OK RGBA] {fname}: {w}x{h}")

if __name__ == "__main__":
    optimize_all()
