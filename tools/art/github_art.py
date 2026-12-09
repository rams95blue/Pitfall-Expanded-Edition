#!/usr/bin/env python3
"""Draws the GitHub artwork (.github/art/banner.jpg, .github/art/social-preview.jpg): a page of a field journal
in the launcher's theme colours (src/ui/theme.cpp), ink-sketched jungle, a step temple, hanging vines and an
expedition route. Everything is drawn here from a fixed seed, so a rerun gives the same pictures.

usage: github_art.py [out dir]      (needs Playwright with Chromium: the SVG is rendered by the browser)
"""
import math, os, random, sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PAGE, PAGE_D, INK, INK_S, RUST, EDGE = '#C9BA91', '#A49166', '#2B1F12', '#6E5E43', '#8E2F1C', '#5A4630'
FONT = 'file://' + os.path.join(ROOT, 'third_party', 'fonts', 'PatrickHand-Regular.ttf')
FONT_SC = 'file://' + os.path.join(ROOT, 'third_party', 'fonts', 'PatrickHandSC-Regular.ttf')


def f(x):
    return ('%.1f' % x).rstrip('0').rstrip('.')


class Pen:
    """Ink strokes with a little hand wobble."""
    def __init__(self, seed):
        self.r = random.Random(seed)
        self.out = []

    def j(self, a=1.0):
        return self.r.uniform(-a, a)

    def path(self, d, w=1.6, col=INK, op=1.0, fill='none', extra=''):
        self.out.append('<path d="%s" fill="%s" stroke="%s" stroke-width="%s" stroke-linecap="round" '
                        'stroke-linejoin="round" opacity="%s" %s/>' % (d, fill, col, f(w), f(op), extra))

    def line(self, x1, y1, x2, y2, w=1.4, col=INK, op=1.0, wob=0.8):
        mx, my = (x1 + x2) / 2 + self.j(wob), (y1 + y2) / 2 + self.j(wob)
        self.path('M%s %sQ%s %s %s %s' % (f(x1), f(y1), f(mx), f(my), f(x2), f(y2)), w, col, op)

    # -- pieces -----------------------------------------------------------------------------------------------
    def leaf(self, x, y, ang, ln, wd, col=INK, w=1.3, fill='none', op=1.0):
        c, s = math.cos(ang), math.sin(ang)
        tx, ty = x + c * ln, y + s * ln
        nx, ny = -s * wd, c * wd
        mx, my = x + c * ln * 0.5, y + s * ln * 0.5
        d = 'M%s %sQ%s %s %s %sQ%s %s %s %sZ' % (f(x), f(y), f(mx + nx), f(my + ny), f(tx), f(ty),
                                                  f(mx - nx), f(my - ny), f(x), f(y))
        self.path(d, w, col, op, fill)
        self.line(x, y, x + c * ln * 0.8, y + s * ln * 0.8, w * 0.6, col, op * 0.8, 0.3)

    def frond(self, x, y, ang, ln, bend, n=14, side=1.0, w=1.5, col=INK, op=1.0):
        # a palm frond: a curved rib with leaflets hanging off both sides
        pts = []
        for i in range(n + 1):
            t = i / n
            a = ang + bend * t * t
            if i == 0:
                px, py = x, y
            else:
                px, py = pts[-1][0] + math.cos(a) * ln / n, pts[-1][1] + math.sin(a) * ln / n
            pts.append((px, py, a))
        d = 'M%s %s' % (f(pts[0][0]), f(pts[0][1])) + ''.join('L%s %s' % (f(p[0]), f(p[1])) for p in pts[1:])
        self.path(d, w, col, op)
        for i, (px, py, a) in enumerate(pts[1:-1], 1):
            t = i / n
            ll = ln * 0.28 * (1 - t * 0.7) * self.r.uniform(0.85, 1.1)
            for sd in (-1, 1):
                la = a + sd * (1.15 - t * 0.3) + 0.35 * side
                self.line(px, py, px + math.cos(la) * ll, py + math.sin(la) * ll + ll * 0.25, w * 0.75, col, op, 1.2)

    def palm(self, x, y, h, lean=0.0, col=INK, op=1.0, w=1.6):
        # trunk: two wobbly edges with ring marks
        top = (x + lean * h, y - h)
        segs = 12
        L, R = [], []
        for i in range(segs + 1):
            t = i / segs
            cx = x + lean * h * t + math.sin(t * 3.0) * h * 0.03
            cy = y - h * t
            wd = 9 * (1 - t * 0.45)
            L.append((cx - wd, cy)); R.append((cx + wd, cy))
            if 0 < i < segs:
                self.line(cx - wd, cy, cx + wd, cy + 3, w * 0.6, col, op * 0.8, 1.5)
        self.path('M' + 'L'.join('%s %s' % (f(a), f(b)) for a, b in L), w, col, op)
        self.path('M' + 'L'.join('%s %s' % (f(a), f(b)) for a, b in R), w, col, op)
        tx, ty = top
        for k in range(7):
            a = -math.pi / 2 + (k - 3) * 0.55 + self.j(0.12)
            bend = 1.1 if math.cos(a) > 0 else -1.1
            self.frond(tx, ty, a, h * self.r.uniform(0.55, 0.75), bend, 12, 1 if bend > 0 else -1, w * 0.9, col, op)

    def fern(self, x, y, s, col=INK, op=1.0, w=1.3):
        for k in range(6):
            a = -math.pi / 2 + (k - 2.5) * 0.38 + self.j(0.1)
            bend = 0.9 if math.cos(a) > 0 else -0.9
            self.frond(x, y, a, s * self.r.uniform(0.7, 1.0), bend, 10, 1 if bend > 0 else -1, w, col, op)

    def vine(self, x, y0, ln, sway, col=INK, op=1.0, w=1.6, leaves=True):
        pts = []
        n = 24
        for i in range(n + 1):
            t = i / n
            pts.append((x + math.sin(t * 2.6 + x * 0.01) * sway * t, y0 + ln * t))
        self.path('M' + 'L'.join('%s %s' % (f(a), f(b)) for a, b in pts), w, col, op)
        if leaves:
            for i in range(2, n, 2):
                px, py = pts[i]
                sd = 1 if (i // 2) % 2 else -1
                self.leaf(px, py, math.pi / 2 + sd * 1.0 + self.j(0.2), self.r.uniform(13, 19), 5, col, w * 0.8,
                          op=op)

    def temple(self, cx, base, wd, ht, tiers=5, col=INK, w=1.6):
        # a step pyramid with a central stair and a shrine on top, shaded by hatching on the right faces
        th = ht * 0.78 / tiers
        for i in range(tiers):
            w0 = wd * (1 - i * 0.16)
            y1 = base - i * th
            y0 = y1 - th
            x0, x1 = cx - w0 / 2, cx + w0 / 2
            self.path('M%s %sL%s %sL%s %sL%s %s' % (f(x0), f(y1), f(x0 + 6), f(y0), f(x1 - 6), f(y0), f(x1), f(y1)),
                      w, col, fill=PAGE)
            for k in range(int(w0 * 0.12)):
                hx = x1 - 4 - k * 3.2
                if hx < cx + wd * 0.08:
                    break
                self.line(hx, y1 - 2, hx - 3, y0 + 3, w * 0.45, col, 0.55, 0.4)
            for k in range(1, int(w0 / 34)):
                bx = x0 + k * 34 + self.j(4)
                if abs(bx - cx) > wd * 0.1:
                    self.line(bx, y1 - 1, bx + self.j(2), y0 + 2, w * 0.5, col, 0.5, 0.5)
        sw = wd * 0.16
        top = base - tiers * th
        self.path('M%s %sL%s %sL%s %sL%s %sZ' % (f(cx - sw / 2), f(base), f(cx - sw * 0.32), f(top),
                                                f(cx + sw * 0.32), f(top), f(cx + sw / 2), f(base)), w, col, fill=PAGE)
        for k in range(tiers * 3):
            yy = base - (k + 0.5) * th / 3
            t = (base - yy) / (base - top)
            hw = sw / 2 - (sw / 2 - sw * 0.32) * t
            self.line(cx - hw + 1, yy, cx + hw - 1, yy, w * 0.5, col, 0.7, 0.3)
        # shrine
        sh_w, sh_h = wd * 0.26, ht * 0.22
        sx0, sy1 = cx - sh_w / 2, top
        self.path('M%s %sL%s %sL%s %sL%s %sZ' % (f(sx0), f(sy1), f(sx0), f(sy1 - sh_h), f(sx0 + sh_w), f(sy1 - sh_h),
                                                f(sx0 + sh_w), f(sy1)), w, col, fill=PAGE)
        self.path('M%s %sL%s %sL%s %s' % (f(sx0 - 5), f(sy1 - sh_h), f(cx), f(sy1 - sh_h - 14),
                                         f(sx0 + sh_w + 5), f(sy1 - sh_h)), w, col, fill=PAGE)
        dw, dh = sh_w * 0.3, sh_h * 0.62
        self.path('M%s %sL%s %sQ%s %s %s %sL%s %sZ' % (f(cx - dw / 2), f(sy1), f(cx - dw / 2), f(sy1 - dh + 5),
                                                      f(cx), f(sy1 - dh - 6), f(cx + dw / 2), f(sy1 - dh + 5),
                                                      f(cx + dw / 2), f(sy1)), w, col, fill=INK, op=0.85)

    def compass(self, cx, cy, r, w=1.3):
        self.out.append('<circle cx="%s" cy="%s" r="%s" fill="none" stroke="%s" stroke-width="%s" opacity="0.8"/>'
                        % (f(cx), f(cy), f(r), INK, f(w)))
        self.out.append('<circle cx="%s" cy="%s" r="%s" fill="none" stroke="%s" stroke-width="%s" opacity="0.6"/>'
                        % (f(cx), f(cy), f(r * 0.8), INK, f(w * 0.6)))
        for k in range(4):
            a = k * math.pi / 2 - math.pi / 2
            tip = (cx + math.cos(a) * r * 1.05, cy + math.sin(a) * r * 1.05)
            l = (cx + math.cos(a - math.pi / 2) * r * 0.16, cy + math.sin(a - math.pi / 2) * r * 0.16)
            rr = (cx + math.cos(a + math.pi / 2) * r * 0.16, cy + math.sin(a + math.pi / 2) * r * 0.16)
            self.path('M%s %sL%s %sL%s %sZ' % (f(l[0]), f(l[1]), f(tip[0]), f(tip[1]), f(rr[0]), f(rr[1])), w,
                      INK, fill=RUST if k == 0 else 'none', op=0.9)
        self.out.append('<text x="%s" y="%s" font-family="PH" font-size="%s" fill="%s" text-anchor="middle">N</text>'
                        % (f(cx), f(cy - r * 1.18), f(r * 0.55), INK))

    def route(self, pts, w=2.4):
        d = 'M%s %s' % (f(pts[0][0]), f(pts[0][1]))
        for i in range(1, len(pts)):
            (x0, y0), (x1, y1) = pts[i - 1], pts[i]
            d += 'Q%s %s %s %s' % (f((x0 + x1) / 2 + self.j(18)), f((y0 + y1) / 2 + self.j(18)), f(x1), f(y1))
        self.path(d, w, RUST, 0.85, extra='stroke-dasharray="2 9"')
        x, y = pts[-1]
        self.line(x - 10, y - 10, x + 10, y + 10, w * 1.4, RUST, 0.95, 1)
        self.line(x - 10, y + 10, x + 10, y - 10, w * 1.4, RUST, 0.95, 1)


def defs():
    return '''<defs>
<style>
@font-face { font-family: PH; src: url("%s"); }
@font-face { font-family: PHSC; src: url("%s"); }
</style>
<filter id="paper" x="0" y="0" width="100%%" height="100%%">
  <feTurbulence type="fractalNoise" baseFrequency="0.9" numOctaves="3" seed="7" result="n"/>
  <feColorMatrix in="n" type="matrix" values="0 0 0 0 0.35  0 0 0 0 0.27  0 0 0 0 0.15  0 0 0 0.16 0"/>
</filter>
<filter id="blot" x="0" y="0" width="100%%" height="100%%">
  <feTurbulence type="fractalNoise" baseFrequency="0.012" numOctaves="3" seed="3" result="n"/>
  <feColorMatrix in="n" type="matrix" values="0 0 0 0 0.42  0 0 0 0 0.32  0 0 0 0 0.16  0 0 0 0.9 -0.32"/>
</filter>
<filter id="rough" x="-2%%" y="-2%%" width="104%%" height="104%%">
  <feTurbulence type="fractalNoise" baseFrequency="0.045" numOctaves="2" seed="11" result="n"/>
  <feDisplacementMap in="SourceGraphic" in2="n" scale="9"/>
</filter>
<radialGradient id="vig" cx="50%%" cy="45%%" r="75%%">
  <stop offset="55%%" stop-color="#000" stop-opacity="0"/>
  <stop offset="100%%" stop-color="%s" stop-opacity="0.55"/>
</radialGradient>
<linearGradient id="fade" x1="0" x2="1" y1="0" y2="0">
  <stop offset="0" stop-color="%s" stop-opacity="0"/>
  <stop offset="1" stop-color="%s" stop-opacity="0.5"/>
</linearGradient>
</defs>''' % (FONT, FONT_SC, EDGE, PAGE, PAGE)


def picture(W, H, seed, tall):
    p = Pen(seed)
    m = 14  # the page sits on a dark cloth, with a rough edge
    body = ['<rect width="%d" height="%d" fill="#1E1A12"/>' % (W, H),
            '<g filter="url(#rough)"><rect x="%d" y="%d" width="%d" height="%d" rx="6" fill="%s"/></g>'
            % (m, m, W - 2 * m, H - 2 * m, PAGE),
            '<rect x="%d" y="%d" width="%d" height="%d" filter="url(#blot)" opacity="0.55"/>' % (m, m, W - 2 * m, H - 2 * m),
            '<rect x="%d" y="%d" width="%d" height="%d" filter="url(#paper)"/>' % (m, m, W - 2 * m, H - 2 * m)]
    # faint ruled lines and a margin, like the journal's pages
    for y in range(m + 46, H - m - 10, 34):
        body.append('<line x1="%d" y1="%d" x2="%d" y2="%d" stroke="%s" stroke-width="1" opacity="0.18"/>'
                    % (m + 8, y, W - m - 8, y, INK_S))
    body.append('<line x1="%d" y1="%d" x2="%d" y2="%d" stroke="%s" stroke-width="1.4" opacity="0.35"/>'
                % (W * 0.06, m + 6, W * 0.06, H - m - 6, RUST))
    ground = H - m - (54 if tall else 40)

    # background layer: faded palms and the temple
    bg = Pen(seed + 1)
    for k in range(5):
        x = W * (0.48 + k * 0.11) + bg.j(20)
        bg.palm(x, ground + 6, H * (0.42 if tall else 0.48) * bg.r.uniform(0.8, 1.05), bg.j(0.12), INK_S, 0.45, 1.3)
    tcx = W * 0.79
    p.temple(tcx, ground, W * 0.22, H * (0.5 if tall else 0.62))
    # foreground palms on both sides, ferns along the ground
    p.palm(W * 0.955, ground + 10, H * (0.62 if tall else 0.78), -0.18)
    p.palm(W * (0.68 if tall else 0.64), ground + 12, H * (0.5 if tall else 0.6), 0.1)
    for k in range(16):
        x = W * 0.4 + k * (W * 0.6 / 15) + p.j(12)
        p.fern(x, ground + 8 + p.j(4), H * (0.08 if tall else 0.1) * p.r.uniform(0.7, 1.15), INK, 0.7, 1.0)
    p.path('M%s %s' % (f(W * 0.33), f(ground + 4)) + ''.join(
        'L%s %s' % (f(W * 0.33 + i * 18), f(ground + 4 + p.j(2.5))) for i in range(int(W * 0.67 / 18) + 1)), 1.5)
    # vines from the top edge
    for k, (fx, ln) in enumerate([(0.585, 0.34), (0.665, 0.2), (0.735, 0.27), (0.88, 0.3)]):
        p.vine(W * fx, m - 4, H * ln, 14 + k * 3, INK, 0.9, 1.5)
    # the route from the left page edge to the temple door, and a compass
    route = [(W * 0.30, ground - 14), (W * 0.40, ground - 34), (W * 0.5, ground - 8), (W * 0.6, ground - 26),
             (tcx - W * 0.06, ground - 6)]
    p.route([(x, y) for x, y in route])
    p.compass(W * 0.2, H * 0.8, 34) if tall else p.compass(W * 0.53, H * 0.3, 26)

    # words
    tx = W * 0.085
    if tall:
        y1, s1, y2, s2, y3, s3 = H * 0.2, 34, H * 0.38, 92, H * 0.5, 27
    else:
        y1, s1, y2, s2, y3, s3 = H * 0.25, 30, H * 0.5, 84, H * 0.67, 24
    words = [
        '<text x="%s" y="%s" font-family="PHSC" font-size="%s" letter-spacing="3" fill="%s">PITFALL: THE LOST EXPEDITION</text>'
        % (f(tx), f(y1), s1, INK),
        '<text x="%s" y="%s" font-family="PH" font-size="%s" fill="%s">Expanded Edition</text>' % (f(tx - 4), f(y2), s2, RUST),
    ]
    lines = (['Engine fixes, a modern renderer,', 'a map editor and modding for the 2004 PC port'] if tall
             else ['Engine fixes, a modern renderer, a map editor and modding for the 2004 PC port'])
    for i, t in enumerate(lines):
        words.append('<text x="%s" y="%s" font-family="PH" font-size="%s" fill="%s" opacity="0.9">%s</text>'
                     % (f(tx), f(y3 + i * s3 * 1.3), s3, INK_S, t))
    und = Pen(seed + 5)
    und.path('M%s %sQ%s %s %s %s' % (f(tx), f(y2 + 14), f(tx + 260), f(y2 + 22), f(tx + 560), f(y2 + 10)), 2.6, RUST, 0.8)
    note = ('<text x="%s" y="%s" font-family="PH" font-size="%s" fill="%s" opacity="0.75" '
            'transform="rotate(-4 %s %s)">* the vines are load-bearing. allegedly.</text>'
            % (f(W * (0.3 if tall else 0.085)), f(H * (0.82 if tall else 0.86)), 23 if tall else 19, INK,
               f(W * (0.3 if tall else 0.085)), f(H * (0.82 if tall else 0.86))))
    return ('<svg xmlns="http://www.w3.org/2000/svg" width="%d" height="%d" viewBox="0 0 %d %d">' % (W, H, W, H)
            + defs() + ''.join(body) + ''.join(bg.out) + ''.join(p.out) + ''.join(und.out) + ''.join(words) + note
            + '<rect x="%d" y="%d" width="%d" height="%d" fill="url(#vig)" pointer-events="none"/>' % (m, m, W - 2 * m, H - 2 * m)
            + '</svg>')


def render(svg, png, W, H):
    from playwright.sync_api import sync_playwright
    tmp = png + '.svg.html'
    open(tmp, 'w').write('<!doctype html><html><body style="margin:0">%s</body></html>' % svg)
    with sync_playwright() as pw:
        b = pw.chromium.launch()
        pg = b.new_page(viewport={'width': W, 'height': H}, device_scale_factor=2)
        pg.goto('file://' + os.path.abspath(tmp))
        pg.wait_for_timeout(400)
        pg.screenshot(path=png, clip={'x': 0, 'y': 0, 'width': W, 'height': H})
        b.close()
    os.remove(tmp)


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, '.github', 'art')
    os.makedirs(out, exist_ok=True)
    from PIL import Image
    # banner: twice the size for sharp text on high-DPI screens; social preview: 1280x640, under GitHub's 1 MB
    for name, W, H, tall, scale in (('banner', 1280, 400, False, 2), ('social-preview', 1280, 640, True, 1)):
        png = os.path.join(out, name + '.tmp.png')
        render(picture(W, H, 1982, tall), png, W, H)
        im = Image.open(png).convert('RGB')
        if scale == 1:
            im = im.resize((W, H), Image.LANCZOS)
        jpg = os.path.join(out, name + '.jpg')
        im.save(jpg, quality=90, optimize=True, progressive=True)
        os.remove(png)
        print(jpg, os.path.getsize(jpg))


if __name__ == '__main__':
    main()
