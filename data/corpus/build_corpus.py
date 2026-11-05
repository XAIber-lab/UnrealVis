# -*- coding: utf-8 -*-
"""Corpus finale UnrealVis = (ricerca dichiarata, con taglio per riga) + (semi gia' in biblio.bib).

REGOLA DI TAGLIO, dichiarata prima di guardare i risultati:
  - le righe ENGINE (uso di game engine per visualizzazione scientifica) e SURVEY entrano intere:
    sono il corpo principale del corpus e sono poche per costruzione;
  - per ogni riga di tab:taxonomy si tengono al piu' CAP lavori, i piu' citati fra quelli passati
    allo screening. Serve a non far pesare una riga per quanto e' popolare la sua letteratura.

PROVENIENZA: ogni voce porta `origin` = 'search' (trovata dalla ricerca OpenAlex) oppure 'seed'
(gia' citata in biblio.bib prima della ricerca). Le due si sommano dopo deduplica per DOI.

Out: data/corpus/corpus_final.json, data/corpus/corpus_final.tsv, paper/new/sections/supp_corpus.tex
"""
import json
import os
import io
import sys
from collections import Counter, defaultdict

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding='utf-8', errors='replace')
HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
CAP = 5

ROW_LABEL = {
    'LOD': 'LOD / HLOD', 'NANITE': 'Nanite (virtualized geometry)', 'FRUSTUM': 'Frustum culling',
    'OCCL': 'Occlusion culling', 'DIST': 'Distance culling', 'INST': 'Instancing (ISM / HISM)',
    'IMPOSTOR': 'Impostor / raycast material', 'POINTBUDGET': 'Point budget (out-of-core LOD)',
    'IMPORTANCE': 'Screen-centre importance', 'STREAM': 'Level streaming / out-of-core',
    'TEXSTREAM': 'Texture streaming / compression', 'GI': 'GI budget',
    'ESS': 'Empty-space skipping', 'FIDELITY': 'Fidelity against cost',
    'ENGINE': 'Game engine for scientific visualization', 'SURVEY': 'Survey / STAR / benchmark',
}

# semi: lavori gia' in biblio.bib prima della ricerca, con la riga che sostengono.
# Solo lavori scientifici: doc Epic, dataset, voci PDB e strumenti di metodo non sono corpus.
SEEDS = [
    ('garland2001multiresolution', 'LOD', 'Garland', 1997, 'Multiresolution modeling: survey and future opportunities', ''),
    ('ulrich2002hlod', 'LOD', 'Ulrich', 2002, 'Rendering massive terrains using chunked level of detail control', ''),
    ('diazaleman2023nanite', 'NANITE', 'Diaz-Aleman', 2023, 'Nanite virtualized geometry, analysis and application', ''),
    ('cohenor2003visibility', 'OCCL', 'Cohen-Or', 2003, 'A survey of visibility for walkthrough applications', '10.1109/TVCG.2003.1207447'),
    ('mattausch2008chc', 'OCCL', 'Mattausch', 2008, 'CHC++: coherent hierarchical culling revisited', '10.1111/j.1467-8659.2008.01119.x'),
    ('grottel2010coherent', 'OCCL', 'Grottel', 2010, 'Coherent culling and shading for large molecular dynamics visualization', '10.1111/j.1467-8659.2009.01698.x'),
    ('LeMuzic2015', 'INST', 'Le Muzic', 2015, 'cellVIEW: a tool for illustrative and multi-scale rendering of large biomolecular datasets', '10.2312/vcbm.20151209'),
    ('grottel2015megamol', 'IMPOSTOR', 'Grottel', 2015, 'MegaMol: a prototyping framework for particle-based visualization', '10.1109/TVCG.2014.2350479'),
    ('sigg2006quadrics', 'IMPOSTOR', 'Sigg', 2006, 'GPU-based ray-casting of quadratic surfaces', '10.2312/SPBG/SPBG06/059-065'),
    ('Chavent2011', 'IMPOSTOR', 'Chavent', 2011, 'GPU-accelerated atom and dynamic bond visualization using HyperBalls', '10.1002/jcc.21861'),
    ('lindow2012atomic', 'IMPOSTOR', 'Lindow', 2012, 'Interactive rendering of materials and biological structures on atomic and nanoscopic scale', '10.1111/j.1467-8659.2012.03128.x'),
    ('rusinkiewicz2000qsplat', 'POINTBUDGET', 'Rusinkiewicz', 2000, 'QSplat: a multiresolution point rendering system for large meshes', ''),
    ('gobbetti2004layered', 'POINTBUDGET', 'Gobbetti', 2004, 'Layered point clouds', ''),
    ('schuetz2016potree', 'POINTBUDGET', 'Schuetz', 2016, 'Potree: rendering large point clouds in web browsers', ''),
    ('li2003emptyspace', 'ESS', 'Li', 2003, 'Empty space skipping and occlusion clipping for texture-based volume rendering', '10.1109/VISUAL.2003.1250388'),
    ('guenter2012foveated', 'IMPORTANCE', 'Guenter', 2012, 'Foveated 3D graphics', '10.1145/2366145.2366183'),
    ('viola2004importance', 'IMPORTANCE', 'Viola', 2004, 'Importance-driven volume rendering', '10.1109/VISUAL.2004.48'),
    ('wang2023lvdif', 'ENGINE', 'Wang', 2023, 'LVDIF: a framework for real-time interaction with large volume data', ''),
    ('marsden2020unreal', 'ENGINE', 'Marsden', 2020, 'Using Unreal Engine to visualize a cosmological volume', '10.3390/universe6100168'),
    ('choi2024chimera', 'ENGINE', 'Choi', 2024, 'Acceleration of chimera hologram rendering with Unreal Engine', ''),
    ('horton2019gears', 'ENGINE', 'Horton', 2019, 'GEARS: game-engine-assisted research platform for scientific computing in VR', '10.1016/j.softx.2019.01.009'),
    ('Kreylos2012', 'ENGINE', 'Kreylos', 2012, 'Chisel: a next-generation visualization system', ''),
    ('UnityMol2013', 'ENGINE', 'Lv', 2013, 'Game on, science: how video game technology may help biologists', '10.1371/journal.pone.0057990'),
    ('Laureanti2020', 'ENGINE', 'Laureanti', 2020, 'Visualizing biomolecular electrostatics in virtual reality with UnityMol-APBS', '10.1002/pro.3773'),
    ('Garcia2017', 'ENGINE', 'Garcia-Hernandez', 2017, 'Virtual reality toolset for material science: NOMAD VR tools', '10.1007/978-3-319-60922-5_25'),
    ('Loeffler2019', 'ENGINE', 'Garcia-Hernandez', 2019, 'NOMAD VR: multiplatform virtual reality viewer for chemistry simulations', '10.1016/j.cpc.2018.11.013'),
    ('drouhard2015immersive', 'ENGINE', 'Drouhard', 2015, 'Immersive visualization for materials science data analysis', ''),
    ('Greenwood2020', 'ENGINE', 'Greenwood', 2020, 'Immersive visualization with game engines', ''),
    ('Fedotova2023', 'ENGINE', 'Fedotova', 2023, 'Design and evaluation of a virtual reality environment for scientific data', ''),
    ('kruger2024gameengines', 'SURVEY', 'Krueger', 2024, 'Game engines for immersive visualization', '10.1162/pres_a_00416'),
    ('kutak2023sota', 'SURVEY', 'Kutak', 2023, 'State of the art of molecular visualization in immersive virtual environments', '10.1111/cgf.14738'),
    ('kozlikova2017sota', 'SURVEY', 'Kozlikova', 2017, 'Visualization of biomolecular structures: state of the art revisited', '10.1111/cgf.13072'),
    ('bruder2020runtime', 'SURVEY', 'Bruder', 2020, 'On evaluating runtime performance of interactive visualizations', '10.1109/TVCG.2019.2898435'),
    ('rossant2013hardware', 'SURVEY', 'Rossant', 2013, 'Hardware-accelerated interactive data visualization for neuroscience', ''),
    ('funkhouser1993adaptive', 'DIST', 'Funkhouser', 1993, 'Adaptive display algorithm for interactive frame rates during visualization of complex virtual environments', '10.1145/166117.166149'),
    ('ritschel2012gi', 'GI', 'Ritschel', 2012, 'The state of the art in interactive global illumination', '10.1111/j.1467-8659.2012.02093.x'),
]


def norm(d):
    return (d or '').lower().strip().replace('https://doi.org/', '')


def main():
    S = json.load(open(os.path.join(HERE, 'screened.json'), encoding='utf-8'))
    inc = [r for r in S['records'] if r['decision'] == 'include']

    by_row = defaultdict(list)
    for r in inc:
        by_row[r['row']].append(r)

    kept, dropped_by_cap = [], 0
    for row, items in by_row.items():
        items.sort(key=lambda r: -(r['cited_by'] or 0))
        if row in ('ENGINE', 'SURVEY'):
            keep = items
        else:
            keep = items[:CAP]
            dropped_by_cap += len(items) - len(keep)
        for r in keep:
            kept.append({'origin': 'search', 'key': '', 'row': row, 'title': r['title'],
                         'year': r['year'], 'venue': r['venue'], 'doi': norm(r['doi']),
                         'cited_by': r['cited_by'], 'n': r['n']})

    seen = {c['doi'] for c in kept if c['doi']}
    merged_seed = 0
    for key, row, first, year, title, doi in SEEDS:
        if doi and norm(doi) in seen:
            for c in kept:
                if c['doi'] == norm(doi):
                    c['key'] = key
                    c['origin'] = 'search+seed'
            merged_seed += 1
            continue
        kept.append({'origin': 'seed', 'key': key, 'row': row, 'title': title, 'year': year,
                     'venue': '', 'doi': norm(doi), 'cited_by': None, 'n': None})
        if doi:
            seen.add(norm(doi))

    per_row = Counter(c['row'] for c in kept)
    stats = {
        'candidates_screened': S['stats']['candidates'],
        'passed_screening': S['stats']['included'],
        'excluded': S['stats']['excluded'],
        'cap_per_row': CAP,
        'dropped_by_cap': dropped_by_cap,
        'from_search': sum(1 for c in kept if c['origin'] == 'search'),
        'seed_only': sum(1 for c in kept if c['origin'] == 'seed'),
        'seed_also_found_by_search': merged_seed,
        'corpus_size': len(kept),
        'per_row': dict(sorted(per_row.items())),
    }
    json.dump({'meta': S['meta'], 'stats': stats, 'corpus': kept},
              open(os.path.join(HERE, 'corpus_final.json'), 'w', encoding='utf-8'),
              ensure_ascii=False, indent=1)

    order = ['ENGINE', 'SURVEY', 'LOD', 'NANITE', 'FRUSTUM', 'OCCL', 'DIST', 'INST', 'IMPOSTOR',
             'POINTBUDGET', 'IMPORTANCE', 'STREAM', 'TEXSTREAM', 'GI', 'ESS', 'FIDELITY']
    with open(os.path.join(HERE, 'corpus_final.tsv'), 'w', encoding='utf-8') as f:
        f.write('row\torigin\tyear\ttitle\tdoi\n')
        for row in order:
            for c in sorted([c for c in kept if c['row'] == row], key=lambda r: r['year'] or 0):
                f.write('%s\t%s\t%s\t%s\t%s\n' % (row, c['origin'], c['year'],
                                                  (c['title'] or '')[:110].replace('\t', ' '), c['doi']))

    for k, v in stats.items():
        print('%-26s %s' % (k, v))


if __name__ == '__main__':
    main()
