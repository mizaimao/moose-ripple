"""psum.py LOG [name:from:to ...]: psample blocks summed over time windows (seconds of the sampler's clock)."""
import sys, re, collections
blocks=[]; cur=None
for l in open(sys.argv[1], errors="replace"):
    l=l.strip()
    m=re.match(r"PSAMPLE block t=(\d+) ms=(\d+) user_ms=(\d+) kernel_ms=(\d+) samples=(\d+)", l)
    if m: cur=dict(t=int(m[1]),ms=int(m[2]),u=int(m[3]),k=int(m[4]),n=int(m[5]),mod=collections.Counter(),pg=collections.Counter()); blocks.append(cur); continue
    # module lines follow their block header? they are printed after it
    m=re.match(r"PSAMPLE (in|sys<) (.+) (\d+)$", l)
    if m and cur: cur["mod"][(m[1],m[2].lower())]+=int(m[3]); continue
    m=re.match(r"PSAMPLE page (sys< )?(.+)\+([0-9a-f]+) (\d+)$", l)
    if m and cur: cur["pg"][(("sys< " if m[1] else "")+m[2].lower(),m[3])]+=int(m[4])
if len(sys.argv)==2:
    for b in blocks: print(b["t"], "u%d k%d" % (b["u"],b["k"]), " ".join("%s%s=%d"%("<" if k[0]!="in" else "",k[1][:10],v) for k,v in b["mod"].most_common(5)))
for w in sys.argv[2:]:
    name,a,b=w.split(":"); sel=[x for x in blocks if int(a)<x["t"]<=int(b)]
    ms=sum(x["ms"] for x in sel); u=sum(x["u"] for x in sel); k=sum(x["k"] for x in sel); n=sum(x["n"] for x in sel)
    mod=collections.Counter(); pg=collections.Counter()
    for x in sel: mod.update(x["mod"]); pg.update(x["pg"])
    print("%s: %d s, user %.1f%% kernel %.1f%% of wall, %d samples" % (name, ms/1000, 100*u/ms, 100*k/ms, n))
    for (kind,m_),v in mod.most_common(9): print("   %5.1f%% %s %s" % (100*v/n, "in  " if kind=="in" else "sys<", m_))
    print("   pages:", ", ".join("%s+%s %.1f%%" % (p[0],p[1],100*v/n) for p,v in pg.most_common(6)))
