#!/usr/bin/env bash
set -euo pipefail

# Encode known colour patterns through the host NVENC path and decode them with ffmpeg: the four
# quadrants must come back as Rec.709 limited-range video (the matrix and range the encoder was
# negotiated with). Two images are dumped: one matching the encoder size, one larger so the
# swscale rebuild branch inside nvenc_device_t::convert() is exercised too.
probe="$1"
work="$(mktemp -d)"
trap 'rm -rf "${work}"' EXIT

if ! NVENC_PROBE_COLOR_DUMP="${work}/direct.h264" \
     NVENC_PROBE_COLOR_RESIZE_DUMP="${work}/resized.h264" \
     NVENC_PROBE_HDR_DUMP="${work}/pq.hevc" \
     NVENC_PROBE_HLG_DUMP="${work}/hlg.hevc" \
     NVENC_PROBE_DYN_HDR_DUMP="${work}/dyn.hevc" \
     NVENC_PROBE_COLOR_601_DUMP="${work}/rec601.h264" \
     NVENC_PROBE_COLOR_444_DUMP="${work}/rec444.hevc" \
     NVENC_PROBE_DV_DUMP="${work}/dv.hevc" \
     "${probe}" >"${work}/probe.log" 2>&1; then
  if grep -q "libcuda.so is not available\|is not available, skipping" "${work}/probe.log"; then
    echo "skipped: no usable NVENC device"
    exit 0
  fi
  cat "${work}/probe.log"
  exit 1
fi

for name in direct resized rec601; do
  ffmpeg -v error -y -f h264 -i "${work}/${name}.h264" -pix_fmt yuv420p -f rawvideo "${work}/${name}.yuv"
done
for name in pq hlg dv; do
  ffmpeg -v error -y -f hevc -i "${work}/${name}.hevc" -pix_fmt yuv420p10le -f rawvideo "${work}/${name}.yuv"
done
ffmpeg -v error -y -f hevc -i "${work}/rec444.hevc" -pix_fmt yuv444p10le -f rawvideo "${work}/rec444.yuv"

failed=0
check_transfer() {
  local file="$1" transfer="$2"
  local got
  got="$(ffprobe -v error -select_streams v:0 -show_entries stream=color_primaries,color_transfer,color_space,color_range,pix_fmt -of default=noprint_wrappers=1 "${file}")"
  for want in "color_primaries=bt2020" "color_transfer=${transfer}" "color_space=bt2020nc" "color_range=tv" "pix_fmt=yuv420p10le"; do
    if ! grep -qx "${want}" <<<"${got}"; then
      echo "${file}: missing ${want}:"
      echo "${got}"
      failed=1
    fi
  done
}
check_transfer "${work}/pq.hevc" smpte2084
check_transfer "${work}/hlg.hevc" arib-std-b67
check_transfer "${work}/dv.hevc" smpte2084
[ "${failed}" -eq 0 ] || exit 1
echo "ok pq: bt2020nc / smpte2084 / tv / yuv420p10le"
echo "ok hlg: bt2020nc / arib-std-b67 / tv / yuv420p10le"
echo "ok dv: bt2020nc / smpte2084 / tv / yuv420p10le (RPU spliced, decoder ignores it)"

python3 - "${work}/direct.yuv" "${work}/resized.yuv" <<'PY'
import sys

width, height = 640, 480
luma_size = width * height
chroma_size = luma_size // 4


def load(path):
    with open(path, "rb") as handle:
        data = handle.read()
    if len(data) != luma_size + chroma_size * 2:
        sys.exit(f"{path}: unexpected decoded size {len(data)}")
    return data


def sample(data, x, y):
    luma = data[y * width + x]
    u = data[luma_size + (y // 2) * (width // 2) + x // 2]
    v = data[luma_size + chroma_size + (y // 2) * (width // 2) + x // 2]
    return luma, u, v


def expected(red, green, blue):
    r, g, b = red / 255.0, green / 255.0, blue / 255.0
    luma = 0.2126 * r + 0.7152 * g + 0.0722 * b
    cb = (b - luma) / (2.0 * (1.0 - 0.0722))
    cr = (r - luma) / (2.0 * (1.0 - 0.2126))
    return round(16 + 219 * luma), round(128 + 224 * cb), round(128 + 224 * cr)


cases = {
    "white": (255, 255, 255, 160, 120),
    "red": (255, 0, 0, 480, 120),
    "green": (0, 255, 0, 160, 360),
    "blue": (0, 0, 255, 480, 360),
}
tolerance = 6
failures = []
for label, path in (("direct", sys.argv[1]), ("resized", sys.argv[2])):
    data = load(path)
    for name, (red, green, blue, x, y) in cases.items():
        got = sample(data, x, y)
        want = expected(red, green, blue)
        if any(abs(a - b) > tolerance for a, b in zip(got, want)):
            failures.append(f"{label} {name}: got YUV {got}, expected {want} (+-{tolerance})")
        else:
            print(f"ok {label} {name}: YUV {got}")

if failures:
    print("\n".join(failures))
    sys.exit(1)
PY

python3 - "${work}/pq.yuv" <<'PY'
import struct
import sys

width, height = 640, 480
with open(sys.argv[1], "rb") as handle:
    data = handle.read()
expected = int(width * height * 1.5) * 2
if len(data) != expected:
    sys.exit(f"10-bit frame size {len(data)} != {expected}")
luma = struct.unpack_from(f"<{width * height}H", data, 0)
low, high = min(luma), max(luma)
if low < 64 or high > 940:
    sys.exit(f"limited-range luma outside [64, 940]: {low}..{high}")
print(f"ok pq: 10-bit limited-range luma {low}..{high}")
PY

python3 - "${work}/dyn.hevc" <<'PY'
import sys

with open(sys.argv[1], "rb") as handle:
    data = handle.read()

nals = []
offset = 0
while True:
    start = data.find(b"\x00\x00\x01", offset)
    if start < 0:
        break
    begin = start + 3
    nxt = data.find(b"\x00\x00\x01", begin)
    end = nxt if nxt > 0 else len(data)
    if nxt > 0 and data[nxt - 1] == 0:
        end -= 1
    nals.append(data[begin:end])
    offset = begin

payloads = []
for nal in nals:
    if ((nal[0] >> 1) & 0x3F) != 39 or len(nal) < 3:
        continue
    body, pos = nal[2:], 0
    while pos < len(body):
        ptype = 0
        while pos < len(body) and body[pos] == 0xFF:
            ptype += 255
            pos += 1
        if pos >= len(body):
            break
        ptype += body[pos]
        pos += 1
        psize = 0
        while pos < len(body) and body[pos] == 0xFF:
            psize += 255
            pos += 1
        if pos >= len(body):
            break
        psize += body[pos]
        pos += 1
        payloads.append((ptype, body[pos:pos + psize]))
        pos += psize

if not any(p[0] == 137 for p in payloads):
    sys.exit("no mastering-display SEI (payloadType 137)")
t35 = [p for p in payloads if p[0] == 4]
if not any(p[1].startswith(b"\xb5\x00\x3c") for p in t35):
    sys.exit(f"no HDR10+ T.35 SEI: {[p[1][:3].hex() for p in t35]}")
if not any(p[1].startswith(b"\x26\x00\x04") for p in t35):
    sys.exit(f"no HDR Vivid T.35 SEI: {[p[1][:3].hex() for p in t35]}")
print("ok dyn: mastering SEI + HDR10+ T.35 + HDR Vivid T.35")
PY

rec601_vui="$(ffprobe -v error -select_streams v:0 -show_entries stream=color_space,color_range -of default=noprint_wrappers=1 "${work}/rec601.h264")"
grep -qx "color_range=pc" <<<"${rec601_vui}" || { echo "rec601: unexpected VUI"; echo "${rec601_vui}"; exit 1; }
grep -qx "color_space=smpte170m" <<<"${rec601_vui}" || { echo "rec601: unexpected VUI"; echo "${rec601_vui}"; exit 1; }
python3 - "${work}/rec601.yuv" <<'PY'
import sys

width, height = 640, 480
with open(sys.argv[1], "rb") as handle:
    data = handle.read()

def sample(x, y):
    luma = data[y * width + x]
    chroma = width * height
    cb = data[chroma + (y // 2) * (width // 2) + x // 2]
    cr = data[chroma + chroma // 4 + (y // 2) * (width // 2) + x // 2]
    return luma, cb, cr

# BT.601 full range square corners: white, red, green, blue.
for name, (x, y), want in [
    ("white", (40, 40), (255, 128, 128)),
    ("red", (600, 40), (76, 85, 255)),
    ("green", (40, 440), (150, 43, 21)),
    ("blue", (600, 440), (29, 255, 107)),
]:
    got = sample(x, y)
    if any(abs(a - b) > 6 for a, b in zip(got, want)):
        sys.exit(f"rec601 full-range {name}: got {got}, want {want}")
    print(f"ok rec601 full {name}: YUV {got}")
PY

rec444_vui="$(ffprobe -v error -select_streams v:0 -show_entries stream=profile,pix_fmt,color_space,color_range -of default=noprint_wrappers=1 "${work}/rec444.hevc")"
for want in "profile=Rext" "pix_fmt=yuv444p10le" "color_space=bt709" "color_range=tv"; do
  grep -qx "${want}" <<<"${rec444_vui}" || { echo "rec444: missing ${want}"; echo "${rec444_vui}"; exit 1; }
done
python3 - "${work}/rec444.yuv" <<'PY'
import array
import sys

width, height = 640, 480
with open(sys.argv[1], "rb") as handle:
    samples = array.array("H")
    samples.frombytes(handle.read())

def sample(x, y):
    index = y * width + x
    return samples[index], samples[width * height + index], samples[2 * width * height + index]

# 10-bit BT.709 limited equivalents of the 8-bit quadrants.
for name, (x, y), want in [
    ("white", (40, 40), (940, 512, 512)),
    ("red", (600, 40), (252, 408, 960)),
    ("green", (40, 440), (692, 168, 104)),
    ("blue", (600, 440), (128, 960, 472)),
]:
    got = sample(x, y)
    if any(abs(a - b) > 6 for a, b in zip(got, want)):
        sys.exit(f"rec444 {name}: got {got}, want {want}")
    print(f"ok rec444 {name}: YUV {got}")
PY

# The RPU is an UNSPEC 62 NAL, so check the splice structurally: ffmpeg decodes the stream as
# plain HDR10 (it ignores the RPU) and a scan finds exactly one NAL 62 whose RPU starts with 0x19.
python3 - "${work}/dv.hevc" <<'PY'
import sys

data = open(sys.argv[1], "rb").read()
rpUs = 0
index = 0
while index < len(data) - 4:
    if data[index:index + 4] == b"\x00\x00\x00\x01":
        header = data[index + 4]
        if header >> 1 == 62:
            rpUs += 1
            if data[index + 5:index + 7] != b"\x01\x19":
                sys.exit(f"RPU NAL at {index} does not start with the DV prefix: {data[index + 5:index + 7].hex()}")
        index += 5
    else:
        index += 1
if rpUs != 1:
    sys.exit(f"expected one RPU NAL in the Dolby Vision stream, found {rpus}".replace("rpus", "RPUs"))
print("ok dv: one UNSPEC 62 NAL, RPU prefix 0x19")
PY
