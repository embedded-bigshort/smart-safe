# PlatformIO 빌드 전 스크립트 — 웹 관리 화면(web/index.html)을 gzip 으로 줄여 펌웨어에 넣을 헤더로 만든다.
# 만든 헤더(include/web_page.h)는 저장소에 올리지 않는다(.gitignore) — 원본은 web/index.html 하나다.
# 아이콘은 assets/smart-safe-icon.svg 가 원본이고, 화면의 <!--ICON_SVG--> 자리에 빌드 때 넣는다(화면 파일에 사본을 두지 않는다).
# 화면을 고치면 다음 빌드 때 저절로 다시 만든다. 내용이 같으면 파일을 다시 쓰지 않는다(쓸데없는 다시 컴파일을 막으려고).
import gzip
import hashlib
import os

Import("env")  # noqa: F821 (PlatformIO 가 넣어 주는 이름)

root = env.subst("$PROJECT_DIR")  # noqa: F821
src = os.path.join(root, "web", "index.html")
dst = os.path.join(root, "include", "web_page.h")

icon = os.path.join(root, "assets", "smart-safe-icon.svg")
ICON_MARK = b"<!--ICON_SVG-->"   # web/index.html 의 아이콘 자리 — 원본 아이콘(assets/)을 여기 그대로 넣는다(화면에 사본을 두지 않으려고)

with open(src, "rb") as f:
    raw = f.read()
if raw.count(ICON_MARK) != 1:
    raise SystemExit(f"[웹 화면] web/index.html 에 아이콘 자리 {ICON_MARK.decode()} 가 한 번 있어야 하는데 {raw.count(ICON_MARK)}번 — 빌드를 멈춥니다")
with open(icon, "rb") as f:
    svg = f.read().strip()
if not svg.startswith(b"<svg") or b"</script" in svg:
    raise SystemExit("[웹 화면] assets/smart-safe-icon.svg 가 <svg 로 시작하지 않거나 </script 가 들어 있어 화면에 넣을 수 없습니다")
raw = raw.replace(ICON_MARK, svg)
gz = gzip.compress(raw, compresslevel=9, mtime=0)  # mtime=0 — 같은 화면이면 같은 바이트

lines = [
    "// 자동 생성 — 손으로 고치지 말 것. 원본 web/index.html (+ 아이콘 assets/smart-safe-icon.svg) · 만드는 곳 scripts/web_embed.py",
    f"// 아이콘 넣은 화면 {len(raw)} B → gzip {len(gz)} B · sha256 {hashlib.sha256(raw).hexdigest()[:16]}",
    "#pragma once",
    "#include <Arduino.h>",
    f"const size_t WEB_PAGE_GZ_LEN = {len(gz)};",
    "const uint8_t WEB_PAGE_GZ[] PROGMEM = {",
]
for i in range(0, len(gz), 20):
    lines.append("    " + ",".join(f"0x{b:02x}" for b in gz[i:i + 20]) + ",")
lines.append("};")
text = "\n".join(lines) + "\n"

old = open(dst, encoding="utf-8").read() if os.path.exists(dst) else ""
if old != text:
    with open(dst, "w", encoding="utf-8") as f:
        f.write(text)
print(f"[웹 화면] web/index.html + 아이콘 {len(svg)} B = {len(raw)} B → gzip {len(gz)} B (include/web_page.h{'' if old != text else ' — 바뀐 것 없음'})")
