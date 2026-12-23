"""ANTS-5313 — draw a seeded sample of doc_symbols locator entries for hand
classification. Reads out.jsonl from the harness in the current directory,
and the cited source files under $ANTS_ROOT (default: the current directory).
Usage: doc_symbols_locator_sample.py [n] [seed]   (seed default 20260924)
Prints bucket totals, a mechanical check over the whole population (does the
cited line contain the identifier at all), and n entries with the document
line beside the cited code line."""
import json, random, re, sys
import os
root=os.environ.get('ANTS_ROOT', os.getcwd())+'/'
with open('out.jsonl') as fh:
    rows=[json.loads(l) for l in fh]
population=[]; agg={'located':0,'ambiguous':0,'unresolved':0,'not_checked':0,'declared_only':0}; trunc=0
for r in rows:
    trunc+=r['truncated']
    for k,src in (('located','locators'),('ambiguous','ambiguous'),('unresolved','unresolved'),('not_checked','not_checked'),('declared_only','declared_only')):
        agg[k]+=len(r.get(src,[]))
    for s,loc in r['locators'].items():
        population.append((r['doc'],s,loc,r['doc_line'].get(s)))
print('docs',len(rows),'truncated_docs',trunc,agg)
lines_by_path={}
def file_lines(path):
    if path not in lines_by_path:
        with open(root+path,errors='replace') as fh: lines_by_path[path]=fh.read().split('\n')
    return lines_by_path[path]
def line_at(path, number):
    """The 1-based line, or '' when the file no longer has it."""
    lines=file_lines(path)
    return lines[number-1] if 0<number<=len(lines) else ''
# mechanical: cited line contains the final identifier
miss=[]
for d,s,loc,_dl in population:
    f,n=loc.rsplit(':',1); leaf=s.replace('()','').split('::')[-1]
    if not re.search(r'\b'+re.escape(leaf)+r'\b', line_at(f,int(n))): miss.append((d,s,loc))
print('population',len(population),'mechanical_miss',len(miss))
for m in miss[:20]: print('  MISS',m)
if len(sys.argv)>1:
    n=int(sys.argv[1]); random.seed(int(sys.argv[2]) if len(sys.argv)>2 else 20260924)
    for i,(d,s,loc,dl) in enumerate(random.sample(sorted(population),n)):
        f,ln=loc.rsplit(':',1); ln=int(ln)
        print(f'\n#{i+1} {s}  doc={d}:{dl}  ->  {loc}')
        print('  DOC :', line_at(d,dl).strip()[:300] if dl else '(no doc line recorded)')
        print('  CODE:', line_at(f,ln).strip()[:200])
