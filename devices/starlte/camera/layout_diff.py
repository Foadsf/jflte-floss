# SPDX-License-Identifier: Apache-2.0
# layout_diff.py KERNEL.lay LIBRARY.lay: compare clang record layouts; prints every structure whose size or field offsets differ
import re,sys
def parse(f):
    out={};cur=None
    for l in open(f):
        if 'Dumping AST Record Layout' in l: cur=None;first=True;continue
        m=re.match(r'\s*(\d+)(?::\S+)? \| (\s*)(.*)',l)
        if not m:
            z=re.search(r'sizeof=(\d+)',l)
            if z and cur: out[cur]['size']=int(z[1])
            continue
        if first: cur=re.sub(r'^(struct|union) ','',m[3]).strip(); out[cur]={'f':[],'size':0}; first=False; continue
        if len(m[2])==2: out[cur]['f'].append((int(m[1]),m[3]))
    return out
k=parse(sys.argv[1])
for f in sys.argv[2:]:
    u=parse(f); n=bad=0
    for s in ['camera2_shot_ext','camera2_shot','camera2_node_group','camera2_node','camera2_entry_ctl','camera2_entry_dm']+[x for x in k if x.startswith('camera2_') and x not in()]:
        if s not in k or s not in u or k[s].get('p'+f): continue
        k[s]['p'+f]=1; n+=1
        if k[s]['size']==u[s]['size'] and [o for o,_ in k[s]['f']]==[o for o,_ in u[s]['f']]: continue
        bad+=1; a=k[s]['f'];b=u[s]['f']; i=0
        while i<min(len(a),len(b)) and a[i][0]==b[i][0]: i+=1
        print(f"{s}: kernel {k[s]['size']} src {u[s]['size']}; fields {len(a)}/{len(b)}; first diff kernel {a[i:i+2]} src {b[i:i+2]}")
    print(f'{n} structures compared, {bad} differ'); sys.exit(bad>0 or n==0)
