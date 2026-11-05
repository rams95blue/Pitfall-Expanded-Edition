#!/usr/bin/env python3
"""Writes "Expanded Edition Manual.pdf": what the Expanded Edition adds to Pitfall: The Lost Expedition
(PC) and how to use it. The installer builder (launcher > Installer) puts it in the installer.

    python3 tools/manual/make_manual.py [out.pdf] [version]

Needs reportlab. Headings use Patrick Hand SC (third_party/fonts, the launcher's journal hand),
the text DejaVu Sans (any sans with Latin-1 works: change BODY_FONT).
"""
import os, sys, datetime

from reportlab.lib import colors
from reportlab.lib.enums import TA_CENTER
from reportlab.lib.pagesizes import A4
from reportlab.lib.styles import ParagraphStyle
from reportlab.lib.units import mm
from reportlab.pdfbase import pdfmetrics
from reportlab.pdfbase.ttfonts import TTFont
from reportlab.platypus import (BaseDocTemplate, Frame, Image, KeepTogether, NextPageTemplate, PageBreak, PageTemplate,
                                Paragraph, Spacer, Table, TableStyle)

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, '..', '..')
IMG = os.path.join(HERE, 'img')
OUT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'dist', 'Expanded Edition Manual.pdf')
VERSION = sys.argv[2] if len(sys.argv) > 2 else '0.60.0'

pdfmetrics.registerFont(TTFont('Hand', os.path.join(ROOT, 'third_party', 'fonts', 'PatrickHandSC-Regular.ttf')))
pdfmetrics.registerFont(TTFont('HandR', os.path.join(ROOT, 'third_party', 'fonts', 'PatrickHand-Regular.ttf')))
for name, f in (('Body', 'DejaVuSans.ttf'), ('Body-Bold', 'DejaVuSans-Bold.ttf'), ('Body-Oblique', 'DejaVuSans-Oblique.ttf'),
                ('Mono', 'DejaVuSansMono.ttf')):
    pdfmetrics.registerFont(TTFont(name, '/usr/share/fonts/truetype/dejavu/' + f))
pdfmetrics.registerFontFamily('Body', normal='Body', bold='Body-Bold', italic='Body-Oblique', boldItalic='Body-Bold')

INK = colors.HexColor('#3b2412')
RED = colors.HexColor('#8f2e1c')
PAPER = colors.HexColor('#f3ead2')
LINE = colors.HexColor('#c9b68a')
SHADE = colors.HexColor('#e8dcbc')

st = {
    'title': ParagraphStyle('title', fontName='Hand', fontSize=34, leading=40, textColor=INK, alignment=TA_CENTER),
    'sub': ParagraphStyle('sub', fontName='HandR', fontSize=17, leading=22, textColor=RED, alignment=TA_CENTER),
    'h1': ParagraphStyle('h1', fontName='Hand', fontSize=24, leading=30, textColor=INK, spaceBefore=14, spaceAfter=8, keepWithNext=1),
    'h2': ParagraphStyle('h2', fontName='Hand', fontSize=16, leading=20, textColor=RED, spaceBefore=10, spaceAfter=4, keepWithNext=1),
    'p': ParagraphStyle('p', fontName='Body', fontSize=9.4, leading=13.4, textColor=INK, spaceAfter=5),
    'small': ParagraphStyle('small', fontName='Body', fontSize=8, leading=11, textColor=INK),
    'cap': ParagraphStyle('cap', fontName='Body-Oblique', fontSize=8, leading=10.5, textColor=colors.HexColor('#6b5236'), alignment=TA_CENTER,
                          spaceAfter=8),
    'cell': ParagraphStyle('cell', fontName='Body', fontSize=8.4, leading=11.2, textColor=INK),
    'cellb': ParagraphStyle('cellb', fontName='Body-Bold', fontSize=8.4, leading=11.2, textColor=INK),
    'key': ParagraphStyle('key', fontName='Mono', fontSize=8.4, leading=11.2, textColor=INK),
}


def P(t, s='p'):
    return Paragraph(t, st[s])


def pic(name, width, caption=None):
    path = os.path.join(IMG, name)
    from reportlab.lib.utils import ImageReader
    iw, ih = ImageReader(path).getSize()
    im = Image(path, width=width, height=width * ih / iw)
    im.hAlign = 'CENTER'
    out = [im]
    if caption:
        out.append(Spacer(1, 3))
        out.append(P(caption, 'cap'))
    return KeepTogether(out)


def table(rows, widths, head=True, key_col=None):
    data = []
    for i, r in enumerate(rows):
        cells = []
        for j, c in enumerate(r):
            style = 'cellb' if (head and i == 0) else ('key' if key_col == j else 'cell')
            cells.append(P(c, style))
        data.append(cells)
    t = Table(data, colWidths=widths, repeatRows=1 if head else 0)
    cmds = [('VALIGN', (0, 0), (-1, -1), 'TOP'), ('LINEBELOW', (0, 0), (-1, -1), 0.4, LINE),
            ('TOPPADDING', (0, 0), (-1, -1), 3), ('BOTTOMPADDING', (0, 0), (-1, -1), 3)]
    if head:
        cmds += [('BACKGROUND', (0, 0), (-1, 0), SHADE), ('LINEBELOW', (0, 0), (-1, 0), 0.8, RED)]
    t.setStyle(TableStyle(cmds))
    return t


def page_bg(c, doc):
    c.saveState()
    w, h = A4
    c.setFillColor(PAPER)
    c.rect(0, 0, w, h, stroke=0, fill=1)
    c.setStrokeColor(LINE)
    c.setLineWidth(0.8)
    c.rect(12 * mm, 12 * mm, w - 24 * mm, h - 24 * mm, stroke=1, fill=0)
    if doc.page > 1:
        c.setFont('HandR', 10)
        c.setFillColor(colors.HexColor('#6b5236'))
        c.drawString(18 * mm, 15 * mm, 'Pitfall: The Lost Expedition - Expanded Edition')
        c.drawRightString(w - 18 * mm, 15 * mm, str(doc.page))
    c.restoreState()


W = A4[0] - 40 * mm  # text width


def build():
    doc = BaseDocTemplate(OUT, pagesize=A4, leftMargin=20 * mm, rightMargin=20 * mm, topMargin=20 * mm, bottomMargin=22 * mm,
                          title='Pitfall: The Lost Expedition - Expanded Edition: Manual', author='Expanded Edition',
                          subject='What the Expanded Edition adds and how to use it')
    frame = Frame(doc.leftMargin, doc.bottomMargin, doc.width, doc.height, id='f')
    doc.addPageTemplates([PageTemplate(id='page', frames=[frame], onPage=page_bg)])
    s = []

    # ---------------------------------------------------------------- cover
    s.append(Spacer(1, 30 * mm))
    s.append(pic('banner.png', W * 0.9))
    s.append(Spacer(1, 10 * mm))
    s.append(P('Expanded Edition', 'title'))
    s.append(Spacer(1, 2 * mm))
    s.append(P('The manual', 'sub'))
    s.append(Spacer(1, 14 * mm))
    s.append(P('What the Expanded Edition adds to the PC version of <i>Pitfall: The Lost Expedition</i> (2004), how to '
               'install it, play it, change it and keep it.', 'p'))
    s.append(Spacer(1, 40 * mm))
    s.append(P('Version %s, %s. An unofficial fan project, not affiliated with Activision, Aspyr or Edge of Reality. '
               'The game is theirs; this edition only changes how it runs.' % (VERSION, datetime.date.today().strftime('%B %Y')), 'small'))
    s.append(PageBreak())

    # ---------------------------------------------------------------- contents
    s.append(P('Contents', 'h1'))
    toc = [('1', 'What the Expanded Edition is'), ('2', 'Installing, first start, removing'), ('3', 'The launcher and the in-game menu'),
           ('4', 'Keys'), ('5', 'What is added, area by area'), ('6', 'Maps: test map, debug box, map editor'),
           ('7', 'The other versions: Wii and Xbox prototype'), ('8', 'Mods, upscaled sounds and textures'),
           ('9', 'Making an installer of your game'), ('10', 'Files, settings and troubleshooting')]
    s.append(table([[n, t] for n, t in toc], [12 * mm, W - 12 * mm], head=False))
    s.append(PageBreak())

    # ---------------------------------------------------------------- 1
    s.append(P('1. What the Expanded Edition is', 'h1'))
    s.append(P('The 2004 PC port of <i>Pitfall: The Lost Expedition</i> runs on a modern PC only with trouble: five fixed '
               'resolutions, a stretched picture, a keyboard hook that fights Windows, no mouse, music that never plays and a game '
               'that quits when it loses focus. The Expanded Edition is a replacement <b>dinput8.dll</b> that sits next to the '
               "game's exe and changes the game from the inside, one function at a time, plus a launcher (<b>PTLE Launcher.exe</b>) "
               'that replaces the original Start.exe.'))
    s.append(P('It fixes what the port broke, adds what a modern PC game is expected to have (any resolution, widescreen, '
               'mouse and controller, rebindable keys, modern graphics), restores things the game had on other systems (the '
               "Wii version's full-quality music and fixes, the Xbox prototype's textures, title screen and levels) and opens the "
               'game to mods: texture and sound packs, upscaled audio, a map editor, plugins.'))
    s.append(P('Every change can be switched off. The game files themselves are never modified: the mod works on the game in '
               'memory, and new or changed data goes to the <b>Game\\mods</b> folder.'))
    s.append(P('The source code, documentation of the reverse engineering and the changelog of every version are in the '
               'project (ptle-pc).', 'small'))

    # ---------------------------------------------------------------- 2
    s.append(P('2. Installing, first start, removing', 'h1'))
    s.append(P('With the installer', 'h2'))
    s.append(P('Run <b>Setup.exe</b> (keep it next to its <b>payload</b> folder). Pick a folder (not under Program Files: the game '
               'writes its settings and logs next to itself), choose the parts to install and press Install:'))
    s.append(table([
        ['Part', 'What it holds'],
        ['The game with the Expanded Edition', 'The game, the mod, the launcher, every mod pack and setting as they were kept.'],
        ['Upscaled voices and sound effects', 'Higher-quality versions of the voices and effects, played in place of the originals.'],
        ['Archive of the Wii and Xbox versions', 'Pitfall: The Big Adventure (Wii, 2008) and the November 2003 Xbox prototype, '
                                                 'kept as they are in the Archive folder.'],
    ], [55 * mm, W - 55 * mm]))
    s.append(Spacer(1, 4))
    s.append(pic('setup.jpg', W * 0.85, 'Setup: the welcome page and the choice of folder and parts.'))
    s.append(P('Setup makes a desktop shortcut and a Start menu folder (the launcher, the game, this manual, the uninstaller), '
               'and an entry in Windows\' <i>Installed apps</i>.'))
    s.append(P('By hand', 'h2'))
    s.append(P('Copy the contents of the Expanded Edition zip into the game\'s <b>Game</b> folder, next to '
               '<b>PITFALL The Lost Expedition.exe</b>. Only that folder matters: the game reads everything from it.'))
    s.append(P('First start', 'h2'))
    s.append(P('Start <b>PTLE Launcher.exe</b>, check the Display tab (resolution, window or full screen) and press <b>Play!</b>. '
               'The game can also be started from its exe directly. In the game, <b>F1</b> opens the Expanded Edition menu; the '
               "game's own book menu has an <b>EXPANDED EDITION</b> page under Options too."))
    s.append(P('Removing', 'h2'))
    s.append(P('Uninstall from the Start menu or Windows\' Installed apps. Only the files the installer put there are removed: '
               'your saves, settings, screenshots and mods you added stay, unless you tick <i>Also delete everything else</i>.'))

    # ---------------------------------------------------------------- 3
    s.append(P('3. The launcher and the in-game menu', 'h1'))
    s.append(P('The launcher (<b>PTLE Launcher.exe</b>) and the in-game menu (<b>F1</b>) show the same settings; changes are '
               'saved in <b>Game\\ptlefix.ini</b>. Most apply at once; those marked <i>restart</i> need the game restarted (<b>Restart the game</b>, at the bottom of the F1 menu, saves and does it at once). Every '
               'setting has a <b>(?)</b> with what it does.'))
    s.append(pic('launcher.jpg', W * 0.5, 'The launcher.'))
    s.append(table([
        ['Tab', 'What is there'],
        ['Display', 'Resolution, window mode, refresh rate, renderer (Direct3D 9 or Vulkan through DXVK), frame-rate limit, VSync, '
                    'field of view, widescreen, draw distances, HUD size and corners, HUD auto-hide, status panel, FPS counter, timer.'],
        ['Graphics', 'Anti-aliasing (MSAA, SMAA, FXAA), anisotropic filtering, ambient occlusion, bloom, sun shafts, colour grading, '
                     'sharpening, depth of field, high-resolution water and reflections, shadows, torch light, natural motion (head '
                     'look, body physics).'],
        ['Controls', 'Key and mouse-button bindings (two per action), controller, mouse look and sensitivity, quick items, walk, '
                     'sling with the mouse, heroic-move keys, camera keys.'],
        ['System', 'Desktop-friendly mode, Alt+Tab and focus, audio, cutscene skipping, mods on/off, logs and diagnostics.'],
        ['Legacy (launcher)', "Everything the original Start.exe stored, including its hidden options."],
        ['Mods (launcher)', 'Mod packs, import (upscaled textures and sounds, the Wii disc, the Xbox prototype) and export.'],
        ['Maps and levels (launcher)', 'The level studio (every level of the game in 3D, edited as a copy) and the new-map editor (section 6).'],
        ['Advanced (launcher)', 'With the Advanced box ticked: every setting of ptlefix.ini, the hidden ones too, with what each does.'],
        ['Installer (launcher)', 'Makes an installer of your game (section 9).'],
        ['Gameplay, Cheats, Objects, Post FX, Audio (F1)', 'Tuning values, the console cheats, the object editor, the look '
                                                          'settings per map, the sound mixer; maps to load.'],
    ], [40 * mm, W - 40 * mm]))
    s.append(Spacer(1, 6))
    s.append(pic('f1menu.jpg', W * 0.5, 'F1 in the game: the same settings over the game.'))

    # ---------------------------------------------------------------- 4
    s.append(P('4. Keys', 'h1'))
    s.append(P('The default keys (the <i>Modern</i> preset; the original layout is one click away in Controls). Every key can be '
               'changed, mouse buttons and the wheel included.'))
    s.append(table([
        ['Action', 'Key'],
        ['Move', 'W A S D'],
        ['Jump / confirm', 'Space, Enter'],
        ['Run (heroic button)', 'Left Shift'],
        ['Crouch', 'Left Ctrl'],
        ['Strike', 'F, left mouse button'],
        ['Look (first person)', 'R, right mouse button'],
        ['Sneak', 'C'],
        ['Look left / right', 'Q / E'],
        ['Item wheel: hold Toggle item + a direction, then W A S D pick the item', 'Tab + W A S D'],
        ['Item / camera directions', 'Arrow keys'],
        ['Quick items (hold: change what the slot holds)', '1 2 3 4'],
        ['Use the item with the mouse', 'hold Left Alt + mouse buttons'],
        ['Steer Harry with the mouse (ledges, vines; the camera holds still)', 'middle mouse button'],
        ['Paddle the raft (on the water): left arm forward / back, right arm forward / back', 'Q / A, E / D (or hold the middle mouse button and move the mouse)'],
        ['Walk (toggle)', 'Caps Lock'],
        ['Breakdance strike / rising kick', 'B / G'],
        ['Heroic dive (without sprinting; while sprinting Jump dives)', 'T'],
        ['Speed up / down (step)', 'mouse wheel'],
        ['Camera zoom in / out', 'Z / X'],
        ['Climb a vine', 'hold Left Ctrl + W / S'],
        ['Skip a cutscene', 'Space'],
        ['Expanded Edition menu', 'F1'],
        ['Screenshot (PNG, Game\\screenshots)', 'F12'],
        ['Hide / show the HUD', 'F10'],
        ['Pause, back in the book menus (Esc always; a second pause key of yours in Controls)', 'Esc'],
    ], [W * 0.62, W * 0.38], key_col=1))
    s.append(Spacer(1, 6))
    s.append(P('Controllers are read through XInput (Xbox-style pads) with separate triggers; the buttons are '
               'rebound in Controls too. In the sling\'s aim the mouse aims directly: hold the left button to charge, let go to '
               'shoot, and the movement keys walk while aiming.'))

    # ---------------------------------------------------------------- 5
    s.append(P('5. What is added, area by area', 'h1'))
    areas = [
        ('Fixes', [
            'Music plays (the port built every music file name wrong).',
            'Alt+Tab no longer quits the game; Alt+F4 works; pause when the window loses focus; no keyboard hook, no global hotkeys, the taskbar left alone.',
            'Keys stuck after Alt+Tab, the camera zooming in on jumps, empty tip boxes, the HUD\'s health bamboo, the gas mask that could not be picked, water reflections dropping out, pink texture noise, freezes after sounds: fixed.',
            'Stability: the engine\'s memory raised (Large Address Aware), crashes on long sessions addressed, a map request during loading waits.',
        ]),
        ('Display', [
            'Any resolution and refresh rate, borderless window, Hor+ widescreen and a live field-of-view offset.',
            'The HUD and menus at their designed 4:3 shape; the HUD in the screen\'s corners, sized per corner, sliding away when idle.',
            'Frame-rate limit up to 360 fps, VSync switch, Vulkan renderer (DXVK), longer draw distances.',
            'Status panel (level, Harry\'s state and speed, mods in use, frame rate), speedrun timer, FPS counter.',
            'Every tip (the Expanded Edition\'s and the game\'s own hint boxes) as a note under the hearts, readable, with your keys; each kind of note (tips, the game\'s hints, speed, camera zoom, map notes) stays as long as you set (F1 > HUD). At the bottom centre, stacked so they never overlap: the tips (reddish, with the item\'s or move\'s icon, the game\'s unused move icons included), the area\'s name as the game showed it, "To &lt;level&gt;" by an exit and the cinematic texts ("24 hours earlier..."), each with its own size, colours and time (F1 > HUD). The game\'s pickup jingle plays for every new item and move.',
            'The title screen picked from the PC\'s, the Xbox prototype\'s, the PlayStation demo\'s, the Wii\'s or your own picture, the same for the splash at launch, and straight to the book menu with every intro skipped (F1 > System).',
        ]),
        ('Graphics', [
            'Ambient occlusion, bloom, sun shafts, colour grading per map, sharpening, depth of field in cutscenes.',
            'MSAA 2/4/8x, SMAA and FXAA, anisotropic filtering up to 16x, larger shadow textures.',
            'High-resolution water with real reflections, flowing currents, raft wakes and splashes.',
            'Under the water the picture turns blue-green and murky, the far blurred (Underwater look); the water is see-through looking down (its waves still show, and the effects under it, eels and wakes, show through), and Harry\'s hands and kicks stir it.',
            'The torch lights what is near it with flickering shadows; a lit stick of dynamite gives a faint, crackling glow.',
            'Natural motion: Harry looks where the camera looks; body physics.',
            'The launcher\'s hidden options (fog, particles, high-quality models, distance clipping).',
        ]),
        ('Controls and camera', [
            'Mouse look that stays where you put it, free camera pitch, looking up from the lowest point (the view rises with Harry kept in the picture, the camera stays), zoom keys, vertical sensitivity of its own.',
            'Rebindable keys and mouse buttons (two per action), XInput controllers, a modern preset.',
            'Item wheel on Tab + W A S D, quick items on 1-4, item use with the mouse, mouse steering on ledges and vines, vine climbing keys.',
            'Sling with the mouse, walking while aiming the sling (a move the port had cut), with Harry\'s own walk on his legs.',
            'Heroic moves in one key (breakdance strike, rising kick), the heroic dive only while sprinting, or on its own key (T) from standing or running, Esc goes back in the book menus.',
            'Tips in context the first time a feature is used, with your own keys.',
        ]),
        ('Movement and gameplay', [
            'Optional momentum movement: Quake 3 / CPMA-style strafe jumping and bunny hopping, every move keeping its speed.',
            'The developers\' 70 tuning values live (run, jump, super run, falling damage...), camera distance.',
            'Save anywhere (the game\'s own save screen), cutscene skipping; for testing, every item, upgrade and full health in one button.',
            'All 12 console cheats as switches (play as Nicole, the Native or 1982 Harry, the Atari 2600 Pitfall! games...).',
        ]),
        ('Audio', [
            'Stereo effects (the port played every effect in the middle), a 48 kHz mixer.',
            'Reverb per map that opens up under the sky, underwater muffle.',
            'Upscaled voices and sound effects at any rate, at full quality.',
            'The Wii version\'s music: the same 68 tracks at 48 kHz with the full treble the PC\'s lost.',
        ]),
        ('Content from the other versions', [
            'The Wii version\'s fixes (the Native Jungle ambush gate) and larger textures.',
            'The Xbox prototype\'s larger textures, its "Pitfall Harry" title screen and intro, and its 70 levels as they were in November 2003.',
            '39 levels that ship in the files but no script loads (the developers\' own test levels among them: "0 - justin", '
            '"0 - evan"...), and the developers\' test map.',
            'ptfextended, a map of its own with the cut content on pads (Launcher > Maps and levels > Levels of the game: Build): '
            'the mole, who turns to Harry and throws while he is near; the save-point lever on its wall; the Xbox prototype\'s '
            'giant torch, lightning sparks, small flame geyser, falling icicle platform and breakable pillar.',
        ]),
        ('Modding', [
            'Mod packs (switched on and off in the launcher), texture packs (DDS / PNG, any resolution), sound packs.',
            'Export of the music, movies, sounds, textures and models; import of upscaled versions; a sound test with the cut sounds first (Launcher > Mods).',
            'Object editor (move, add, delete characters, enemies and platforms in any level), map editor (section 6).',
            'Plugin DLLs with a C API, a script disassembler and assembler, archive tools.',
        ]),
    ]
    for name, items in areas:
        rows = [[name, '']]
        block = [P(name, 'h2')]
        for it in items:
            block.append(P('&bull; ' + it, 'p'))
        s.append(KeepTogether(block))

    # ---------------------------------------------------------------- 6
    s.append(P('6. Maps: test map, debug box, map editor', 'h1'))
    s.append(P('Test map and debug box', 'h2'))
    s.append(P("The developers' test map (the <i>gym</i>: flat grass and blocks marked in feet) is in the book menu (Options > "
               'Expanded Edition > PLAY TEST MAP) and F1 > Gameplay. The <b>debug box</b> next to it (PLAY DEBUG BOX) is a small '
               'closed room of plain blocks that loads in seconds and runs fast: steps of 8 to 48 inches, ramps of 15, 30 and 45 '
               'degrees, ledges, pillars, a climbable crystal wall. It is the place to try moves and settings.'))
    s.append(pic('debugbox.jpg', W * 0.55, 'The debug box.'))
    s.append(P('The map editor', 'h2'))
    s.append(P('<b>F1 > Maps</b> in the game and the launcher\'s <b>Maps and levels</b> tab (New maps) are the same editor. It edits the new-map slots '
               '<b>u01</b> to <b>u08</b> and the debug box. A map is a set of blocks and ramps, lights and a start point, seen from the '
               'top, the front or the side:'))
    s.append(table([
        ['To', 'Do'],
        ['Add a block, ramp or light', 'Add: Box, Ramp, Light (in the game: tick "Next to Harry" to put it beside him).'],
        ['Move', 'Drag it (it snaps to the grid); arrow keys nudge, Page Up / Down move along the view\'s depth.'],
        ['Resize', 'Drag the yellow squares, or type the corners in Selected > Min / Max.'],
        ['Change its look', 'Selected > Top and Sides and bottom: 49 materials (grass, dirt, rock walls, walkways, ice, the climbable crystal...).'],
        ['Make a ramp', 'Selected > the shape list: a ramp rising towards +x, -x, +y or -y.'],
        ['Undo / redo, duplicate, delete', 'Ctrl+Z / Ctrl+Y, Ctrl+D, Del.'],
        ['Pan and zoom', 'Right or middle mouse drag, mouse wheel; Fit frames the whole map.'],
        ['Start from something', 'New empty room, or Copy the debug box.'],
        ['See it in the game', 'Save and build (compiles it at once), then Play it / Reload (Reload keeps Harry where he stands).'],
    ], [42 * mm, W - 42 * mm]))
    s.append(Spacer(1, 6))
    s.append(pic('maps_game.jpg', W * 0.6, 'F1 > Maps: the debug box from the top, Harry\'s position in pink.'))
    s.append(P('Units are inches: Harry is about 66 tall and a jump clears about 40. Maps are saved as '
               '<b>Game\\mods\\maps\\&lt;map&gt;.map</b>, a format TrenchBroom also opens (Valve 220), so bigger maps can be made '
               'there. Characters, enemies and objects are placed with F1 > Objects and stay when the map is rebuilt. In the '
               'launcher a map is saved and checked; the game builds it when it starts.'))
    s.append(P('PTLE Map Editor (its own window)', 'h2'))
    s.append(P('<b>PTLE Map Editor.exe</b> (next to the launcher; the launcher\'s New maps tab opens it too) is the full editor, laid '
               'out like Valve\'s Hammer: a 3D view and the top, front and side views, a side panel (Properties, Materials, Entities, '
               'Problems, History, Map) and a status bar. It opens any Valve 220 or Standard .map (the game\'s slots are in File > '
               'Open a game map slot: every slot opens, an empty one as a new room that saves into it, the debug box from its '
               'built-in map) and saves the same format, so TrenchBroom and J.A.C.K. can share the files.'))
    s.append(pic('mapeditor.jpg', W, 'The Map Editor: a new block selected (red) in the four views.'))
    s.append(table([
        ['Tool / command', 'What it does'],
        ['Select (Shift+S)', 'Click picks (again on the same spot: the one under it), Ctrl adds, a box dragged in a 2D view takes what is '
                             'inside. Drag moves, the white squares resize, Shift+drag moves a copy, arrows nudge.'],
        ['Block (Shift+B)', 'Drag a rectangle in a 2D view: a box, ramp, cylinder, pyramid, stairs (solid steps of the given '
                            'height, climbing the chosen way) or arch (pieces and thickness) with the current materials; its '
                            'depth follows the selection or the last block.'],
        ['Vertices (Shift+V)', 'Drag a corner of the selected brushes in a 2D view (the corners stacked behind it go along); '
                               'each brush is rebuilt around its corners, so a box becomes a wedge or a slope.'],
        ['Entity (Shift+E)', 'Lights, the sun (light_environment) and the start point: click in a 2D view or on a surface in 3D.'],
        ['Clip (Shift+X)', 'Draw a line across the selection in a 2D view; Enter cuts, Tab keeps both sides, the front or the back.'],
        ['Faces (Shift+A)', 'Pick faces in the 3D view: material, shift, scale and rotation of the texture, align to the world.'],
        ['Carve, Hollow', 'Ctrl+Shift+C cuts the selection out of every brush it touches (doorways); Ctrl+H turns a block into a '
                          'room with walls of the given thickness.'],
        ['Rotate, flip, snap', 'Ctrl+R / Ctrl+Shift+R, Ctrl+L / Ctrl+I in the 2D view last used; Ctrl+B puts the selection on the grid. '
                               'Texture lock keeps textures where they were on the surface.'],
        ['Groups', 'Ctrl+G func_group, Ctrl+T func_detail, Ctrl+W back to the world; H hides, Shift+H hides the rest, U shows all.'],
        ['3D camera', 'Right drag looks, W A S D fly, Q / E down and up, Shift faster, the wheel moves along the view; the '
                      'keys keep flying while a mouse button is held.'],
        ['In the 3D view', 'Drag the selection over the floor (or in a wall\'s plane); fly with W A S D while dragging to carry '
                           'it along. Alt+click takes a face\'s material, Alt+right click puts the current one on a face.'],
        ['Transform (Ctrl+M)', 'Exact move, rotation about x, y and z, and scale in percent, about the selection\'s centre '
                               'or the origin.'],
        ['Select by', 'Edit > Select brushes with the current material, or every entity of the current class.'],
        ['Water (func_water)', 'Tools > Make water turns the selected brushes into the game\'s own water: a wave surface over '
                               'their top (hi-res water, ripples, the reflection) and water Harry swims in below it. File > New '
                               '(a room with a pond of water) is a ready one to try; tools\\mapc\\examples\\pond.map is the same.'],
        ['Sky', 'The Map tab picks the sky: the jungle\'s (most levels), El Dorado\'s, the Crash Site\'s, Ancient El Dorado\'s, '
                'b63\'s, the Sled Run\'s or none (black, for caves). The game copies it from that level when it starts.'],
        ['Textures (T)', 'The 3D view shows the game\'s own textures on your brushes and on a game level under the map, with '
                         'the level\'s baked light; T switches to flat colours.'],
        ['Game levels (Ctrl+Shift+L)', 'Any level of the game (story, unused, the Xbox prototype\'s) under the map, to scale '
                                       'and in place: its world in 3D, its outline in the 2D views, its objects as named '
                                       'dots. Build over it, or Start a new map over it (the start point goes where the '
                                       'level\'s is). The map remembers the level; the level is never written into it.'],
        ['Build into the level (Ctrl+F7)', 'Map > Build into <level>: your brushes, where they are, become part of that game '
                                           'level: drawn with its own textures and light, solid to Harry, saved as its edited '
                                           'copy (Game\\mods\\packs\\Edited <level>, which the game loads instead of its own; '
                                           'on and off in the launcher\'s Mods). The level\'s objects, scripts and story stay, '
                                           'with the level studio\'s object edits. Building again replaces the last build; Map > '
                                           'Remove the edited copy gives the game its own back. Materials the game makes '
                                           'see-through (foliage, vines) are drawn but not solid: the build says which. func_water '
                                           'brushes become the game\'s water; lights light the new faces; level exits and game '
                                           'objects go in too; other entities are listed as not taken. Map > Undo the last build '
                                           'puts back the copy from before it. Each '
                                           'build is read back as the game will before it is saved, so a broken one is never '
                                           'written.'],
        ['Level exits', 'Tools > Make level exit turns the selected brushes into a trigger_changelevel: walking into it '
                        'loads the map its "map" key names (a map of the same campaign by file name, a slot u01.., or a '
                        'game level such as a04), with Harry at the info_teleport_destination its "spawn" key names there '
                        '(none: the map\'s start). The Properties tab shows the keys with help. Exits work in campaigns, in '
                        'the slots and in builds into a game level.'],
        ['Every object of the game (Ctrl+Shift+O)', 'Tools > Game objects: any level of the game (story, unused, the Xbox '
                                              'prototype\'s) and every object in it (characters, enemies, platforms, triggers, '
                                              'cameras, effects, pickups, props). Place one in front of the camera or where it '
                                              'stands in its level, alone, with what it is linked to (the triggers and cameras '
                                              'that name it, what it names) or also with what stands near it (a crocodile\'s '
                                              'quicksand). The build brings everything they need and keeps their names, so '
                                              'their references and scripts hold.'],
        ['Game objects', 'Entity classes ptle_scorpion, ptle_shaman, ptle_vine, ptle_ladder, ptle_platform, ptle_mole, '
                         'ptle_save_point, ptle_croc_quicksand, ptle_treasure_idol and more (the Entity tool\'s class list) are the game\'s own objects, brought into '
                         'the built level with everything they need. Any object of any level is one too: a point entity '
                         'with a "template" key, level:object name ("a04:YoYoMonkey02", or "gym:EIGamePlatform#0" for the '
                         'first of a class).'],
        ['Check, build, run', 'Alt+P lists problems (broken brushes, unknown materials, a missing or buried start point...) with '
                              'Go to and Fix; F7 builds the world model as the game will; F9 puts the map in a slot and starts '
                              'the game in it.'],
    ], [38 * mm, W - 38 * mm]))
    s.append(Spacer(1, 6))
    s.append(P('Work is kept safe: a save writes a new file and then swaps it in (the old one stays as .bak), the map is saved '
               'to Game\\mods\\editor\\autosave every 3 minutes and when the window loses focus, the editor offers those '
               'autosaves if it did not close normally, it saves the map before closing on an error, asks before unsaved '
               'work is dropped, and notices when another program changes the open file. A damaged file still opens: broken '
               'brushes are left out and listed under Problems. The log is Game\\mods\\editor\\editor.log. F1 lists every key.'))
    s.append(pic('mapeditor_level.jpg', W, 'Altar of Huitaca under a new map, seen in from outside; the 2D views show its outline and objects.'))
    s.append(P('Campaigns', 'h2'))
    s.append(P('A campaign is your own maps played one after the other, linked by level exits. It is a folder, '
               '<b>Game\\mods\\campaigns\\&lt;name&gt;</b>, with its .map files and campaign.ini ([Campaign] Title, '
               'Description, Start = the map it starts in, Maps = the order). The launcher\'s <b>Maps and levels &gt; '
               'Campaigns</b> tab lists them and checks each: every exit must go to a map that exists and to an arrival '
               'point that exists there, each map needs a start point, at most 16 maps; maps no exit reaches are noted. '
               '<b>New campaign</b> makes one to start from: two rooms, each with a gate that leads to the other. <b>Edit in '
               'the Map Editor</b> opens a map of it. <b>Play</b> builds every map into the levels camp01..camp16 (the mod pack '
               '"Campaign": your map slots are never touched; only one campaign is in it at a time) and starts the game in the '
               'first; <b>Stop playing it</b> takes the pack out. Saving progress in a campaign is not meant to work.'))
    s.append(P('Other maps', 'h2'))
    s.append(P('F1 > Gameplay > Maps loads any level of the game by name, the 39 levels no script loads (development versions, the developers\' own test levels '
               'and cut areas) and, once imported, the Xbox prototype\'s versions of the levels. Progress is not meant to be saved '
               'in those. A level that crashes can be <b>repaired and loaded</b>: the game notes the object it crashed in, leaves '
               'it out and starts itself again straight into the level, until the level loads and stays up a minute (at most 12 '
               'tries). What was left out is listed there, with Put them back; the notes are in Game\\mods\\repair.'))
    s.append(P('The level studio', 'h2'))
    s.append(P('The launcher\'s <b>Maps and levels</b> tab (Levels of the game) opens any level: the 51 of the story, the 39 unused ones and the Xbox '
               'prototype\'s 70. The level is shown in 3D with its objects as coloured markers (characters red, platforms blue, '
               'lights yellow, effects and scenery green, logic and pickups purple, cameras grey). Changes are saved to a copy, '
               '<b>Game\\mods\\packs\\Edited &lt;level&gt;</b> (on and off in Mods like any pack; for a prototype level '
               'mods\\ports\\proto\\&lt;hash&gt;-edit), and the game loads the copy instead of its own level. The game\'s '
               'files are never written; Back to the game\'s own deletes the copy.'))
    s.append(table([
        ['Tab', 'What it does'],
        ['3D view and objects', 'Drag to turn, right drag to pan, wheel to zoom. Click a marker or a name in the list to pick it; '
                                'Ctrl+drag moves it, or type its position. Duplicate, Remove.'],
        ['Add objects', 'Pick any level (story, unused, prototype) and add its objects, lights included, at the centre of the '
                        'view. Each comes with the resources it needs from its level: model, animations, scripts, sounds.'],
        ['Scripts', 'The level\'s scripts (doors, cutscenes, triggers...) as the game\'s commands, editable; Apply puts them '
                    'back together. Calls name the game\'s 1043 functions.'],
        ['Check and repair', 'What would keep the level from playing right: kinds of objects the game skips, resources the '
                             'objects need that the level lacks (brought in from the game\'s files), no start point, what the '
                             'in-game repair left out. Repair in the game runs the repair described above.'],
    ], [36 * mm, W - 36 * mm]))
    s.append(Spacer(1, 6))
    s.append(pic('levels_studio.jpg', W * 0.6, 'Launcher > Levels: Altar of Huitaca with a spider picked.'))
    s.append(P('Play it starts the game straight in the level (once; F1 > Gameplay > Testing <i>Start the game in the debug box</i> '
               'does it every time, for testing). F1 > Gameplay > Testing also has <b>Test mode</b>: while it is on, the heavy '
               'graphics additions (ambient occlusion, post effects, anti-aliasing, torch light, water, draw distance, body '
               'physics) are off except the ones ticked to keep, for a faster game while one thing is tested; your own settings '
               'are kept and come back when it is turned off. <b>Debug mode</b> next to it switches developer views: the world '
               'plain grey (textures off, light kept: the ambient occlusion and torch light show plainly), the ambient '
               'occlusion alone or on the grey world, the depth the occlusion reads as stripes, and wireframe. <b>Probe the AO</b>, '
               '<b>Camera probe log</b>, <b>Sling walk probe log</b> and <b>Probe the water</b> write what the ambient occlusion '
               'pass, the follow camera, the sling walk and the water did to ptlefix.log (the AO and water probes also write '
               'pictures next to it, ptlefix_probe_*.bmp): turn them on, reproduce a problem, and send the log.'))

    # ---------------------------------------------------------------- 7
    s.append(P('7. The other versions: Wii and Xbox prototype', 'h1'))
    s.append(P('Two other versions of the game hold things the PC version lacks. The launcher reads them from your own copies '
               '(Mods > From the Wii version / From the Xbox prototype); nothing of them ships with the mod.'))
    s.append(table([
        ['Version', 'What the launcher takes from it'],
        ['Pitfall: The Big Adventure (Wii, 2008), the disc image as Dolphin keeps it (.rvz)',
         'The 68 music tracks at 48 kHz with full treble, the Native Jungle gate fix, 5 larger textures.'],
        ['The Xbox prototype of November 16, 2003 (proto.zip as it is)',
         '7 textures at twice the size, the "Pitfall Harry" title screen and intro (F1 > System), and with <i>Import its '
         'levels</i> its 70 levels.'],
    ], [62 * mm, W - 62 * mm]))
    s.append(Spacer(1, 6))
    s.append(P('Prototype levels', 'h2'))
    s.append(P('F1 > Gameplay > Maps > <b>Load prototype version</b> plays a level as it was a year before release, in place of '
               'the PC\'s until another level loads. 65 of the 90 levels differ; some a lot. Some may be unfinished or crash: save '
               'first, and don\'t save while in one.'))
    s.append(pic('prototype_m01.jpg', W, 'Hidden Temple: the PC version (left) and the November 2003 prototype (right).'))

    # ---------------------------------------------------------------- 8
    s.append(P('8. Mods, upscaled sounds and textures', 'h1'))
    s.append(P('Everything that changes the game\'s data lives in <b>Game\\mods</b> (and replacement textures in '
               '<b>Game\\textures\\replace</b>); one switch (System > Load mods) turns it all off to play the original game.'))
    s.append(table([
        ['Kind', 'Where', 'How'],
        ['Mod packs', 'Game\\mods\\packs\\&lt;pack&gt;', 'Switched on and off, and ordered, in the launcher\'s Mods tab.'],
        ['Textures', 'textures\\replace, or a pack\'s textures', 'DDS or PNG at any resolution, named as the export names them.'],
        ['Sound effects and voices', 'mods\\sounds, or a pack\'s sounds', 'WAV at any rate: played in place of the original by the mod\'s mixer.'],
        ['Music', 'a pack\'s music', 'WAV, named as the export names them.'],
        ['Maps', 'mods\\maps, mods\\res', 'The map editor and the object editor write there.'],
        ['Plugins', 'mods\\plugins', 'DLLs with the C API of the SDK.'],
    ], [32 * mm, 50 * mm, W - 82 * mm]))
    s.append(Spacer(1, 6))
    s.append(P('Upscaling the audio or the textures', 'h2'))
    s.append(P('Launcher > Mods > <b>Export</b> writes the game\'s music, movies, sounds (sorted into voice and effects, each '
               'sound once), textures and models to <b>Game\\export</b>. Upscale them with any tool, keep the file names (the '
               'export puts each sound\'s ID at the end of its name), and drop the folder on the launcher (or Mods > Import): '
               'they go into a pack. Sounds that the game ships twice get the upscale of the one exported.'))

    # ---------------------------------------------------------------- 9
    s.append(P('9. Making an installer of your game', 'h1'))
    s.append(P('Launcher > <b>Installer</b> turns the game as you keep it into an installer: for safekeeping, or to set it up on '
               'another PC exactly as it is. Four steps:'))
    s.append(table([
        ['Step', ''],
        ['1. What goes in', 'The launcher looks through the game folder and sorts it: the game, the upscaled voices and sound '
                            'effects (a part of its own in the installer), the files beside the Game folder, and what to leave '
                            'out: exports, logs and debug dumps, caches, backup copies. Each with its size.'],
        ['2. Other versions', 'The Wii disc image and the Xbox prototype\'s zip, archived as they are in the install\'s Archive folder.'],
        ['3. Look', 'The title, the folder it suggests, and the banner: the game\'s own (from the original Start.exe) or a picture of '
                    'yours. Setup.exe gets the game\'s icon. This manual goes in when it is in the Game folder.'],
        ['4. Build', 'Where to write it. The result is <b>Setup.exe</b> and a <b>payload</b> folder: copy them together.'],
    ], [32 * mm, W - 32 * mm]))
    s.append(Spacer(1, 6))
    s.append(pic('installer_tab.jpg', W * 0.6, 'Step 1: what goes in, sorted and sized.'))
    s.append(P('Only the Game folder is needed to play: the game reads everything from there and needs nothing from the '
               'registry beyond its settings, which the launcher writes. The installer\'s archives are standard zip files '
               '(Zstandard-compressed, which 7-Zip and WinZip read), so their content can be checked or taken out without it.'))

    # ---------------------------------------------------------------- 10
    s.append(P('10. Files, settings and troubleshooting', 'h1'))
    s.append(table([
        ['File', 'What it is'],
        ['Game\\dinput8.dll', 'The Expanded Edition. Remove it (or rename it) to play the untouched game.'],
        ['Game\\ptlefix.ini', 'Every setting, with an explanation above each. Delete it to go back to the defaults.'],
        ['Game\\PTLE Launcher.exe', 'The launcher. Start.exe, the original, is not needed.'],
        ['Game\\ptlefix.log', 'What the mod did this session: send it with any problem.'],
        ['Game\\ptlefix_trace.log', 'The diagnostic trace (System > Diagnostic trace): frame rate, Harry\'s states, loads.'],
        ['Game\\screenshots', 'F12 screenshots.'],
        ['Game\\mods', 'Mods, packs, maps, imported content.'],
    ], [45 * mm, W - 45 * mm]))
    s.append(Spacer(1, 6))
    s.append(table([
        ['If', 'Then'],
        ['The game does not start or crashes at once', 'Renderer: switch between Direct3D 9 and Vulkan (DXVK). Check ptlefix.log.'],
        ['It runs slowly', 'Lower ambient occlusion, MSAA and the water reflection resolution; try the Vulkan renderer.'],
        ['A key does nothing', 'Controls: check it is not bound twice; Revert to Defaults restores the Modern preset.'],
        ['Something looks or sounds wrong after a mod', 'System > Load mods off: if that fixes it, switch packs off one by one (launcher > Mods).'],
        ['The game crashed', 'ptlefix.log ends with CRASH lines: they say where. Keep the log for a report.'],
    ], [55 * mm, W - 55 * mm]))
    s.append(Spacer(1, 10))
    s.append(P('Credits', 'h2'))
    s.append(P('Pitfall: The Lost Expedition (2004): Activision, Edge of Reality; PC port: Beenox / Aspyr Media. The Expanded '
               'Edition uses Dear ImGui (MIT), DXVK (zlib), Zstandard (BSD), SMAA (MIT), stb (public domain) and the Patrick Hand '
               'font (SIL OFL). Unofficial and not for sale.', 'small'))
    doc.build(s)
    print('->', OUT)


if __name__ == '__main__':
    build()
