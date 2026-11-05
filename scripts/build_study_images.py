"""build_study_images.py -- genera le immagini guida del questionario, una per task.

Come il form (scripts/build_user_study_form.gs) e la tabella del corpus, le immagini si
RIGENERANO, non si ritoccano a mano: si cambia uno screenshot o una coordinata qui e si riesegue.

    python scripts/build_study_images.py

Ingresso:  data/user_study/screenshots/*.png  (catture del pacchetto Shipping, 2 ott 2026, 2557x1437)
Uscita:    data/user_study/form_images/task{0..4}.png  -> si caricano su Drive e l'ID va in IMAGES
           dentro build_user_study_form.gs.

Due regole di leggibilita', perche' Google Forms mostra un'immagine a ~740 px di larghezza e non la
ingrandisce al click: le uscite sono larghe 1600 px, e nessun testo scende sotto i 34 px (~16 px a
schermo). Quindi pochi marcatori numerati sull'immagine e una legenda accanto, invece di didascalie
sparse sopra lo screenshot.

Quattro interventi sui pixel, dichiarati perche' un'immagine guida non deve contraddire l'istruzione:
  - task1: tolti nome e ottimizzazione della corsa nel pannello "Data Simulation" (la cattura viene da
    una corsa "Test 1" con Frustum, il Task 1 e' una baseline senza card);
  - task0: tolto "| Frustum Culling |" dalla finestra di Start Simulation (non e' nello studio);
  - task2: tolta la riga "Not measured on Point cloud yet -- unrealvis.Ablation fills this cell"
    dalle card. Era un difetto del pacchetto (la matrice non c'era, chiuso il 2 ott copiando
    data/numbers nel pacchetto): nel pacchetto spedito le card mostrano le misure;
  - task2: il ritaglio esclude la card Frustum Culling, che non e' nello studio.
"""
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / 'data' / 'user_study' / 'screenshots'
OUT = ROOT / 'data' / 'user_study' / 'form_images'

# Deve restare uguale a CLIMB_SECONDS in build_user_study_form.gs: compare nella didascalia del Task 1.
CLIMB_SECONDS = 15

# Le coordinate qui sotto sono nello spazio 2000x1124 in cui gli screenshot sono stati letti;
# K le riporta ai pixel veri (2557 di larghezza).
K = 2557 / 2000
W = 1600
ACC = (255, 59, 48)
INK = (255, 255, 255)
PANEL = (28, 28, 34)
FB = 'C:/Windows/Fonts/arialbd.ttf'
FR = 'C:/Windows/Fonts/arial.ttf'


def font(size, bold=True):
    return ImageFont.truetype(FB if bold else FR, size)


def load(name):
    return Image.open(SRC / name).convert('RGB')


def mask(im, rect, sample):
    """Copre rect (coordinate 2000-spazio) col colore del pixel sample."""
    r = [int(round(v * K)) for v in rect]
    c = im.getpixel((int(sample[0] * K), int(sample[1] * K)))
    ImageDraw.Draw(im).rectangle(r, fill=c)


class Panel:
    """Un ritaglio (coordinate 2000-spazio) scalato a una larghezza data, con la mappa per annotarlo."""

    def __init__(self, im, crop, width):
        x0, y0, x1, y1 = [int(round(v * K)) for v in crop]
        self.c = crop
        self.im = im.crop((x0, y0, x1, y1))
        self.s = width / self.im.width
        self.im = self.im.resize((width, int(round(self.im.height * self.s))), Image.LANCZOS)
        self.d = ImageDraw.Draw(self.im)

    def p(self, x, y):
        return ((x - self.c[0]) * K * self.s, (y - self.c[1]) * K * self.s)

    def box(self, rect, width=7):
        a, b = self.p(rect[0], rect[1]), self.p(rect[2], rect[3])
        self.d.rounded_rectangle([a[0] - 6, a[1] - 6, b[0] + 6, b[1] + 6], radius=12, outline=ACC, width=width)

    def marker(self, x, y, n, r=26):
        cx, cy = self.p(x, y)
        self.d.ellipse([cx - r, cy - r, cx + r, cy + r], fill=ACC, outline=INK, width=4)
        self.d.text((cx, cy), str(n), font=font(34), fill=INK, anchor='mm')


def banner(text, width=W, size=38):
    f = font(size)
    lines = wrap(text, f, width - 60)
    h = 30 + len(lines) * int(size * 1.3)
    im = Image.new('RGB', (width, h), PANEL)
    d = ImageDraw.Draw(im)
    for i, line in enumerate(lines):
        d.text((30, 15 + i * int(size * 1.3)), line, font=f, fill=INK)
    return im


def legend(items, width, height, size=34):
    """Colonna di voci numerate: ogni voce e' (numero, testo)."""
    im = Image.new('RGB', (width, height), PANEL)
    d = ImageDraw.Draw(im)
    f = font(size, bold=False)
    y = 30
    for n, text in items:
        r = 24
        d.ellipse([30 - 0, y, 30 + 2 * r, y + 2 * r], fill=ACC, outline=INK, width=3)
        d.text((30 + r, y + r), str(n), font=font(30), fill=INK, anchor='mm')
        lines = wrap(text, f, width - 110)
        for i, line in enumerate(lines):
            d.text((100, y + 4 + i * int(size * 1.25)), line, font=f, fill=INK)
        y += max(2 * r, len(lines) * int(size * 1.25)) + 28
    return im


def wrap(text, f, maxw):
    words, lines, cur = text.split(), [], ''
    for w in words:
        t = (cur + ' ' + w).strip()
        if f.getlength(t) <= maxw:
            cur = t
        else:
            lines.append(cur)
            cur = w
    if cur:
        lines.append(cur)
    return lines


def vstack(parts, gap=0):
    w = max(p.width for p in parts)
    h = sum(p.height for p in parts) + gap * (len(parts) - 1)
    im = Image.new('RGB', (w, h), PANEL)
    y = 0
    for p in parts:
        im.paste(p, (0, y))
        y += p.height + gap
    return im


def hstack(parts):
    h = max(p.height for p in parts)
    im = Image.new('RGB', (sum(p.width for p in parts), h), PANEL)
    x = 0
    for p in parts:
        im.paste(p, (x, 0))
        x += p.width
    return im


def save(im, name):
    OUT.mkdir(parents=True, exist_ok=True)
    im.save(OUT / name, optimize=True)
    print(f'{name}: {im.width}x{im.height}')


# --- Task 0: main view e finestra di Start Simulation, in un'immagine sola ------------------------
def task0():
    main = Panel(load('01_main_view.png'), (0, 0, 2000, 1124), W)
    dlg_src = load('02_start_dialog.png')
    mask(dlg_src, (880, 436, 1120, 457), (870, 446))   # "| Frustum Culling |": non e' nello studio
    dlg = Panel(dlg_src, (636, 347, 1366, 779), 640)
    dlg.box((651, 506, 1350, 563), width=5)
    dlg.box((918, 735, 995, 763), width=5)
    dlg.marker(1320, 487, 3, r=22)
    main.im.paste(dlg.im, (int(main.im.width - dlg.im.width - 40), 150))
    main.d = ImageDraw.Draw(main.im)
    main.box((18, 497, 250, 545))
    main.marker(290, 521, 1)
    main.box((18, 414, 250, 462))
    main.marker(290, 438, 2)
    main.box((18, 581, 250, 712))
    main.marker(290, 646, 4)
    side = legend([
        (1, 'Select Optimization: choose the optimisations for the next run (or none), then Save.'),
        (2, 'Start Simulation: opens the window on the right.'),
        (3, 'Type the run name exactly as the task says, then Start.'),
        (4, 'Analyze Performance and Compare Charts: used in Task 4.'),
    ], W, 330)
    save(vstack([banner('The main view. The domain (Point Cloud) is chosen once, when UnrealVis starts.'), main.im, side]), 'task0.png')


# --- Task 1: le due pose del percorso, strada e dall'alto -----------------------------------------
def task1():
    street_src, above_src = load('03_run_street.png'), load('04_run_above.png')
    for im in (street_src, above_src):
        mask(im, (1745, 404, 1958, 446), (1600, 455))
    street = Panel(street_src, (0, 0, 2000, 1124), W)
    street.box((47, 32, 515, 220))
    street.marker(545, 60, 1)
    street.box((1620, 142, 1884, 170))
    street.marker(1585, 140, 2)
    street.box((1550, 180, 1955, 360), width=5)
    street.marker(1520, 300, 3)
    above = Panel(above_src, (0, 0, 2000, 1124), W)
    above.box((47, 32, 515, 220))
    above.marker(545, 60, 1)
    side = legend([
        (1, 'FPS of the last seconds: this is where you read it. Higher is faster.'),
        (2, 'Select Dataset to Spawn: loads the LiDAR tile. The camera opens at street level.'),
        (3, 'Controls. Do not use the mouse wheel: it changes the flying speed.'),
    ], W, 300)
    save(vstack([
        banner('Start of the run: street level. Do not move; wait for the FPS to settle, press P, read it.'),
        street.im,
        banner(f'After {CLIMB_SECONDS} s of Space, mouse down until the view stops turning: the whole tile is on screen.'),
        above.im,
        side,
    ]), 'task1.png')


# --- Task 2 e Task 4: il catalogo, con la card del task evidenziata -------------------------------
def catalogue(card_rect, markers, title, items, name):
    src = load('07_catalogue.png')
    for rect in ((330, 326, 508, 353), (737, 326, 913, 353), (330, 587, 508, 614), (737, 587, 913, 614)):
        mask(src, rect, (rect[0] - 6, rect[1] + 12))
    cat = Panel(src, (100, 170, 930, 695), W)
    cat.box(card_rect, width=9)
    for n, (x, y) in enumerate(markers, start=1):
        cat.marker(x, y, n)
    save(vstack([banner(title), cat.im, legend(items, W, 240)]), name)


def task2():
    catalogue((122, 180, 512, 424), [(480, 250), (395, 407)], 'Task 2: Select Optimization, Level Of Detail (LOD) only.',
              [(1, 'Read the card before you select it: what it does, how much it is expected to pay, and when.'),
               (2, 'Select it, make sure nothing else is selected, then press Save (bottom right of the window).')],
              'task2.png')


# --- Task 3: la banda a due manici, ingrandita ----------------------------------------------------
def task3():
    band = Panel(load('03_run_street.png'), (40, 25, 525, 350), 1000)
    band.box((47, 32, 515, 220), width=6)
    band.marker(500, 45, 1, r=24)
    band.marker(68, 255, 2, r=24)
    band.marker(494, 255, 3, r=24)
    band.marker(500, 320, 4, r=24)
    side = legend([
        (1, 'FPS: read it after each change, once it settles.'),
        (2, 'Lower handle.'),
        (3, 'Upper handle. Keep it at the end for the highest tenth.'),
        (4, 'Clear band: every point comes back.'),
    ], W - band.im.width, band.im.height, size=32)
    save(vstack([banner('Task 3: the two-way band. Drag the handles; the camera does not move.'), hstack([band.im, side])]), 'task3.png')


# --- Task 4: Compare Charts sopra, Analyze Performance sotto --------------------------------------
def task4():
    cmp_ = Panel(load('06_compare.png'), (0, 60, 2000, 1110), W)
    cmp_.box((217, 772, 373, 810), width=5)
    cmp_.box((1695, 772, 1851, 810), width=5)
    cmp_.marker(122, 791, 1)
    cmp_.marker(1878, 791, 1)
    cmp_.box((542, 772, 924, 810), width=5)
    cmp_.box((1078, 772, 1460, 810), width=5)
    cmp_.marker(515, 791, 2)
    cmp_.marker(1487, 791, 2)
    cmp_.box((630, 727, 1365, 745), width=5)
    cmp_.marker(600, 736, 3)
    ana = Panel(load('05_analyze.png'), (270, 60, 895, 720), 760)
    ana.box((300, 378, 535, 402), width=5)
    ana.marker(300, 360, 4, r=22)
    ana.box((546, 378, 795, 402), width=5)
    ana.marker(670, 360, 5, r=22)
    ana.box((803, 378, 835, 402), width=5)
    ana.marker(860, 360, 6, r=22)
    side = legend([
        (1, 'Metric: set the SAME metric on both sides, first.'),
        (2, 'Then choose the two runs. To change metric, choose it and select the runs again.'),
        (3, 'Explore: drag along the run.'),
        (4, 'Analyze Performance: type 60 in Insert Threshold, then Apply.'),
        (5, 'Metric of this run.'),
        (6, 'Cloud button: saves the data of this run.'),
    ], W - ana.im.width, ana.im.height, size=32)
    save(vstack([banner('Task 4: Compare Charts (top) and Analyze Performance (bottom).'), cmp_.im, hstack([ana.im, side])]), 'task4.png')


if __name__ == '__main__':
    for build in (task0, task1, task2, task3, task4):
        build()
