"""Likert responses of the formative study: emit the TikZ figure fig:studylikert from the form export.

WHY THIS EXISTS. Section 5.5 reports how many participants agreed with each positive statement and
disagreed with the inverted one. A figure makes that pattern readable at a glance, and the inverted
statement is the one bar weighted on the disagreement side: it is the participants' own report that the
questions of T4 needed the charts.

INPUT. The CSV exported from the Google Form of the 2026 study ("UnrealVis Evaluation - New
(Risposte)"). It stays OUT of git, because it carries age range, gender and position. Pass its path:

    python -I scripts/fig_study_likert.py <path/to/responses.csv>

Statements are found by a substring of their form header, which must match exactly one column, and
every answer must be one of the four scale labels: anything else stops the script. The figure
therefore regenerates when a participant is added. Never edit the .tex by hand.

OUTPUT. paper/new/figs/fig_likert_study.tex, a tikzpicture drawn at the CGF column width (84 mm) in
the sans face of the paper (phv) at 7 pt, so it is included without \resizebox.

COLOURS. Diverging blue <-> red with no midpoint, because the scale has no neutral option. The blue
arm is steps 300 and 550 of the dataviz reference ramp; the red arm has the same OKLCH lightness
(0.717 and 0.480) and chroma at the hue of the reference red, so the two sides weigh the same. The
light steps clear 2.5:1 on white, above the 2:1 floor of an ordinal scale. Left of zero is always
disagreement, so polarity survives a greyscale print.
"""
import argparse
import csv
import sys
from pathlib import Path

SCALE = ['Strongly Disagree', 'Disagree', 'Agree', 'Strongly Agree']
LEGEND = ['Strongly disagree', 'Disagree', 'Agree', 'Strongly agree']
COLOURS = {  # TikZ name, hex
    'Strongly Disagree': ('lkSD', '9E3432'),
    'Disagree': ('lkD', 'E4857E'),
    'Agree': ('lkA', '6DA7EC'),
    'Strongly Agree': ('lkSA', '1C5CAB'),
}
INK = {'lkInk': '0B0B0B', 'lkInkTwo': '52514E', 'lkMuted': '898781', 'lkGrid': 'E1E0D9', 'lkBase': 'C3C2B7'}

# (task, label in the figure, unique substring of the form header, inverted)
ITEMS = [
    ('T1', 'Readout told which view costs more', 'From the panel alone, I could tell which of the two views', False),
    ('T1', 'Navigation and controls', 'Overall, I liked the simulation environment', False),
    ('T2', 'Card explained LOD before use', 'The card helped me understand what Level Of Detail does', False),
    ('T2', 'Optimization menu', 'Overall, I liked the optimization menu', False),
    ('T3', 'Whisker kept what I needed, for less', 'The band let me keep the part of the data I needed', False),
    ('T4', 'Charts told which run was better', 'The charts told me which run was better', False),
    ('T4', 'Could answer without the charts', 'I could have answered these questions without the charts', True),
    ('T4', 'Compare Charts', 'Overall, I liked the Compare Charts menu', False),
    ('T4', 'Analyze Performance', 'Overall, I liked the Analyze Performance menu', False),
]

# Geometry, in mm. x = 0 is the zero line of the bars; rows go downwards from y = 0.
WIDTH = 83.0         # whole figure, inside the 84.6 mm CGF column
HALF = 19.0          # half-width of the bar area: full agreement of every participant reaches it
LABEL_END = -HALF - 1.8
TAG_X = HALF - WIDTH
PITCH = 3.9          # row pitch
BAR = 2.8            # bar thickness
GROUP_GAP = 1.4      # extra space between tasks
SEG_GAP = 0.30       # surface gap between touching segments (~0.85 pt)
ZERO_GAP = 0.25      # half gap around the zero line
RADIUS = 0.388       # rounded data-end (1.1 pt), square at the zero line


def read_counts(path):
    with open(path, encoding='utf-8-sig', newline='') as f:
        rows = list(csv.reader(f))
    header, data = rows[0], [r for r in rows[1:] if any(c.strip() for c in r)]
    counts = []
    for task, label, key, inverted in ITEMS:
        cols = [i for i, h in enumerate(header) if key in h]
        if len(cols) != 1:
            sys.exit(f'header "{key}" matches {len(cols)} columns, expected 1')
        c = {s: 0 for s in SCALE}
        for r in data:
            answer = r[cols[0]].strip()
            if answer not in c:
                sys.exit(f'unexpected answer "{answer}" for "{key}"')
            c[answer] += 1
        counts.append(c)
    return len(data), counts


def segments(c, unit):
    """Yield (colour, x0, x1, outer) for the bars of one row; outer marks the rounded data-end."""
    left = [(s, c[s]) for s in ('Disagree', 'Strongly Disagree') if c[s]]
    right = [(s, c[s]) for s in ('Agree', 'Strongly Agree') if c[s]]
    for side, parts in ((-1, left), (1, right)):
        pos = 0
        for k, (s, n) in enumerate(parts):
            inner = ZERO_GAP if pos == 0 else pos * unit + SEG_GAP / 2
            pos += n
            outer = pos * unit - (SEG_GAP / 2 if k < len(parts) - 1 else 0)
            yield COLOURS[s][0], side * inner, side * outer, k == len(parts) - 1


def emit(n, counts):
    unit = HALF / n
    ys, y, prev = [], 0.0, None
    for task, *_ in ITEMS:
        if prev is not None:
            y -= PITCH + (GROUP_GAP if task != prev else 0)
        ys.append(y)
        prev = task
    top, bottom = ys[0] + PITCH / 2, ys[-1] - PITCH / 2
    out = [
        '%% fig_likert_study.tex -- Likert responses of the formative study (fig:studylikert)',
        '%% GENERATED by scripts/fig_study_likert.py from the form export: do not edit by hand.',
        f'%% N = {n} participants. Counts per statement, SD D A SA:',
    ]
    for (task, label, *_), c in zip(ITEMS, counts):
        out.append(f'%%   {task} {label}: ' + ' '.join(str(c[s]) for s in SCALE))
    out.append(r'\begin{tikzpicture}[x=1mm, y=1mm, font=\sffamily\fontsize{7}{8.4}\selectfont]')
    for name, hx in [v for v in COLOURS.values()] + list(INK.items()):
        out.append(rf'\definecolor{{{name}}}{{HTML}}{{{hx}}}')
    # gridlines and the zero line, behind the bars
    for k in range(-n, n + 1):
        if k:
            out.append(rf'\draw[lkGrid, line width=0.3pt] ({k * unit:.3f},{top:.3f}) -- ({k * unit:.3f},{bottom:.3f});')
    out.append(rf'\draw[lkBase, line width=0.4pt] (0,{top + 0.6:.3f}) -- (0,{bottom - 0.6:.3f});')
    # bars
    for (task, label, key, inverted), c, yc in zip(ITEMS, counts, ys):
        y0, y1 = yc - BAR / 2, yc + BAR / 2
        for colour, x0, x1, outer in segments(c, unit):
            if outer:
                # one path, rounded at the outer end only: no overlapping fills, so no seam
                s = 1 if x1 > x0 else -1
                xr = x1 - s * RADIUS
                a0, a1, a2 = (-90, 0, 90) if s > 0 else (270, 180, 90)
                out.append(rf'\fill[{colour}] ({x0:.3f},{y0:.3f}) -- ({xr:.3f},{y0:.3f}) '
                           rf'arc[start angle={a0}, end angle={a1}, radius={RADIUS}mm] -- ({x1:.3f},{y1 - RADIUS:.3f}) '
                           rf'arc[start angle={a1}, end angle={a2}, radius={RADIUS}mm] -- ({x0:.3f},{y1:.3f}) -- cycle;')
            else:
                out.append(rf'\fill[{colour}] ({x0:.3f},{y0:.3f}) rectangle ({x1:.3f},{y1:.3f});')
        text = label + (r'\textsuperscript{*}' if inverted else '')
        out.append(rf'\node[anchor=east, inner sep=0pt, text=lkInk] at ({LABEL_END:.3f},{yc:.3f}) {{{text}}};')
    # task tags, centred on their rows
    for task in dict.fromkeys(t for t, *_ in ITEMS):
        rows = [yc for (t, *_), yc in zip(ITEMS, ys) if t == task]
        out.append(rf'\node[anchor=west, inner sep=0pt, text=lkInkTwo, font=\sffamily\bfseries\fontsize{{7}}{{8.4}}\selectfont] '
                   rf'at ({TAG_X:.3f},{sum(rows) / len(rows):.3f}) {{{task}}};')
    # axis: participants on each side of zero
    ytick = bottom - 2.0
    for k in range(-n, n + 1):
        out.append(rf'\node[anchor=base, inner sep=0pt, text=lkMuted] at ({k * unit:.3f},{ytick:.3f}) {{{abs(k)}}};')
    out.append(rf'\node[anchor=base, inner sep=0pt, text=lkInkTwo] at (0,{ytick - 3.2:.3f}) {{Participants}};')
    # legend, centred on the figure, in the left-to-right order of the bars
    swatch = lambda s: rf'\textcolor{{{COLOURS[s][0]}}}{{\rule[-0.15mm]{{2.6mm}}{{2.0mm}}}}\hspace{{0.8mm}}'
    legend = r'\quad '.join(swatch(s) + name for s, name in zip(SCALE, LEGEND))
    out.append(rf'\node[anchor=base, inner sep=0pt, text=lkInkTwo] at ({(TAG_X + HALF) / 2:.3f},{top + 2.4:.3f}) {{{legend}}};')
    out.append(r'\end{tikzpicture}')
    return '\n'.join(out) + '\n'


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('csv', type=Path)
    ap.add_argument('--out', type=Path,
                    default=Path(__file__).resolve().parent.parent / 'paper/new/figs/fig_likert_study.tex')
    a = ap.parse_args()
    n, counts = read_counts(a.csv)
    a.out.write_text(emit(n, counts), encoding='utf-8')
    print(f'{a.out}: N = {n}')
    for (task, label, *_), c in zip(ITEMS, counts):
        print(f'  {task} {label:<38} ' + '  '.join(f'{s}={c[s]}' for s in SCALE))


if __name__ == '__main__':
    main()
