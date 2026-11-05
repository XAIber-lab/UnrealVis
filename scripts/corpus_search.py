# -*- coding: utf-8 -*-
"""Ricerca dichiarata del corpus UnrealVis su OpenAlex.

Riproducibile: query fisse, finestra fissa, regola di taglio fissa. Rilanciandolo si riottiene
lo stesso insieme di candidati a meno di ciò che OpenAlex ha indicizzato nel frattempo (per questo
lo script scrive la data di recupero nel file di output).

Uso:  python scripts/corpus_search.py
Out:  data/corpus/candidates_openalex.json   (record completi)
      data/corpus/candidates.tsv             (una riga per candidato, per lo screening)
"""
import json
import os
import sys
import time
import urllib.parse
import urllib.request
import io
from datetime import date

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding='utf-8', errors='replace')

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, 'data', 'corpus')
os.makedirs(OUT, exist_ok=True)

MAILTO = 'you@example.org'  # OpenAlex polite pool: put your own address
FROM_DATE = '1990-01-01'
TOP_K = 40           # regola di taglio dichiarata: primi K per rilevanza, per query
QUERIES = {
    'Q01-engine-scivis':
        '("game engine" OR "game engines" OR "unreal engine" OR "unity3d") AND "scientific visualization"',
    'Q02-engine-rendering-perf':
        '("game engine" OR "unreal engine") AND rendering AND performance',
    'Q03-molecular':
        '"molecular visualization" AND (rendering OR GPU OR performance)',
    'Q04-pointcloud':
        '"point cloud" AND rendering AND ("level of detail" OR culling OR "out-of-core")',
    'Q05-volume':
        '"volume rendering" AND ("empty space skipping" OR acceleration OR "ray casting")',
    'Q06-lod-scivis':
        '"level of detail" AND ("scientific visualization" OR "large-scale visualization")',
    'Q07-culling':
        '("occlusion culling" OR "frustum culling" OR "visibility culling") AND rendering',
    'Q08-impostor':
        '(impostor OR impostors OR raycasting OR "ray-casting") AND (sphere OR spheres OR quadric OR particle) AND rendering',
    'Q09-materials-tomography':
        '("micro-CT" OR tomography OR microstructure) AND visualization AND (rendering OR interactive)',
    'Q10-vr-scivis':
        '"virtual reality" AND "scientific visualization" AND (performance OR rendering)',
    'Q11-massive-outofcore':
        '("out-of-core" OR "massive model" OR "large-scale") AND rendering AND visualization AND interactive',
}

op = urllib.request.build_opener()
op.addheaders = [('User-Agent', 'unrealvis-corpus/1.0 (mailto:%s)' % MAILTO)]


def deinvert(idx):
    if not idx:
        return ''
    pos = {}
    for word, ps in idx.items():
        for p in ps:
            pos[p] = word
    return ' '.join(pos[k] for k in sorted(pos))


def run(q):
    flt = 'title_and_abstract.search:%s,from_publication_date:%s,is_paratext:false,type:article|book-chapter|preprint' % (q, FROM_DATE)
    url = ('https://api.openalex.org/works?per-page=%d&sort=relevance_score:desc&filter=%s'
           '&select=id,doi,title,publication_year,type,cited_by_count,primary_location,abstract_inverted_index'
           % (TOP_K, urllib.parse.quote(flt, safe=':,|')))
    for attempt in range(4):
        try:
            return json.load(op.open(url, timeout=90))
        except Exception as e:
            print('   retry', attempt, e)
            time.sleep(4)
    raise SystemExit('query fallita: ' + q)


cand = {}
meta = {'retrieved': date.today().isoformat(), 'source': 'OpenAlex', 'from_date': FROM_DATE,
        'top_k_per_query': TOP_K, 'queries': QUERIES, 'hits_per_query': {}}

for name, q in QUERIES.items():
    d = run(q)
    total = d['meta']['count']
    meta['hits_per_query'][name] = {'total_hits': total, 'kept': len(d['results'])}
    print('%-26s hit=%-6d presi=%d' % (name, total, len(d['results'])))
    for w in d['results']:
        key = w['id']
        src = (w.get('primary_location') or {}).get('source') or {}
        if key in cand:
            cand[key]['found_by'].append(name)
            continue
        cand[key] = {
            'openalex': key,
            'doi': (w.get('doi') or '').replace('https://doi.org/', ''),
            'title': w.get('title') or '',
            'year': w.get('publication_year'),
            'type': w.get('type'),
            'venue': src.get('display_name') or '',
            'cited_by': w.get('cited_by_count', 0),
            'abstract': deinvert(w.get('abstract_inverted_index'))[:1400],
            'found_by': [name],
        }
    time.sleep(0.6)

meta['n_candidates_dedup'] = len(cand)
json.dump({'meta': meta, 'candidates': list(cand.values())},
          open(os.path.join(OUT, 'candidates_openalex.json'), 'w', encoding='utf-8'),
          ensure_ascii=False, indent=1)

rows = sorted(cand.values(), key=lambda r: (-(r['cited_by'] or 0)))
with open(os.path.join(OUT, 'candidates.tsv'), 'w', encoding='utf-8') as f:
    f.write('n\tyear\tcit\tvenue\ttitle\tdoi\tfound_by\n')
    for i, r in enumerate(rows, 1):
        f.write('%d\t%s\t%s\t%s\t%s\t%s\t%s\n' % (
            i, r['year'], r['cited_by'], r['venue'][:40].replace('\t', ' '),
            r['title'][:120].replace('\t', ' '), r['doi'], '|'.join(r['found_by'])))

print('\ncandidati dedup:', len(cand))
print('scritti in', OUT)
