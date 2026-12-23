with open("tools/convert_android_to_vita.py", "r") as f:
    code = f.read()

old_fn = '''def scale_xml(src_xml, dst_xml, scale):
    tree = ET.parse(src_xml)
    root = tree.getroot()
    if abs(scale - 1.0) > 1e-5:
        for st in root.findall("SubTexture"):
            for attr in ["x", "y", "width", "height", "frameX", "frameY", "frameWidth", "frameHeight"]:
                val = st.get(attr)
                if val is not None:
                    st.set(attr, str(int(round(float(val) * scale))))
    tree.write(dst_xml, encoding="utf-8", xml_declaration=True)'''

new_fn = '''import re
def scale_xml(src_xml, dst_xml, scale):
    with open(src_xml, "r", encoding="utf-8-sig", errors="replace") as f:
        txt = f.read()
    if abs(scale - 1.0) > 1e-5:
        def repl(m):
            attr, val = m.group(1), float(m.group(2))
            return f'{attr}="{int(round(val * scale))}"'
        txt = re.sub(r'\\b(x|y|width|height|frameX|frameY|frameWidth|frameHeight)="([-0-9.]+)"', repl, txt)
    with open(dst_xml, "w", encoding="utf-8") as f:
        f.write(txt)'''

assert old_fn in code
code = code.replace(old_fn, new_fn)
with open("tools/convert_android_to_vita.py", "w") as f:
    f.write(code)
