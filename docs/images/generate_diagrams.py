#!/usr/bin/env python3
"""Render the diagrams used by docs/system-architecture.md as PNG files.

Graphviz/Mermaid are not required: this script draws the figures with Pillow
so the documentation can be regenerated on any machine that has Pillow.

Usage:
    python3 docs/images/generate_diagrams.py
"""

from __future__ import annotations

from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

# ---------------------------------------------------------------------------
# Style
# ---------------------------------------------------------------------------

S = 2  # supersampling factor; the final PNG is downscaled for smooth edges

FONT_DIR = Path("/usr/share/fonts/truetype/dejavu")
FONT_REG = FONT_DIR / "DejaVuSans.ttf"
FONT_BOLD = FONT_DIR / "DejaVuSans-Bold.ttf"
FONT_MONO = FONT_DIR / "DejaVuSansMono.ttf"
FONT_MONO_BOLD = FONT_DIR / "DejaVuSansMono-Bold.ttf"

BG = "#FFFFFF"
INK = "#1F2933"
MUTED = "#52606D"
FAINT = "#7B8794"
ARROW = "#3E4C59"
LINE = "#B8C4CE"

BLUE_F, BLUE_B = "#DCEAF7", "#2F6FB0"
GREEN_F, GREEN_B = "#DFF3E7", "#2E8B57"
ORANGE_F, ORANGE_B = "#FCEBDA", "#C26A1B"
PURPLE_F, PURPLE_B = "#EAE6FA", "#6C5CE7"
RED_F, RED_B = "#FBE3E1", "#C0392B"
GRAY_F, GRAY_B = "#EEF2F6", "#7B8794"
TEAL_F, TEAL_B = "#DDF3F3", "#157A7A"
YELLOW_F, YELLOW_B = "#FFF4CC", "#A67C00"
WHITE = "#FFFFFF"

OUT = Path(__file__).resolve().parent

_font_cache: dict[tuple[int, bool, bool], ImageFont.FreeTypeFont] = {}


def font(size: int, bold: bool = False, mono: bool = False):
    key = (size, bold, mono)
    if key not in _font_cache:
        if mono:
            path = FONT_MONO_BOLD if bold else FONT_MONO
        else:
            path = FONT_BOLD if bold else FONT_REG
        _font_cache[key] = ImageFont.truetype(str(path), size * S)
    return _font_cache[key]


class D:
    """Small logical-coordinate drawing helper."""

    def __init__(self, width: int, height: int):
        self.w = width
        self.h = height
        self.img = Image.new("RGB", (width * S, height * S), BG)
        self.draw = ImageDraw.Draw(self.img)

    # -- primitives ---------------------------------------------------------
    def rect(self, x, y, w, h, fill, outline, radius=12, width=2):
        self.draw.rounded_rectangle(
            [x * S, y * S, (x + w) * S, (y + h) * S],
            radius=radius * S, fill=fill, outline=outline, width=width * S,
        )

    def raw_rect(self, x, y, w, h, fill, outline=None, width=1):
        self.draw.rectangle(
            [x * S, y * S, (x + w) * S, (y + h) * S],
            fill=fill, outline=outline, width=width * S,
        )

    def text_block(self, cx, cy, text, size=16, bold=False, mono=False,
                   fill=INK, max_width=None, spacing=4, align="center"):
        f = font(size, bold, mono)
        if max_width is not None:
            text = self._wrap(text, f, max_width)
        bbox = self.draw.multiline_textbbox(
            (0, 0), text, font=f, spacing=spacing * S, align=align
        )
        tw = bbox[2] - bbox[0]
        th = bbox[3] - bbox[1]
        x = cx * S - tw / 2 - bbox[0]
        y = cy * S - th / 2 - bbox[1]
        self.draw.multiline_text(
            (x, y), text, font=f, fill=fill,
            spacing=spacing * S, align=align,
        )

    def text_left(self, x, cy, text, size=16, bold=False, mono=False,
                  fill=INK, max_width=None, spacing=4):
        f = font(size, bold, mono)
        if max_width is not None:
            text = self._wrap(text, f, max_width)
        bbox = self.draw.multiline_textbbox(
            (0, 0), text, font=f, spacing=spacing * S, align="left"
        )
        th = bbox[3] - bbox[1]
        self.draw.multiline_text(
            (x * S, cy * S - th / 2 - bbox[1]), text, font=f, fill=fill,
            spacing=spacing * S, align="left",
        )

    def _wrap(self, text, f, max_width):
        limit = max_width * S
        out = []
        for para in text.split("\n"):
            words = para.split(" ")
            line = ""
            for word in words:
                trial = word if not line else line + " " + word
                if f.getlength(trial) <= limit or not line:
                    line = trial
                else:
                    out.append(line)
                    line = word
            out.append(line)
        return "\n".join(out)

    def box(self, x, y, w, h, title, body=None, fill=GRAY_F, border=GRAY_B,
            title_size=17, body_size=13, mono=False, pad=12,
            title_color=INK, body_color=MUTED):
        self.rect(x, y, w, h, fill, border)
        if body:
            title_cy = y + pad + title_size * 0.9
            self.text_block(x + w / 2, title_cy, title, size=title_size,
                            bold=True, fill=title_color, max_width=w - 2 * pad)
            body_top = y + pad + title_size * 1.7
            self.text_block(x + w / 2, (body_top + y + h - pad) / 2, body,
                            size=body_size, mono=mono, fill=body_color,
                            max_width=w - 2 * pad)
        else:
            self.text_block(x + w / 2, y + h / 2, title, size=title_size,
                            bold=True, mono=mono, fill=title_color,
                            max_width=w - 2 * pad)

    # -- arrows -------------------------------------------------------------
    def _line(self, p1, p2, color, width, dashed):
        stroke = max(1, int(round(width * S)))
        if not dashed:
            self.draw.line([p1, p2], fill=color, width=stroke)
            return
        x1, y1 = p1
        x2, y2 = p2
        length = ((x2 - x1) ** 2 + (y2 - y1) ** 2) ** 0.5
        if length == 0:
            return
        dash, gap = 9 * S, 7 * S
        t = 0.0
        while t < length:
            t2 = min(t + dash, length)
            a = (x1 + (x2 - x1) * t / length, y1 + (y2 - y1) * t / length)
            b = (x1 + (x2 - x1) * t2 / length, y1 + (y2 - y1) * t2 / length)
            self.draw.line([a, b], fill=color, width=stroke)
            t += dash + gap

    def _head(self, tip, frm, color):
        dx, dy = tip[0] - frm[0], tip[1] - frm[1]
        length = (dx * dx + dy * dy) ** 0.5
        if length == 0:
            return
        ux, uy = dx / length, dy / length
        size = 11 * S
        half = 5.5 * S
        base = (tip[0] - ux * size, tip[1] - uy * size)
        left = (base[0] - uy * half, base[1] + ux * half)
        right = (base[0] + uy * half, base[1] - ux * half)
        self.draw.polygon([tip, left, right], fill=color)

    def arrow(self, points, color=ARROW, width=2, dashed=False, label=None,
              label_off=(0, 0), both=False, label_size=12,
              label_fill=WHITE, label_border=LINE):
        pts = [(x * S, y * S) for x, y in points]
        for p1, p2 in zip(pts, pts[1:]):
            self._line(p1, p2, color, width, dashed)
        self._head(pts[-1], pts[-2], color)
        if both:
            self._head(pts[0], pts[1], color)
        if label:
            # Anchor the label at the midpoint of the longest segment.
            seg = max(zip(pts, pts[1:]),
                      key=lambda s: (s[0][0] - s[1][0]) ** 2
                      + (s[0][1] - s[1][1]) ** 2)
            lx = (seg[0][0] + seg[1][0]) / 2 + label_off[0] * S
            ly = (seg[0][1] + seg[1][1]) / 2 + label_off[1] * S
            f = font(label_size)
            bbox = self.draw.multiline_textbbox((0, 0), label, font=f)
            tw, th = bbox[2] - bbox[0], bbox[3] - bbox[1]
            pad = 4 * S
            self.draw.rounded_rectangle(
                [lx - tw / 2 - pad, ly - th / 2 - pad,
                 lx + tw / 2 + pad, ly + th / 2 + pad],
                radius=4 * S, fill=label_fill, outline=label_border,
                width=S,
            )
            self.draw.multiline_text(
                (lx - tw / 2 - bbox[0], ly - th / 2 - bbox[1]),
                label, font=f, fill=MUTED,
            )

    def diamond(self, cx, cy, w, h, text, fill=YELLOW_F, border=YELLOW_B,
                size=14):
        pts = [(cx * S, (cy - h / 2) * S), ((cx + w / 2) * S, cy * S),
               (cx * S, (cy + h / 2) * S), ((cx - w / 2) * S, cy * S)]
        self.draw.polygon(pts, fill=fill, outline=border, width=2 * S)
        self.text_block(cx, cy, text, size=size, bold=True,
                        max_width=w - 30)

    def header(self, title, subtitle=None):
        self.text_left(60, 46, title, size=25, bold=True, fill=INK)
        if subtitle:
            self.text_left(60, 82, subtitle, size=14, fill=MUTED)

    def save(self, name):
        path = OUT / name
        self.img.resize((self.w, self.h), Image.LANCZOS).save(path)
        print(f"wrote {path.relative_to(OUT.parent.parent)}")


# ---------------------------------------------------------------------------
# Figures
# ---------------------------------------------------------------------------

def system_context():
    d = D(1600, 760)
    d.header("GCM4DexRobot system context",
             "Resident EtherCAT master with System V shared-memory IPC")

    d.box(70, 190, 360, 190, "Client applications",
          "DexHand021Pro SDK\nC / C++ / Python", fill=BLUE_F, border=BLUE_B,
          title_size=20)
    d.text_block(250, 440, "No control socket.\nDiscovery by System V keys "
                 "and the group registry.", size=13, fill=MUTED)

    d.rect(520, 150, 560, 270, "#FBFCFD", LINE, radius=18, width=2)
    d.text_block(800, 178, "System V shared memory", size=16, bold=True,
                 fill=INK)
    d.box(555, 205, 490, 78, "Group registry",
          "0x580A4C67 · name → key → state", fill=GREEN_F, border=GREEN_B,
          title_size=16, body_size=13)
    d.box(555, 305, 490, 88, "One data segment per product-wise device group",
          "primary group 0x6E406BC0 · other groups FNV-1a(name)",
          fill=GREEN_F, border=GREEN_B, title_size=15, body_size=12)

    d.box(1170, 190, 360, 190, "GCM4DexRobot server",
          "root / CAP_NET_RAW\nresident supervisor + PDO/SDO threads",
          fill=PURPLE_F, border=PURPLE_B, title_size=20)

    d.box(1170, 560, 360, 140, "EtherCAT slave chain",
          "DexHand021Pro control boards\n+ SEENPIN actuators",
          fill=ORANGE_F, border=ORANGE_B, title_size=19)

    d.arrow([(430, 285), (520, 285)], both=True,
            label="attach / rings", label_off=(0, -18))
    d.arrow([(1080, 285), (1170, 285)], both=True,
            label="PDO / SDO", label_off=(0, -18))
    d.arrow([(1350, 380), (1350, 560)], label="raw EtherCAT frames",
            label_off=(0, 0))
    d.text_block(1350, 515, "one network interface", size=12, fill=FAINT)
    d.save("system-context.png")


def module_map():
    d = D(1500, 900)
    d.header("Module dependency view")

    d.box(550, 130, 400, 80, "GCMServerMain",
          "CLI · capability check · lifecycle", fill=BLUE_F, border=BLUE_B,
          title_size=19)
    d.box(520, 270, 460, 80, "IConnAdapter / ConnInterfaceContainer",
          "adapter lifecycle · interface probe · factory", fill=BLUE_F,
          border=BLUE_B, title_size=17)
    d.box(520, 410, 460, 110, "ECAdapter  (gecm/)",
          "supervisor · PDO thread · per-group SDO threads",
          fill=PURPLE_F, border=PURPLE_B, title_size=20)

    d.box(200, 610, 360, 90, "GCMServerRWMem",
          "+ GrcmIpcConfig", fill=GREEN_F, border=GREEN_B, title_size=18)
    d.box(940, 610, 360, 90, "GrcmRegistry",
          "group name → key discovery", fill=GREEN_F, border=GREEN_B,
          title_size=18)
    d.box(200, 770, 360, 80, "gcm_ipc.proto · public C ABI",
          "wire layout / client library", fill=GRAY_F, border=GRAY_B,
          title_size=15)

    d.rect(940, 745, 360, 120, GRAY_F, GRAY_B, radius=12)
    d.text_block(1120, 775, "Utilities (utils/)", size=16, bold=True)
    d.text_block(1120, 815,
                 "DeviceManifest · IniConfig\nEsiCatalog (reserved) · "
                 "Logger · DateTimeUtils",
                 size=12, fill=MUTED)

    d.arrow([(750, 210), (750, 270)])
    d.arrow([(750, 350), (750, 410)])
    d.arrow([(620, 520), (470, 610)], label="segment I/O",
            label_off=(-45, -5))
    d.arrow([(880, 520), (1030, 610)], label="registry updates",
            label_off=(55, -5))
    d.arrow([(380, 700), (380, 770)])
    d.save("module-map.png")


def thread_model():
    d = D(1500, 850)
    d.header("Process and thread model")

    d.box(560, 130, 380, 80, "main thread",
          "start / listen / signal wait", fill=BLUE_F, border=BLUE_B,
          title_size=19)
    d.box(540, 270, 420, 105, "supervisor thread",
          "sole owner of bus reconfiguration:\nscan · validate · map · OP · "
          "live update", fill=PURPLE_F, border=PURPLE_B, title_size=19)
    d.box(240, 470, 360, 100, "PDO thread",
          "owns the cyclic bus", fill=ORANGE_F, border=ORANGE_B,
          title_size=19)
    d.box(900, 470, 380, 100, "SDO thread (one per group)",
          "waits on that group's SDO ring", fill=ORANGE_F, border=ORANGE_B,
          title_size=17)
    d.box(480, 660, 540, 90, "per-group shared-memory segments",
          "PDO input / output · SDO request / response",
          fill=GREEN_F, border=GREEN_B, title_size=17)

    d.rect(70, 610, 330, 190, "#FBFCFD", LINE, radius=14)
    d.text_block(235, 635, "Invariants", size=15, bold=True)
    d.text_left(90, 675, "• supervisor reconfigures the bus", size=12,
                fill=MUTED, max_width=290)
    d.text_left(90, 715, "• PDO is the only cyclic bus user", size=12,
                fill=MUTED, max_width=290)
    d.text_left(90, 755, "• SDO never touches the port in cyclic mode",
                size=12, fill=MUTED, max_width=290)

    d.arrow([(750, 210), (750, 270)], label="start()")
    d.arrow([(610, 375), (420, 470)], label="start / stop", label_off=(-15, 0))
    d.arrow([(890, 375), (1080, 470)], label="create / destroy",
            label_off=(35, 0))
    d.arrow([(420, 570), (590, 660)], label="publish / consume",
            label_off=(-25, 0))
    d.arrow([(1080, 570), (910, 660)], label="publish / consume",
            label_off=(30, 0))
    d.save("thread-model.png")


def startup_sequence():
    d = D(1500, 1110)
    d.header("Startup and shutdown sequence")

    steps = [
        ("Parse CLI", "-i / --interface · -t / --test · --ipc-config", BLUE_F, BLUE_B),
        ("Check capabilities", "root or CAP_NET_RAW / CAP_NET_ADMIN", BLUE_F, BLUE_B),
        ("Probe interface", "local checks only; no EtherCAT frames", BLUE_F, BLUE_B),
        ("Main config is REQUIRED", "gcm4dr.ini or --ipc-config", RED_F, RED_B),
        ("Load policy and inventory",
         "parse [global] / [ipc] / [sdo]; load devices.ini", PURPLE_F, PURPLE_B),
        ("Validate configuration",
         "strict_slave_mode=1 by default; manifest required",
         PURPLE_F, PURPLE_B),
        ("Open the bus", "ecx_init(); create the registry segment", ORANGE_F, ORANGE_B),
        ("Start the supervisor", "start() returns immediately", ORANGE_F, ORANGE_B),
        ("Run", "listen(true); wait for SIGINT / SIGTERM", GREEN_F, GREEN_B),
        ("Shut down", "close(): stop supervisor; remove registry and segments",
         GREEN_F, GREEN_B),
    ]

    x, w, h = 430, 560, 72
    y = 130
    step = 94
    centers = []
    for i, (title, body, fill, border) in enumerate(steps):
        cy = y + i * step
        d.box(x, cy, w, h, title, body, fill=fill, border=border,
              title_size=15, body_size=11)
        centers.append((x + w / 2, cy, cy + h))
        if i:
            d.arrow([(x + w / 2, centers[i - 1][2]), (x + w / 2, cy)])

    # Failure exits for the two required-configuration steps.
    d.box(1120, 130 + 3 * step, 320, 72, "Exit with reminder",
          "missing / unreadable file", fill=RED_F, border=RED_B,
          title_size=15, body_size=11)
    d.arrow([(990, 130 + 3 * step + 36), (1120, 130 + 3 * step + 36)],
            color=RED_B, label="missing", label_off=(0, -12))

    d.box(1120, 130 + 5 * step, 320, 72, "Exit",
          "invalid manifest or no enabled group", fill=RED_F, border=RED_B,
          title_size=15, body_size=11)
    d.arrow([(990, 130 + 5 * step + 36), (1120, 130 + 5 * step + 36)],
            color=RED_B, label="strict mode", label_off=(0, -12))

    d.text_block(760, 1075,
                 "After start(), only the supervisor touches the bus "
                 "configuration.", size=12, fill=MUTED)
    d.save("startup-shutdown.png")


def supervisor_state_machine():
    d = D(1500, 950)
    d.header("Slave supervisor state machine")

    d.box(600, 130, 280, 80, "SCANNING", "detect slave count / config init",
          fill=BLUE_F, border=BLUE_B, title_size=19)
    d.box(600, 290, 280, 80, "VALIDATION",
          "identity + group completeness", fill=PURPLE_F, border=PURPLE_B,
          title_size=18)
    d.box(580, 450, 320, 100, "INITIALIZING",
          "map process image → build groups\nSAFE-OP → OP",
          fill=ORANGE_F, border=ORANGE_B, title_size=18)
    d.box(600, 640, 280, 80, "ACTIVE", "PDO running; health monitored",
          fill=GREEN_F, border=GREEN_B, title_size=19)
    d.box(580, 800, 320, 90, "LIVE UPDATE",
          "pause PDO · re-init/map/validate\nreuse / add / remove groups",
          fill=TEAL_F, border=TEAL_B, title_size=18)

    cx = 740
    d.arrow([(cx, 210), (cx, 290)], label="ecx_config_init")
    d.arrow([(cx, 370), (cx, 450)], label="ready / partial")
    d.arrow([(cx, 550), (cx, 640)], label="map → IPC · SAFE-OP → OP")
    d.arrow([(cx, 720), (cx, 800)], label="topology change")
    d.arrow([(580, 845), (420, 845), (420, 680), (600, 680)],
            label="reuse / add / remove", label_off=(0, 18))

    # Recovery lanes back to SCANNING.
    d.arrow([(880, 330), (1040, 330), (1040, 170), (880, 170)],
            color=RED_B, dashed=True, label="no ready group",
            label_off=(0, -14))
    d.arrow([(900, 500), (1100, 500), (1100, 170), (880, 170)],
            color=RED_B, dashed=True, label="failure / rollback",
            label_off=(10, -14))
    d.arrow([(880, 680), (1160, 680), (1160, 170), (880, 170)],
            color=RED_B, dashed=True, label="WKC / state loss",
            label_off=(0, -14))
    d.arrow([(900, 845), (1220, 845), (1220, 170), (880, 170)],
            color=RED_B, dashed=True, label="failure",
            label_off=(0, -14))

    d.text_block(1120, 920, "Dashed red: recover by rescanning.",
                 size=12, fill=MUTED)
    d.save("supervisor-state-machine.png")


def pdo_cycle():
    d = D(1500, 860)
    d.header("PDO cycle (pdoSyncProc, default 1 ms)")

    d.rect(380, 140, 660, 470, "#FBFCFD", LINE, radius=16)
    d.text_block(710, 165, "bus critical section (BusMutex)",
                 size=14, bold=True, fill=MUTED)

    steps = [
        ("Wait for the next deadline", "busy-wait + cpuRelax"),
        ("Lock BusMutex", "priority-inheritance mutex"),
        ("Apply PDO outputs", "for each active group: client → process image"),
        ("Exchange process data",
         "ecx_send_processdata() · ecx_receive_processdata() → WKC"),
        ("Service the mailbox", "cyclic CoE transport (bounded per cycle)"),
        ("DC phase trim", "distributed-clock correction"),
        ("Unlock BusMutex", ""),
    ]
    y = 195
    step = 58
    for i, (title, body) in enumerate(steps):
        h = 46 if not body else 48
        d.box(420, y + i * step, 580, h, title, body,
              fill=BLUE_F if i < 4 else GRAY_F,
              border=BLUE_B if i < 4 else GRAY_B,
              title_size=15, body_size=11, pad=7)
        if i:
            d.arrow([(710, y + (i - 1) * step + 48), (710, y + i * step)],
                    width=1.5)

    d.box(1100, 330, 340, 100, "Publish per group",
          "compact group image → input ring\n(seqlock)",
          fill=GREEN_F, border=GREEN_B, title_size=16)
    d.box(1100, 470, 340, 90, "Update health",
          "lastWkc · pdoHealthy", fill=GREEN_F, border=GREEN_B,
          title_size=16)

    d.arrow([(1000, 566), (1050, 566), (1050, 380), (1100, 380)],
            label="after unlock", label_off=(0, 18))
    d.arrow([(1270, 430), (1270, 470)], width=1.5)
    d.arrow([(710, 589), (710, 780), (300, 780), (300, 195), (420, 195)],
            dashed=True, label="next cycle", label_off=(0, 14))
    d.save("pdo-cycle.png")


def sdo_path():
    d = D(1600, 760)
    d.header("SDO path")

    boxes = [
        ("Client", "grcm_client_sdo_*"),
        ("Group SDO\nrequest ring", "mutex + ring"),
        ("Per-group\nSDO thread", "peek · validate membership"),
        ("ecx_SDOread /\necx_SDOwrite", "CoE over mailbox"),
        ("Group SDO\nresponse ring", "seqlock"),
        ("Client", "grcm_client_sdo_*"),
    ]
    x, y, w, h, gap = 55, 220, 210, 100, 45
    for i, (title, body) in enumerate(boxes):
        fill = GREEN_F if i in (1, 4) else (
            ORANGE_F if i in (2, 3) else BLUE_F)
        border = GREEN_B if i in (1, 4) else (
            ORANGE_B if i in (2, 3) else BLUE_B)
        d.box(x + i * (w + gap), y, w, h, title, body,
              fill=fill, border=border, title_size=15, body_size=11)
        if i:
            d.arrow([(x + (i - 1) * (w + gap) + w, y + h / 2),
                     (x + i * (w + gap), y + h / 2)])

    d.box(330, 470, 420, 100, "Cyclic mailbox (normal path)",
          "the PDO thread performs the mailbox steps,\n"
          "one datagram per cycle by default",
          fill=GREEN_F, border=GREEN_B, title_size=16)
    d.box(850, 470, 420, 100, "Blocking fallback",
          "legacy exchange under BusMutex;\nused only when cyclic mode is off",
          fill=ORANGE_F, border=ORANGE_B, title_size=16)
    d.arrow([(720, 320), (540, 470)], dashed=True)
    d.arrow([(880, 320), (1060, 470)], dashed=True)
    d.text_block(800, 680,
                 "Cyclic mode adds no unbounded bus hold; segmented transfers "
                 "are sliced across cycles.", size=13, fill=MUTED)
    d.save("sdo-path.png")


def segment_layout():
    d = D(1400, 950)
    d.header("Shared-memory segment layout",
             "one segment per active product-wise device group")

    rows = [
        ("offset 0", "grcm_shm_prefix", "32 bytes · magic, ABI, size, descriptor",
         BLUE_F, BLUE_B),
        ("offset 32", "SegmentDescriptor (protobuf)", "≤ 4096 bytes · group name, "
         "queue descriptors, per-slave layouts", PURPLE_F, PURPLE_B),
        ("", "SharedHeader", "depths · offsets · layout table · seqlocks · "
         "process-shared mutexes", GRAY_F, GRAY_B),
        ("", "PDO input ring", "server → clients · seqlock (SP/MR)",
         GREEN_F, GREEN_B),
        ("", "PDO output ring", "clients → server · mutex + ring (MP/SC)",
         ORANGE_F, ORANGE_B),
        ("", "SDO request ring", "clients → server · mutex + ring (MP/SC)",
         ORANGE_F, ORANGE_B),
        ("", "SDO response ring", "server → clients · seqlock (SP/MR)",
         GREEN_F, GREEN_B),
    ]
    x, w, h = 210, 1120, 82
    y = 150
    step = 102
    for i, (off, title, body, fill, border) in enumerate(rows):
        d.box(x, y + i * step, w, h, title, body, fill=fill, border=border,
              title_size=17, body_size=12, pad=10)
        if off:
            d.text_left(60, y + i * step + h / 2, off, size=13, mono=True,
                        fill=MUTED)
        if i:
            d.arrow([(x + 40, y + (i - 1) * step + h),
                     (x + 40, y + i * step)], width=1)
    d.text_block(770, 890,
                 "Depths are runtime-configured in [ipc] within compile-time "
                 "caps; strides are compile-time maxima (Option A).",
                 size=13, fill=MUTED)
    d.save("segment-layout.png")


def registry_layout():
    d = D(1400, 800)
    d.header("Group registry layout")

    d.rect(70, 130, 1260, 250, "#FBFCFD", LINE, radius=16)
    d.text_block(700, 162, "grcm_registry_header", size=18, bold=True)
    header_fields = ["magic", "version", "capacity = 16", "count",
                     "segment_size", "owner_pid", "write_seq"]
    for i, field in enumerate(header_fields):
        col, row = i % 4, i // 4
        d.box(100 + col * 300, 195 + row * 78, 260, 58, field, None,
              fill=BLUE_F, border=BLUE_B, title_size=14)

    d.rect(70, 430, 1260, 260, "#FBFCFD", LINE, radius=16)
    d.text_block(700, 462, "grcm_group_info[16]", size=18, bold=True)
    group_fields = ["name[64]", "key", "state (FREE / ACTIVE)",
                    "segment_size", "layout_version", "generation",
                    "reserved"]
    for i, field in enumerate(group_fields):
        col, row = i % 4, i // 4
        d.box(100 + col * 300, 495 + row * 78, 260, 58, field, None,
              fill=GREEN_F, border=GREEN_B, title_size=13)

    d.text_block(700, 750,
                 "Server updates are protected by a seqlock: write_seq is odd "
                 "during an update, so clients snapshot and retry.",
                 size=13, fill=MUTED)
    d.save("registry-layout.png")


def client_discovery():
    d = D(1500, 760)
    d.header("Client discovery flow")

    steps = [
        ("Client", "open the public C ABI"),
        ("grcm_client_list_groups()", "snapshot the registry"),
        ("grcm_client_open_group(name)",
         "registry name → System V key → shmat"),
        ("grcm_client_get_descriptor()", "parse the protobuf descriptor"),
        ("PDO / SDO calls", "operate on that group's segment"),
    ]
    x, w, h = 480, 540, 72
    y = 130
    step = 110
    for i, (title, body) in enumerate(steps):
        d.box(x, y + i * step, w, h, title, body,
              fill=(BLUE_F if i == 0 else
                    GREEN_F if i == 4 else PURPLE_F),
              border=(BLUE_B if i == 0 else
                      GREEN_B if i == 4 else PURPLE_B),
              title_size=17, body_size=12,
              mono=(i in (1, 2, 3)))
        if i:
            d.arrow([(x + w / 2, y + (i - 1) * step + h),
                     (x + w / 2, y + i * step)])

    d.rect(70, 300, 330, 180, "#FBFCFD", LINE, radius=14)
    d.text_block(235, 330, "Legacy single-group path", size=14, bold=True)
    d.text_block(235, 385, "grcm_client_open()", size=14, mono=True)
    d.text_block(235, 425, "attaches directly to the\nprimary key 0x6E406BC0",
                 size=12, fill=MUTED)
    d.arrow([(400, 390), (445, 390), (445, 606), (480, 606)], dashed=True,
            label="alternative", label_off=(-42, 0))
    d.save("client-discovery.png")


def configuration_flow():
    d = D(1600, 900)
    d.header("Configuration flow")

    d.box(70, 130, 380, 90, "gcm4dr.ini",
          "mandatory (or --ipc-config)", fill=RED_F, border=RED_B,
          title_size=19)
    global_rows = [
        ("[global] strict_slave_mode", "identity policy", BLUE_F, BLUE_B),
        ("[global] device_config", "path to devices.ini", BLUE_F, BLUE_B),
        ("[ipc] depths / limits",
         "GCMServerRWMemConfig per group", GREEN_F, GREEN_B),
        ("[sdo] pacing / timeouts", "ECAdapter::Config", ORANGE_F, ORANGE_B),
        ("[esi] reserved", "ignored by the current server", GRAY_F, GRAY_B),
    ]
    for i, (src, dst, fill, border) in enumerate(global_rows):
        cy = 125 + i * 88
        d.box(520, cy, 430, 62, src, None, fill=fill, border=border,
              title_size=13, mono=True, pad=8)
        d.box(1060, cy, 450, 62, dst, None, fill=WHITE, border=border,
              title_size=13)
        d.arrow([(950, cy + 31), (1060, cy + 31)])

    d.box(70, 600, 380, 90, "devices.ini",
          "product-wise inventory", fill=GREEN_F, border=GREEN_B,
          title_size=19)
    device_rows = [
        ("[device-<name>] enable / strict_complete", "group readiness"),
        ("slaveN = vendor|product|revision|count", "identity + completeness"),
    ]
    for i, (src, dst) in enumerate(device_rows):
        cy = 600 + i * 100
        d.box(520, cy, 430, 70, src, None, fill=GREEN_F, border=GREEN_B,
              title_size=12, mono=True, pad=8)
        d.box(1060, cy, 450, 70, dst, None, fill=WHITE, border=GREEN_B,
              title_size=13)
        d.arrow([(950, cy + 35), (1060, cy + 35)])

    # A common distribution bus for each source file.
    d.arrow([(450, 175), (475, 175)], width=1.5)
    for i in range(len(global_rows)):
        cy = 125 + i * 88 + 31
        d.arrow([(475, cy), (520, cy)], width=1.5)
    d.arrow([(475, 156), (475, 508)], width=1.5)

    d.arrow([(450, 645), (475, 645)], width=1.5)
    for i in range(len(device_rows)):
        cy = 600 + i * 100 + 35
        d.arrow([(475, cy), (520, cy)], width=1.5)
    d.arrow([(475, 635), (475, 735)], width=1.5)
    d.save("configuration-flow.png")


def _two_row_flow(d, row1, row2, y1=170, y2=390, box_h=100):
    """Draw a wrapped left-to-right flow: row1 then row2."""
    def draw_row(boxes, y):
        n = len(boxes)
        gap = 46
        w = (1490 - gap * (n - 1)) / n
        x0 = 55
        centers = []
        for i, (title, body, fill, border) in enumerate(boxes):
            x = x0 + i * (w + gap)
            d.box(x, y, w, box_h, title, body, fill=fill, border=border,
                  title_size=15, body_size=11)
            centers.append((x, y, w))
            if i:
                px = x0 + (i - 1) * (w + gap) + w
                d.arrow([(px, y + box_h / 2), (x, y + box_h / 2)])
        return centers

    c1 = draw_row(row1, y1)
    c2 = draw_row(row2, y2)
    last_x = c1[-1][0] + c1[-1][2] / 2
    first_x = c2[0][0] + c2[0][2] / 2
    mid_y = (y1 + box_h + y2) / 2
    d.arrow([(last_x, y1 + box_h), (last_x, mid_y), (first_x, mid_y),
             (first_x, y2)], dashed=True)


def pdo_input():
    d = D(1600, 680)
    d.header("PDO input: EC slave → client")
    row1 = [
        ("EtherCAT frame", "from the slave chain", ORANGE_F, ORANGE_B),
        ("ESC copies inputs", "into the process image", ORANGE_F, ORANGE_B),
        ("SOEM receive", "ecx_receive_processdata()", PURPLE_F, PURPLE_B),
        ("Process image", "all mapped slaves", PURPLE_F, PURPLE_B),
    ]
    row2 = [
        ("PDO thread copies group slices", "compact group image",
         ORANGE_F, ORANGE_B),
        ("publishPdo", "GCMServerRWMem", GREEN_F, GREEN_B),
        ("Input ring", "seqlock, SP/MR", GREEN_F, GREEN_B),
        ("Client reads", "pdo_next / pdo_latest", BLUE_F, BLUE_B),
    ]
    _two_row_flow(d, row1, row2, y1=160, y2=400)
    d.text_block(800, 590,
                 "Each group segment contains only that product's EC slaves, "
                 "with group-local offsets.", size=13, fill=MUTED)
    d.save("pdo-input.png")


def pdo_output():
    d = D(1600, 680)
    d.header("PDO output: client → EC slaves")
    row1 = [
        ("Client fills outputs", "at descriptor offsets", BLUE_F, BLUE_B),
        ("grcm_client_pdo_write", "slave_mask + frame", BLUE_F, BLUE_B),
        ("Output ring", "mutex + ring, MP/SC", GREEN_F, GREEN_B),
        ("PDO thread", "applyPdoOutputs(group)", ORANGE_F, ORANGE_B),
    ]
    row2 = [
        ("Process image", "per group", PURPLE_F, PURPLE_B),
        ("ecx_send_processdata()", "next cycle", PURPLE_F, PURPLE_B),
        ("EtherCAT slaves", "outputs applied", ORANGE_F, ORANGE_B),
    ]
    _two_row_flow(d, row1, row2, y1=160, y2=400)
    d.text_block(800, 590,
                 "Only the PDO thread writes the process image; client frames "
                 "are applied at its next cycle.", size=13, fill=MUTED)
    d.save("pdo-output.png")


def sdo_end_to_end():
    d = D(1600, 720)
    d.header("SDO end-to-end")
    steps = [
        ("Client", "sdo_push / sdo_transfer", BLUE_F, BLUE_B),
        ("SDO request ring", "mutex + ring", GREEN_F, GREEN_B),
        ("Per-group SDO thread", "one in-flight transfer", ORANGE_F, ORANGE_B),
        ("ecx_SDOread / ecx_SDOwrite", "CoE mailbox", PURPLE_F, PURPLE_B),
        ("SDO response ring", "seqlock", GREEN_F, GREEN_B),
        ("Client", "sdo_next / sdo_transfer", BLUE_F, BLUE_B),
    ]
    x, y, w, h, gap = 55, 200, 210, 100, 45
    for i, (title, body, fill, border) in enumerate(steps):
        d.box(x + i * (w + gap), y, w, h, title, body,
              fill=fill, border=border, title_size=15, body_size=11)
        if i:
            d.arrow([(x + (i - 1) * (w + gap) + w, y + h / 2),
                     (x + i * (w + gap), y + h / 2)])

    d.box(250, 420, 500, 95, "Cyclic mailbox (normal path)",
          "the PDO thread moves the mailbox;\nno unbounded bus hold",
          fill=GREEN_F, border=GREEN_B, title_size=16)
    d.box(850, 420, 500, 95, "Blocking fallback",
          "legacy exchange under BusMutex;\nonly when cyclic mode is off",
          fill=ORANGE_F, border=ORANGE_B, title_size=16)
    d.arrow([(890, 300), (500, 420)], dashed=True)
    d.arrow([(960, 300), (1100, 420)], dashed=True)
    d.text_block(800, 590,
                 "Use a timeout of at least 50 ms (100 ms recommended); "
                 "segmented objects up to 256 bytes are supported.",
                 size=13, fill=MUTED)
    d.save("sdo-end-to-end.png")


def connect_disconnect():
    d = D(1600, 860)
    d.header("Device connect / disconnect")

    d.rect(50, 125, 1500, 285, "#F5FBF7", GREEN_B, radius=16, width=2)
    d.text_left(75, 155, "Connect / topology increase", size=18, bold=True,
                fill=GREEN_B)
    connect = [
        ("Topology change", "BRD slave-count check", GREEN_F, GREEN_B),
        ("liveUpdateGroups", "pause PDO · re-init/map · validate",
         ORANGE_F, ORANGE_B),
        ("Rebuild groups", "reuse unchanged segments;\ncreate new group segments",
         PURPLE_F, PURPLE_B),
        ("Resume", "SAFE-OP / OP · publish registry\n· resume PDO",
         GREEN_F, GREEN_B),
    ]

    d.rect(50, 445, 1500, 285, "#FDF6F5", RED_B, radius=16, width=2)
    d.text_left(75, 475, "Disconnect / link loss", size=18, bold=True,
                fill=RED_B)
    disconnect = [
        ("Health failure", "WKC / state unhealthy (3 checks)\nor topology decrease",
         RED_F, RED_B),
        ("Tear down", "stop PDO/SDO · remove registry\nentries · close segments",
         ORANGE_F, ORANGE_B),
        ("Close and rescan", "ecx_close(); return to SCANNING",
         PURPLE_F, PURPLE_B),
        ("Reconnect", "recreates the group and segment",
         GREEN_F, GREEN_B),
    ]

    for lane, (items, y) in enumerate([(connect, 200), (disconnect, 520)]):
        w, gap, h = 330, 40, 155
        x0 = 75
        for i, (title, body, fill, border) in enumerate(items):
            x = x0 + i * (w + gap)
            d.box(x, y, w, h, title, body, fill=fill, border=border,
                  title_size=16, body_size=12)
            if i:
                d.arrow([(x0 + (i - 1) * (w + gap) + w, y + h / 2),
                         (x, y + h / 2)])

    d.text_block(800, 800,
                 "A failed live update falls back to a full teardown and "
                 "rescan.", size=13, fill=MUTED)
    d.save("connect-disconnect.png")


def main():
    system_context()
    module_map()
    thread_model()
    startup_sequence()
    supervisor_state_machine()
    pdo_cycle()
    sdo_path()
    segment_layout()
    registry_layout()
    client_discovery()
    configuration_flow()
    pdo_input()
    pdo_output()
    sdo_end_to_end()
    connect_disconnect()


if __name__ == "__main__":
    main()
