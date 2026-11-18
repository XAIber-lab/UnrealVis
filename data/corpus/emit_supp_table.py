# -*- coding: utf-8 -*-
"""Genera la tabella supplementare del corpus: ricerca da corpus_final.json, codifica da coding_multilabel.json.

Dal 16 ott 2026 la tabella per-lavoro segue la codifica multi-etichetta (taxonomy_coding.py, che va
eseguito prima): 167 lavori, senza il tetto di 5 per riga di build_corpus.py.

Out: paper/new/sections/supp_corpus.tex  (richiede \\usepackage{longtable} nel documento che la ospita)
"""
import json
import os
import io
import sys

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding='utf-8', errors='replace')
HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))

ROW_LABEL = {
    'ENGINE': ('Game engine for scientific visualization', '--', '--'),
    'SURVEY': ('Survey, STAR or performance benchmark', '--', '--'),
    'LOD': ('LOD / HLOD', 'geometry', 'reduction / truncation'),
    'NANITE': ('Nanite (virtualized geometry)', 'geometry', 'reduction'),
    'FRUSTUM': ('Frustum culling', 'geometry, draw', 'reduction'),
    'OCCL': ('Occlusion culling', 'geometry, draw, fill', 'reduction'),
    'DIST': ('Distance culling', 'geometry, draw', 'truncation'),
    'INST': ('Instancing (ISM / HISM)', 'draw', 'reduction'),
    'IMPOSTOR': ('Impostor / raycast material', 'geometry, draw, memory', 'reduction'),
    'POINTBUDGET': ('Point budget (out-of-core LOD)', 'geometry, draw', 'truncation'),
    'IMPORTANCE': ('Importance-driven allocation', 'none (constant cost)', 'allocation'),
    'STREAM': ('Level streaming / out-of-core', 'memory, I/O', 'reduction'),
    'TEXSTREAM': ('Texture streaming / compression', 'memory, I/O', 'reduction'),
    'GI': ('GI budget', 'shading', 'reduction'),
    'ESS': ('Empty-space skipping', 'fill, shading', 'reduction'),
    'FIDELITY': ('Fidelity against cost', '--', '--'),
}
ORDER = ['ENGINE', 'SURVEY', 'LOD', 'NANITE', 'FRUSTUM', 'OCCL', 'DIST', 'INST', 'IMPOSTOR',
         'POINTBUDGET', 'IMPORTANCE', 'STREAM', 'TEXSTREAM', 'GI', 'ESS', 'FIDELITY']


def esc(s):
    s = (s or '')
    for a, b in [('\\', ''), ('&', '\\&'), ('%', '\\%'), ('$', '\\$'), ('#', '\\#'),
                 ('_', '\\_'), ('{', ''), ('}', ''), ('~', '-'), ('^', '')]:
        s = s.replace(a, b)
    for a, b in [('<i>', ''), ('</i>', ''), ('<scp>', ''), ('</scp>', ''), ('<sub>', ''),
                 ('</sub>', ''), ('\u2010', '-'), ('\u2011', '-'), ('\u2013', '--'),
                 ('\u2014', '---'), ('\u2019', "'"), ('\u201c', "``"), ('\u201d', "''")]:
        s = s.replace(a, b)
    return s


d = json.load(open(os.path.join(HERE, 'corpus_final.json'), encoding='utf-8'))
st, meta, corpus = d['stats'], d['meta'], d['corpus']

L = []
L.append('%% GENERATO da data/corpus/emit_supp_table.py -- non modificare a mano.')
L.append('%% Richiede \\usepackage{longtable} nel documento che lo ospita.')
L.append('')
L.append('\\section{The Corpus and Its Per-Paper Coding}')
L.append('\\label{supp:corpus}')
L.append('')
L.append(('The corpus comes from a declared search, so that it can be re-run. On %s we issued %d queries against OpenAlex, restricted to work published from %s onwards '
          'and to peer-reviewed article, chapter and preprint records. The queries matched %s records in total; '
          'we retained the %d highest-ranked results of each by relevance, which after deduplication leaves '
          '%d candidates.') % (meta['retrieved'], len(meta['queries']), meta['from_date'][:4],
                               '{:,}'.format(sum(v['total_hits'] for v in meta['hits_per_query'].values())),
                               meta['top_k_per_query'], st['candidates_screened']))
L.append('')
L.append(('Each candidate was screened against three inclusion criteria: a work is included if it contributes or '
          'evaluates a \\emph{rendering optimization} for interactive display of 3D scientific data, if it applies '
          'a general-purpose \\emph{game engine} to a scientific visualization task with a stated rendering or '
          'performance concern, or if it is a \\emph{survey, state-of-the-art report or benchmark} of rendering '
          'performance for such data. Exclusions are recorded with a reason: no rendering-performance concern '
          '(%d), data that is not 3D scientific data (%d), a rendering approach or representation carrying no '
          'claim about cost (%d), and duplicates, front matter, inaccessible language or our own preprint (%d). '
          'The third of these follows the criterion of Section~\\ref*{sec:scope}: direct volume rendering, ray '
          'casting, splatting and surface models are representations, and they are tabulated apart from the '
          'optimizations. %d candidates met at least one inclusion criterion.')
         % (st['excluded']['EC1'], st['excluded']['EC2'], st['excluded']['EC3'], st['excluded']['EC4'],
            st['passed_screening']))
L.append('')
cm = json.load(open(os.path.join(HERE, 'coding_multilabel.json'), encoding='utf-8'))
cst, works = cm['stats'], cm['works']
L.append(('The %d included works are joined by the %d works we had collected before the search and that it '
          'did not return, for a corpus of %d works. Every work is coded with its data domain, the rows of '
          'Table~\\ref*{tab:taxonomy} it supports (one or more), and two flags: whether it builds on a '
          'general-purpose engine (%d works) and whether it is a survey, state-of-the-art report or benchmark '
          '(%d works). The primary row is the screening decision, and secondary rows come from the abstract. '
          'Table~\\ref{supp:tab:corpus} lists the coding work by work.')
         % (cst['included_by_search'], cst['seed_unique'], cst['corpus'], cst['engine'], cst['survey']))
L.append('')
L.append(('The queries, the per-candidate screening decisions with their reason codes, and the scripts that '
          'reproduce both are in the repository linked from the paper '
          '(\\texttt{scripts/corpus\\_search.py}, \\texttt{data/corpus/screening.py}, '
          '\\texttt{data/corpus/taxonomy\\_coding.py}).'))
L.append('')

# --- tabella delle query
L.append('\\begin{table}[H]')
L.append('\\centering\\footnotesize')
# La colonna dei termini era `l` e la query veniva troncata a 74 caratteri: una
# query troncata non e' rieseguibile, che e' l'unica ragione per cui la tabella
# esiste. Colonna `p` che va a capo, query per intero.
L.append('\\begin{tabular}{@{}lp{0.52\\linewidth}rr@{}}')
L.append('\\toprule')
L.append('\\textbf{Query} & \\textbf{Terms} & \\textbf{Matches} & \\textbf{Kept} \\\\')
L.append('\\midrule')
for name, q in meta['queries'].items():
    h = meta['hits_per_query'][name]
    L.append('%s & {\\raggedright\\ttfamily\\scriptsize %s\\par} & %d & %d \\\\'
             % (esc(name), esc(q), h['total_hits'], h['kept']))
L.append('\\bottomrule')
L.append('\\end{tabular}')
L.append('\\caption{The declared search. Terms are matched against title and abstract; '
         '\\emph{kept} is the top-$k$ by relevance before deduplication.}')
L.append('\\label{supp:tab:queries}')
L.append('\\end{table}')
L.append('')

# --- tabella per-lavoro, dalla codifica multi-etichetta
DOM = [('M', 'Molecular and particle data'), ('V', 'Volume and CT data'),
       ('P', 'Point cloud and terrain data'), ('O', 'Other data: polygonal models, CAD, cities, simulation')]
SHORT = {'LOD': 'LOD', 'NANITE': 'VG', 'FRUSTUM': 'FC', 'OCCL': 'OC', 'INST': 'IN', 'IMPOSTOR': 'IM',
         'STREAM': 'ST', 'COMPRESS': 'CO', 'ESS': 'ES', 'SHADE': 'GI', 'POINTBUDGET': 'PB', 'DIST': 'DC',
         'IMP_SCREEN': 'SI', 'IMP_DATA': 'DI'}
L.append(r'\begingroup\footnotesize')
L.append(r'\begin{longtable}{@{}p{0.62\linewidth}rp{0.22\linewidth}l@{}}')
L.append(r'\caption{Per-work coding of the corpus. \emph{Rows} are the rows of Table~\ref*{tab:taxonomy} '
         r'the work supports: LOD level of detail, VG virtualized geometry, FC frustum culling, OC occlusion '
         r'culling, IN instancing, IM impostors, ST out-of-core streaming, CO compression, ES empty-space '
         r'skipping, GI lighting budget, PB point budget, DC distance culling, SI screen-space importance, '
         r'DI data-driven importance. \emph{Flags}: E general-purpose engine, S survey or benchmark, '
         r'b cited in the paper and not returned by the search.}\label{supp:tab:corpus}\\')
L.append(r'\toprule')
L.append(r'\textbf{Work} & \textbf{Year} & \textbf{Rows} & \textbf{Flags} \\')
L.append(r'\midrule')
L.append(r'\endfirsthead')
L.append(r'\toprule \textbf{Work} & \textbf{Year} & \textbf{Rows} & \textbf{Flags} \\ \midrule')
L.append(r'\endhead')
for d, label in DOM:
    items = [w for w in works if w['domain'] == d]
    L.append(r'\midrule')
    L.append(r'\multicolumn{4}{@{}l}{\textbf{%s} (%d)} \\' % (label, len(items)))
    L.append(r'\midrule')
    for w in sorted(items, key=lambda r: (r['rows'][0] if r['rows'] else 'zz', r['year'] or 0)):
        fl = ''.join(f for f, on in (('E', w['engine']), ('S', w['survey']), ('b', w['origin'] == 'seed')) if on)
        L.append(r'%s & %s & %s & %s \\' % (esc(w['title'])[:96], w['year'] or '--',
                                            ' '.join(SHORT[x] for x in w['rows']) or '--', fl or '--'))
L.append(r'\bottomrule')
L.append(r'\end{longtable}')
L.append(r'\endgroup')
L.append('')

out = os.path.join(ROOT, 'paper', 'new', 'sections', 'supp_corpus.tex')
open(out, 'wb').write(('\n'.join(L) + '\n').replace('\n', '\r\n').encode('utf-8'))
print('scritto', out, '|', len(L), 'righe |', len(works), 'lavori')
