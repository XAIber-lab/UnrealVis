"""Every number Section 5.5 quotes, recomputed from the form export of the 2026 formative study.

WHY THIS EXISTS. The section, Table 4 (tab:study) and the Discussion quote per-participant factors,
ranges across participants, counts of answers and SUS scores. They were first computed by hand from
three responses; when a participant is added the same numbers must come out of the same arithmetic,
on any PC. Run it, then update the sentences listed in USER_STUDY_2026.md section 11.

    python -I scripts/study_summary.py <path/to/responses.csv>

The CSV is the Google Form export ("UnrealVis Evaluation - New (Risposte)"). It stays OUT of git
because it carries age range, gender and position.

WHAT IS COMPUTED, AND HOW.
- Frame-time factors are ratios of the frame rates read on screen, within one participant:
  LOD street = T2 street / T1 street, LOD overview = T2 above / T1 above,
  whisker high = T3 highest tenth / T3 all points, whisker low = T3 lowest tenth / T3 all points,
  view cost (T1) = T1 street / T1 above.
- Answers are checked against the key of USER_STUDY_2026.md section 6. The 60 FPS threshold item is
  machine-dependent, so its key is recomputed from the participant's own readings.
- SUS: odd items score-1, even items 5-score, sum x 2.5; the Lewis-Sauro subscales are printed too
  (usable = eight items, learnable = items 4 and 10).
Readings are free text ("54.8 / 5.9", "61,2 / 38,2", "1,77ms / 0.78ms"): comma decimals and a trailing
"ms" are accepted, anything else stops the script.
"""
import csv
import re
import sys

KEYS = {
    'T2 pays more': 'From above',
    'T3 one tenth': 'Higher, but much less than ten times',
    'T3 tenths cost': 'About the same',
    'T3 highest keeps': 'Roofs, facades and tall structures',
    'T4 where LOD pays': 'Mostly after I climbed above the tile',
    'T4 lod GPU frame time': 'Much lower than "baseline"',
}
COLUMNS = {  # name: (header test, occurrence)
    'position': (lambda h: h.startswith('What is your current position'), 0),
    'vis': (lambda h: h.startswith('Your expertise in data visualisation'), 0),
    'engines': (lambda h: h.startswith('Your experience with 3D engines'), 0),
    'gpu': (lambda h: h.startswith('Which graphics card'), 0),
    'T1 fps': (lambda h: h == 'FPS at street level / from above', 0),
    'T1 path': (lambda h: h.startswith('I followed the path exactly'), 0),
    'T2 prediction': (lambda h: h.startswith('Level Of Detail (LOD) reduces the detail'), 0),
    'T2 fps': (lambda h: h.startswith('With Level Of Detail: FPS'), 0),
    'T2 path': (lambda h: h.startswith('I followed the path exactly'), 1),
    'T2 pays more': (lambda h: h.startswith('Compared with your baseline, where does'), 0),
    'T2 why': (lambda h: h.startswith('Why do you think that is'), 0),
    'T3 prediction': (lambda h: h.startswith('If you keep only one tenth'), 0),
    'T3 fps': (lambda h: h.startswith('FPS with all points'), 0),
    'T3 one tenth': (lambda h: h.startswith('Keeping one tenth of the points made'), 0),
    'T3 tenths cost': (lambda h: h.startswith('The highest and the lowest tenth cost'), 0),
    'T3 highest keeps': (lambda h: h.startswith('What does the highest tenth keep'), 0),
    'T4 where LOD pays': (lambda h: h.startswith('Comparing "baseline" and "lod"'), 0),
    'T4 GPU ms': (lambda h: h.startswith('On "GPU Frame Time", seen from above: value'), 0),
    'T4 lod GPU frame time': (lambda h: h.startswith('On "GPU Frame Time", seen from above, the'), 0),
    'T4 above 60': (lambda h: h.startswith('Which of your runs stayed above the 60 FPS'), 0),
}
SUS = ['I think that I would like to use this system frequently.', 'I found the system unnecessarily complex.',
       'I thought the system was easy to use.',
       'I think that I would need the support of a technical person to be able to use this system.',
       'I found the various functions in this system were well integrated.',
       'I thought there was too much inconsistency in this system.',
       'I would imagine that most people would learn to use this system very quickly.',
       'I found the system very cumbersome to use.', 'I felt very confident using this system.',
       'I needed to learn a lot of things before I could get going with this system.']
OPEN = ('Please tell us if you have any recommendations', 'Why do you think that is', 'Anything that broke')


def column(header, test, occurrence):
    hits = [i for i, h in enumerate(header) if test(h.strip())]
    if len(hits) <= occurrence:
        sys.exit(f'column not found: occurrence {occurrence} of {test}')
    return hits[occurrence]


def readings(text, n):
    parts = [p.strip().lower().removesuffix('ms').strip().replace(',', '.') for p in text.split('/')]
    try:
        values = [float(p) for p in parts]
    except ValueError:
        sys.exit(f'unreadable reading: "{text}"')
    if len(values) != n:
        sys.exit(f'expected {n} values in "{text}"')
    return values


def span(values):
    return f'{min(values):.2f}--{max(values):.2f}'


def main():
    with open(sys.argv[1], encoding='utf-8-sig', newline='') as f:
        rows = list(csv.reader(f))
    header, data = rows[0], [r for r in rows[1:] if any(c.strip() for c in r)]
    col = {k: column(header, *v) for k, v in COLUMNS.items()}
    sus_col = [column(header, (lambda s: lambda h: h == s)(s), 0) for s in SUS]
    people = []
    for i, r in enumerate(data, 1):
        get = lambda k: r[col[k]].strip()
        t1, t2, t3 = readings(get('T1 fps'), 2), readings(get('T2 fps'), 2), readings(get('T3 fps'), 3)
        gpu_ms = readings(get('T4 GPU ms'), 2)
        items = [int(r[c]) for c in sus_col]
        score = [x - 1 if k % 2 == 0 else 5 - x for k, x in enumerate(items)]
        above = [name for name, (s, a) in (('baseline', t1), ('lod', t2)) if min(s, a) >= 60]
        people.append(dict(
            id=f'P{i}', gpu=get('gpu'), position=get('position'), vis=get('vis'), engines=get('engines'),
            view=t1[0] / t1[1], lod_street=t2[0] / t1[0], lod_over=t2[1] / t1[1],
            high=t3[1] / t3[0], low=t3[2] / t3[0], gpu_ratio=gpu_ms[0] / gpu_ms[1],
            sus=2.5 * sum(score), usable=3.125 * (sum(score) - score[3] - score[9]),
            learnable=12.5 * (score[3] + score[9]), paths=(get('T1 path'), get('T2 path')),
            predictions=(get('T2 prediction'), get('T3 prediction')),
            answers={k: get(k) for k in KEYS}, above60=(get('T4 above 60'), ' + '.join(above) or 'none'),
            comments=[(h.strip(), r[j].strip()) for j, h in enumerate(header)
                      if h.strip().startswith(OPEN) and r[j].strip() not in ('', 'n/a', 'none')]))
    n = len(people)
    print(f'N = {n}\n\nTable 4 (tab:study), factors from the on-screen frame rate:')
    # T1 view = overview against street level in the baseline run (the "2.2 to 10.0 times" of Results)
    print(f'  {"":4}{"GPU":<26}{"T1 view":>8}{"LOD street":>11}{"LOD over.":>10}{"p90-p100":>10}{"p0-p10":>8}')
    for p in people:
        print(f'  {p["id"]:<4}{p["gpu"]:<26}{p["view"]:>8.2f}{p["lod_street"]:>11.2f}{p["lod_over"]:>10.2f}'
              f'{p["high"]:>10.2f}{p["low"]:>8.2f}')
    print('\nRanges quoted in Results and in the Discussion:')
    print(f'  T1 overview cost vs street:  {span([p["view"] for p in people])} times')
    print(f'  T2 LOD from the overview:    {span([p["lod_over"] for p in people])}x')
    print(f'  T2 LOD at street level:      {span([p["lod_street"] for p in people])}x')
    print(f'  T3 whisker, one tenth:       {span([v for p in people for v in (p["high"], p["low"])])}x')
    print(f'  T4 render thread base/lod:   {span([p["gpu_ratio"] for p in people])}x')
    print('\nAnswers against the key (Y = matches):')
    for k, key in KEYS.items():
        marks = ' '.join(f'{p["id"]}:{"Y" if p["answers"][k] == key else "N"}' for p in people)
        print(f'  {k:<24} {sum(p["answers"][k] == key for p in people)}/{n}  {marks}')
    print('  T4 above 60 FPS, answer vs own readings: '
          + '; '.join(f'{p["id"]} "{p["above60"][0]}" vs {p["above60"][1]}' for p in people))
    print('\nPredictions (baseline without the tool):')
    for p in people:
        print(f'  {p["id"]} T2 "{p["predictions"][0]}" -> T2 "{p["answers"]["T2 pays more"]}"'
              f' -> T4 "{p["answers"]["T4 where LOD pays"]}" | T3 "{p["predictions"][1]}"')
    print('\nPath followed (T1, T2): ' + '; '.join(f'{p["id"]} {p["paths"][0]}/{p["paths"][1]}' for p in people))
    print('\nParticipants and SUS:')
    for p in people:
        print(f'  {p["id"]} {p["position"]}, vis {p["vis"]}/5, engines {p["engines"]}/5: '
              f'SUS {p["sus"]:.1f} (usable {p["usable"]:.1f}, learnable {p["learnable"]:.1f})')
    print(f'  mean {sum(p["sus"] for p in people) / n:.1f}')
    print('\nOpen comments, verbatim:')
    for p in people:
        for h, text in p['comments']:
            print(f'  {p["id"]} [{h[:40]}] {text}')


if __name__ == '__main__':
    main()
