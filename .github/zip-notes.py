# Discord post for one game's parity release (run by zip-notify.yml when a download zip changes):
#   ## D1x-SLikeNet GL + Raytracer / **New release (build N)** / both zip links / **Update History**
# then "- Label: README title" for the entries new in this release plus the ones the previous
# release sent, so every post repeats the last updates. Same idea as zip-notes.py in D1s/D2s.
# The same file is in D1x-Raytracer and D2x-Raytracer.
# usage: zip-notes.py <D1|D2> <GL zip url> <raytracer zip url>
import difflib, re, subprocess, sys

ORDER = ['Latest', 'Crossplay', 'Raytracer', 'SLikeNet GL', 'Earlier']

def label(section):
    if not section: return 'Other'
    s = re.sub(r'^[^\w]+', '', section).strip()          # drop leading emoji
    if s.startswith('Latest'): return 'Latest'
    if s.startswith('Earlier'): return 'Earlier'
    if 'Crossplay' in s: return 'Crossplay'
    if 'raytracer' in s.lower(): return 'Raytracer'
    if 'SLikeNet' in s or 'OpenGL' in s: return 'SLikeNet GL'
    return s

def git(*a):
    return subprocess.run(['git'] + list(a), capture_output=True, text=True, encoding='utf-8').stdout

def title(line):
    # No backticks: Discord would draw them as code boxes
    return re.sub(r'[.:]+$', '', re.match(r'- \*\*([^*]+)\*\*', line).group(1)).replace(chr(96), '').strip()

def sections(rev):
    # README title -> the "## " section it sits in
    section, where = None, {}
    for l in git('show', rev + ':README.md').splitlines():
        if l.startswith('## '): section = l[3:].strip()
        elif l.startswith('- **'): where.setdefault(title(l), section)
    return where

def new_titles(prev, cur):
    # Titles added between two commits. An added title that nearly matches a removed one in the same
    # section is a fixed typo, so it is not new.
    removed, added = [], []
    for l in git('diff', prev, cur, '--', 'README.md').splitlines():
        if l.startswith('-- **'): removed.append(title(l[1:]))
        elif l.startswith('+- **'): added.append(title(l[1:]))
    if not added: return []
    was, where = sections(prev), sections(cur)
    for t in list(added):
        old = next((r for r in removed if label(was.get(r)) == label(where.get(t)) and
                    difflib.SequenceMatcher(None, r.lower(), t.lower()).ratio() >= 0.8), None)
        if old is not None:
            removed.remove(old)
            added.remove(t)
    return [(label(where.get(t)), t) for t in dict.fromkeys(added)]

game, gl_url, rt_url = sys.argv[1:4]
gl_zip = 'download/%sx-Redux-Slikenet-GL.zip' % game
rt_zip = 'download/%sx-Raytracer-Slikenet.zip' % game
# Release points, newest first: this push, then each earlier commit that changed a download zip
head = git('rev-parse', 'HEAD').strip()
points = ['HEAD'] + [z for z in git('log', '-n', '20', '--format=%H', '--', gl_zip, rt_zip).split() if z != head]
releases = [new_titles(points[k + 1], points[k]) for k in range(len(points) - 1)]
current = releases[0] if releases else []
previous = next((r for r in releases[1:] if r), [])
now = {t.lower(): s for t, s in sections(points[0]).items()}
previous = [(label(now[t.lower()]), t) for _, t in previous if t.lower() in now]

# always the README's current Latest entries, then anything else new since the last release
latest = [('Latest', t) for t, sec in sections(points[0]).items() if label(sec) == 'Latest']
rows = []
for row in latest + current + previous:
    if row[1].lower() not in {t.lower() for _, t in rows}:
        rows.append(row)

readme = git('show', 'HEAD:README.md')
m = re.search(r'Download \(build ([0-9.]+)\)', readme)
build = (' (build %s)' % m.group(1)) if m else ''
msg = '\n'.join(['## %sx-SLikeNet GL + Raytracer' % game, '**New %sx release%s**' % (game, build),
                 '- %sx-Redux-Slikenet-GL: %s' % (game, gl_url), '- %sx-Raytracer-Slikenet: %s' % (game, rt_url),
                 '**Update History**'])
for lab in ORDER + sorted({l for l, _ in rows} - set(ORDER)):
    for l, t in rows:
        if l != lab: continue
        line = '\n- %s: %s' % (l, t)
        if len(msg) + len(line) > 1900:
            print(msg + '\n- ...and more in the README')
            sys.exit(0)
        msg += line
print(msg)
