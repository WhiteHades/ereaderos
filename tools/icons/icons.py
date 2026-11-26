#!/usr/bin/env python3
# The ereaderOS icons, drawn for it, and the font they become:
#   uv run --with skia-pathops --with fonttools tools/icons/icons.py
# One 24 unit grid, one round ended stroke of 1.5 like the mark's, generous
# corners, and nothing inside a shape that it does not need. A battery is one
# whole level, in tenths. The mark and the mascots keep their own outlines.
def c(x, y, r): return f'M{x-r} {y}a{r} {r} 0 1 0 {2*r} 0a{r} {r} 0 1 0 {-2*r} 0z'
def rect(x, y, w, h, r): return f'M{x+r} {y}h{w-2*r}a{r} {r} 0 0 1 {r} {r}v{h-2*r}a{r} {r} 0 0 1 {-r} {r}h{-(w-2*r)}a{r} {r} 0 0 1 {-r} {-r}v{-(h-2*r)}a{r} {r} 0 0 1 {r} {-r}z'
import math
def ray(i, a, b):
    t = i*math.pi/4; s, k = math.sin(t), math.cos(t)
    return f'M{12+a*k:.2f} {12+a*s:.2f}L{12+b*k:.2f} {12+b*s:.2f}'
def lean(x, ground, w, h, r, deg): # a book that stands on the ground and touches the line x with its top corner
    t = math.radians(deg); dx, dy, ex, ey = math.sin(t), math.cos(t), math.cos(t), -math.sin(t)
    px, py = x + r, ground - r - (h - 2*r)*dy # the top left corner's centre
    at = lambda a, b: f'{px + a*ex + b*dx:.2f} {py + a*ey + b*dy:.2f}'
    W, H, arc = w - 2*r, h - 2*r, f'A{r} {r} 0 0 1 '
    book = f'M{at(0, -r)}L{at(W, -r)}{arc}{at(W + r, 0)}L{at(W + r, H)}{arc}{at(W, H + r)}L{at(0, H + r)}{arc}{at(-r, H)}L{at(-r, 0)}{arc}{at(0, -r)}z'
    return book, f'M{at(W/2, r*.9)}L{at(W/2, r*.9 + 2.4)}'
body = rect(0.75, 7.25, 19.5, 9.5, 2.9) # about twice as long as tall, so it reads as a battery at the digits' height
SET = {
 'HOME': (0xe0f5, ['M4.25 12.35a2.25 2.25 0 0 1 .75-1.68l5.67-5.1a2 2 0 0 1 2.66 0l5.67 5.1a2.25 2.25 0 0 1 .75 1.68v5.15a2.5 2.5 0 0 1-2.5 2.5H6.75a2.5 2.5 0 0 1-2.5-2.5z', 'M9 15.75h6'], []),
 'BOOKS': (0xe54e, [rect(4.9, 4.25, 5.3, 15.75, 1.8), 'M7.55 7.9v2.4', *lean(10.2, 20, 5.3, 14.6, 1.8, 14)], []),
 'BOOK': (0xe05f, ['M11.9 8.6C9.6 6.8 6.9 6.1 4.1 6.2a.9.9 0 0 0-.85.9v9.8a.9.9 0 0 0 .9.9c2.85-.1 5.5.55 7.75 2.3 2.25-1.75 5-2.4 7.95-2.3a.9.9 0 0 0 .9-.9V8.1', 'M11.9 20.1V8.6c.9-2.75 2.5-4.5 4.85-5.5a.6.6 0 0 1 .85.55v10.1'], []),
 'FOLDER': (0xe0d7, ['M3.5 7.5A2.5 2.5 0 0 1 6 5h2.9a2.5 2.5 0 0 1 1.85.8l.75.85a2.5 2.5 0 0 0 1.85.85H18a2.5 2.5 0 0 1 2.5 2.5v6.5A2.5 2.5 0 0 1 18 19H6a2.5 2.5 0 0 1-2.5-2.5z'], []),
 'FILE': (0xe0c0, ['M5.75 6a2.5 2.5 0 0 1 2.5-2.5h4.7a2.5 2.5 0 0 1 1.75.75l2.8 2.8a2.5 2.5 0 0 1 .75 1.75V18a2.5 2.5 0 0 1-2.5 2.5h-7.5a2.5 2.5 0 0 1-2.5-2.5z', 'M9.25 12.5h5.5M9.25 16h3.25'], []),
 'APPS': (0xe0ff, [rect(4, 4, 6.5, 6.5, 2), rect(13.5, 4, 6.5, 6.5, 2), rect(4, 13.5, 6.5, 6.5, 2), c(16.75, 16.75, 3.25)], []),
 'APP': (0xe426, [rect(4, 4, 16, 16, 4.5), 'M9 12h6'], []),
 'GEAR': (0xe154, ['M3.75 8h8.85M18.4 8h1.85M3.75 16h1.85M11.4 16h8.85', c(15.5, 8, 2.9), c(8.5, 16, 2.9)], []),
 'SEARCH': (0xe151, [c(10.75, 10.75, 6.25), 'M15.4 15.4 20 20'], []),
 'LIST': (0xe1d9, ['M9 6.25h11M9 12h11M9 17.75h11'], [c(4.75, 6.25, 1.05), c(4.75, 12, 1.05), c(4.75, 17.75, 1.05)]),
 'DISCOVER': (0xe87a, [c(12, 12, 8.25), 'M16.1 7.9 14.3 14.3 7.9 16.1 9.7 9.7z'], ['M16.1 7.9 14.3 14.3 9.7 9.7z']), # a compass: find, its needle open in half
 'RECEIVE': (0xe0b2, ['M12 3.75v10.5M7.75 10.25 12 14.5l4.25-4.25', 'M4.25 15.25v2.25a2.5 2.5 0 0 0 2.5 2.5h10.5a2.5 2.5 0 0 0 2.5-2.5v-2.25'], []),
 'UPDATE': (0xe145, ['M20 12a8 8 0 1 1-2.35-5.65L20 8.7', 'M20 3.9v4.8h-4.8'], []),
 'CLOCK': (0xe087, [c(12, 12, 8), 'M12 7.4V12l3.1 1.8'], []),
 'INK': (0xe0b4, ['M12 3.6c3.8 4.1 6 7.2 6 10.4a6 6 0 0 1-12 0c0-3.2 2.2-6.3 6-10.4z', 'M9.25 14.25A2.9 2.9 0 0 0 12 17'], []),
 'GRIP': (0xe0eb, ['M5.5 9.25h13M5.5 14.75h13'], []),
 'NEXT': (0xe06f, ['M9.25 5.25 16 12l-6.75 6.75'], []),
 'BACK': (0xe06e, ['M14.75 5.25 8 12l6.75 6.75'], []),
 'DOWN': (0xe06d, ['M5.25 9.25 12 16l6.75-6.75'], []),
 'UP': (0xe070, ['M5.25 14.75 12 8l6.75 6.75'], []),
 'MOON': (0xe11e, ['M19.9 14.3A8.1 8.1 0 1 1 9.7 4.1a6.6 6.6 0 0 0 10.2 10.2z'], []),
 'SUN': (0xe178, [c(12, 12, 4)] + [ray(i, 7.4, 9.4) for i in range(8)], []),
 'SUN_DIM': (0xe299, [c(12, 12, 4)], [c(round(12+8*math.cos(i*math.pi/4), 2), round(12+8*math.sin(i*math.pi/4), 2), .95) for i in range(8)]),
 'TIMER': (0xe1e0, [c(12, 13.25, 7.25), 'M12 9.5v3.75l2.5 1.5', 'M9.75 2.9h4.5'], []),
 'TRASH': (0xe18e, ['M4.5 7h15', 'M9 7V5.75a2 2 0 0 1 2-2h2a2 2 0 0 1 2 2V7', 'M6.25 7l.75 10.9a2.5 2.5 0 0 0 2.5 2.35h5a2.5 2.5 0 0 0 2.5-2.35L17.75 7'], []),
 'TERMINAL': (0xe20a, ['M4.75 7 9.75 12l-5 5', 'M12.5 17.25h6.75'], []),
 'ERASE': (0xe0ae, ['M9.3 5.5h8.7a2.5 2.5 0 0 1 2.5 2.5v8a2.5 2.5 0 0 1-2.5 2.5H9.3a2.5 2.5 0 0 1-1.95-.95L3.7 13a1.6 1.6 0 0 1 0-2l3.65-4.55a2.5 2.5 0 0 1 1.95-.95z', 'M11.5 9.5l5 5M16.5 9.5l-5 5'], []),
 'CHECK': (0xe226, ['M4.75 12.75 9.5 17.5 19.25 7'], []),
 'WIFI': (0xe1ae, ['M3.25 9.6a12.6 12.6 0 0 1 17.5 0', 'M6.9 13.3a7.4 7.4 0 0 1 10.2 0'], [c(12, 17.5, 1.5)]),
 'LOCK': (0xe10b, [rect(5, 10.5, 14, 9.75, 2.75), 'M8.25 10.5V7.75a3.75 3.75 0 0 1 7.5 0v2.75'], []),
 'ASLEEP': (0xf003, ['M4.9 13.4H21.6M18.5 13.4c0-3.75-2.95-6.7-6.8-6.7s-6.8 2.95-6.8 6.7 2.95 6.85 6.95 6.85c2.4 0 4.3-.9 5.65-2.55', ('M7.75 10.05c.6.9 2.1.9 2.7 0M12.95 10.05c.6.9 2.1.9 2.7 0', 1.15), ('M18.1 2.3h3.5l-3.5 4.1h3.5', 1.25)], []),
 'SHIFT': (0xe1e4, ['M11.1 4.4 4.3 11.2a1 1 0 0 0 .7 1.7h2.75v4.6a1.75 1.75 0 0 0 1.75 1.75h5a1.75 1.75 0 0 0 1.75-1.75v-4.6H19a1 1 0 0 0 .7-1.7l-6.8-6.8a1.25 1.25 0 0 0-1.8 0z'], []),
}

# Drawn for the site so far: they join the font when the interface needs them.
MORE = {
 'COVER': [rect(5, 3.25, 14, 17.5, 2.75), 'M9 3.25v17.5'],
 'TYPE': ['M3.5 18.75 9.2 5.5a.85.85 0 0 1 1.6 0l5.7 13.25', 'M5.6 14.25h8.8', 'M20.25 9.5v9.25M18 9.5h4.5'],
 'PEN': ['M14.6 5.4l4 4L8.6 19.4l-4.85.85.85-4.85z', 'M12.5 7.5l4 4'],
 'INBOX': ['M12 3.75v10', 'M7.75 9.75 12 14l4.25-4.25', 'M4 15v2.25a3 3 0 0 0 3 3h10a3 3 0 0 0 3-3V15'],
 'SPEED': ['M4.1 17.2a8.75 8.75 0 1 1 15.8 0', 'M12 14.5 16.2 9.2'],
 'CLOCK': [c(12, 12, 8.25), 'M12 7.25V12l3.1 1.85'],
 'SHIELD': ['M12 3.4c2.2 1.5 4.6 2.2 7.25 2.3v5.6c0 4.5-2.8 7.6-7.25 9.3-4.45-1.7-7.25-4.8-7.25-9.3V5.7c2.65-.1 5.05-.8 7.25-2.3z', 'M8.9 12l2.2 2.2 4-4.4'],
 'QUIET': [c(12, 12, 8.25), 'M6.3 6.3l11.4 11.4'],
}

def tenths(n):
    x, y, r = 1.1, 7.6, 2.55 # under the outline, so no seam shows
    h, full = 8.8, 18.8
    w = round(full * n / 10, 2)
    if n == 0: return []
    if w >= full: return [rect(x, y, full, h, r)]
    if w <= r: # the round end alone
        dy = r - math.sqrt(max(0, r * r - (r - w) ** 2))
        dy = round(dy, 3)
        return [f'M{x + w} {y + dy}A{r} {r} 0 0 0 {x} {y + r}v{h - 2 * r}A{r} {r} 0 0 0 {x + w} {y + h - dy}z']
    if w > full - r: # into the far round end
        over = w - (full - r); dy = round(r - math.sqrt(max(0, r * r - over * over)), 3)
        return [f'M{x + r} {y}H{x + full - r}A{r} {r} 0 0 1 {x + w} {y + dy}V{y + h - dy}A{r} {r} 0 0 1 {x + full - r} {y + h}H{x + r}A{r} {r} 0 0 1 {x} {y + h - r}v{-(h - 2 * r)}A{r} {r} 0 0 1 {x + r} {y}z']
    return [f'M{x + r} {y}H{x + w}V{y + h}H{x + r}A{r} {r} 0 0 1 {x} {y + h - r}v{-(h - 2 * r)}A{r} {r} 0 0 1 {x + r} {y}z']
# Charging, the bolt sits inside and stays one whole shape: dark with a clear
# edge where the level is behind it, cut out of the level once that surrounds it.
bolt = 'M11.25 8.45 7.55 12.2a.35.35 0 0 0 .24.6h2.16l-.55 2.75c-.08.38.38.62.65.35L13.55 11.8a.35.35 0 0 0-.25-.6h-2l.55-2.4c.1-.38-.32-.63-.6-.35z'
for n in range(11):
    SET[f'BATTERY_{n}'] = (0xf010 + n, [body, 'M22.9 10.75v2.5'], tenths(n))
    SET[f'CHARGING_{n}'] = (0xf01b + n, [body, 'M22.9 10.75v2.5'], tenths(n), bolt, n < 7)

def site():
    """The set as SVG for the site: site/src/icons.json."""
    import json, os
    out = {n.lower(): [list(d) if isinstance(d, tuple) else d for d in s] + [{'fill': d} for d in f] for n, (_, s, f, *_) in SET.items() if not n.startswith(('BATTERY', 'CHARGING'))}
    out |= {n.lower(): s for n, s in MORE.items()}
    json.dump(out, open(os.path.join(os.path.dirname(__file__), '../../site/src/icons.json'), 'w'), separators=(',', ':'))

def main():
    import os
    import pathops
    from fontTools.pens.cu2quPen import Cu2QuPen
    from fontTools.pens.ttGlyphPen import TTGlyphPen
    from fontTools.svgLib.path import parse_path
    from fontTools.ttLib import TTFont
    from fontTools.pens.transformPen import TransformPen
    k = 1000 / 24 * 1.12 # the grid to the font, as large as the letters beside it ask
    grid = (k / 16, 0, 0, -k / 16, 500 - 12 * k, 330 + 12 * k)
    name = os.path.join(os.path.dirname(__file__), '../../src/runtime/ereaderos-icons.ttf')
    font = TTFont(name)
    glyf, hmtx = font['glyf'], font['hmtx']
    keep = {0xf000, 0xf001}
    cmap = {cp: g for cp, g in font.getBestCmap().items() if cp in keep}
    order = ['.notdef'] + [cmap[cp] for cp in sorted(keep)]
    glyphs, widths = {g: glyf[g] for g in order}, {g: hmtx[g] for g in order}
    F = 16 # strokes are rounded at this scale: at the grid's own, small circles come out square
    draw = lambda d, path: parse_path(d, TransformPen(path.getPen(), (F, 0, 0, F, 0, 0)))
    for cp, strokes, fills, *cut in SET.values():
        shape = pathops.Path()
        for d in fills: draw(d, shape)
        shape.simplify(fix_winding=True) # filled whichever way it was drawn
        if cut:
            edge, inside = pathops.Path(), pathops.Path()
            draw(cut[0], edge)
            draw(cut[0], inside)
            if cut[1]:
                edge.stroke(1.5 * F, pathops.LineCap.ROUND_CAP, pathops.LineJoin.ROUND_JOIN, 4)
                edge.convertConicsToQuads(0.1)
                edge = pathops.op(edge, inside, pathops.PathOp.UNION)
            shape = pathops.op(shape, edge, pathops.PathOp.DIFFERENCE)
            if cut[1]: shape = pathops.op(shape, inside, pathops.PathOp.UNION)
        for d in strokes: # a finer one, for a face, brings its width
            d, width = d if isinstance(d, tuple) else (d, 1.5)
            one = pathops.Path()
            draw(d, one)
            one.stroke(width * F, pathops.LineCap.ROUND_CAP, pathops.LineJoin.ROUND_JOIN, 4)
            one.convertConicsToQuads(0.1)
            pathops.union([one], shape.getPen())
        shape.simplify(fix_winding=True, keep_starting_points=False)
        shape.convertConicsToQuads(0.1)
        pen = TTGlyphPen(None)
        shape.draw(TransformPen(Cu2QuPen(pen, 0.6, reverse_direction=False), grid))
        g = f'i{cp:04X}'
        glyphs[g], widths[g], cmap[cp] = pen.glyph(), (1000, 0), g
        order.append(g)
    font.setGlyphOrder(order)
    glyf.glyphs, glyf.glyphOrder = glyphs, order
    for g in order: glyphs[g].recalcBounds(glyf) if hasattr(glyphs[g], 'numberOfContours') and glyphs[g].numberOfContours else None
    # Each drawn icon starts at its ink and is as wide as it: FBInk centres a line on its pen width up to the
    # ink's right edge, so a left margin with no right one to match pushed every centred icon off its axis.
    for g in order:
        gl = glyphs[g]
        if g.startswith('i') and getattr(gl, 'numberOfContours', 0):
            gl.coordinates.translate((-gl.xMin, 0))
            gl.recalcBounds(glyf)
            widths[g] = (gl.xMax - gl.xMin, 0)
    hmtx.metrics = {g: (widths[g][0], getattr(glyphs[g], 'xMin', 0) or 0) for g in order}
    for table in font['cmap'].tables: table.cmap = dict(cmap)
    for t in ('GSUB', 'GPOS', 'GDEF', 'post'): 
        if t in font and t != 'post': del font[t]
    font['post'].formatType = 3.0
    font['maxp'].numGlyphs = len(order)
    font.save(name)
    print(len(cmap), 'glyphs', os.path.getsize(name), 'bytes')

if __name__ == '__main__':
    import sys
    site() if sys.argv[1:] == ['site'] else main()
