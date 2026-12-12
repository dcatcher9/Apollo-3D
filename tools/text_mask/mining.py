"""Common picture sources, review numbers, exports and contact sheets for mine*.py."""
import io
import json
from pathlib import Path, PureWindowsPath

from PIL import Image

from review_files import save_image

PER_SHEET = 12


class Pictures:
    """Read local images or indexed byte ranges of anime-bg tars without extracting them."""
    def __init__(self, spec):
        kind, folder = spec.split(':', 1)
        if kind not in ('animebg', 'dir') or not folder:
            raise ValueError('expected animebg:<folder> or dir:<folder>')
        self.base = Path(folder)
        if not self.base.is_dir():
            raise NotADirectoryError(folder)
        self.index = None
        if kind == 'animebg':
            self.index = {}
            for idx in sorted(self.base.glob('bg-*.json')):
                tar = idx.with_suffix('.tar')
                for name, e in sorted(json.loads(idx.read_bytes())['files'].items()):
                    self.index[f'{tar.name}/{name}'] = tar, e['offset'], e['size']

    def names(self):
        if self.index is not None:
            return self.index.keys()
        files = sorted(p for p in self.base.rglob('*') if p.suffix.lower() in ('.png', '.jpg', '.jpeg', '.webp'))
        return (str(p.relative_to(self.base)) for p in files)

    def load(self, name, draft=1920, resize=None):
        if self.index is None:
            path = PureWindowsPath(name)
            if path.anchor or '..' in path.parts:
                raise ValueError(f'expected a relative picture name: {name}')
            src = self.base.joinpath(*path.parts)
        else:
            tar, offset, size = self.index[name]
            with tar.open('rb') as f:
                f.seek(offset)
                src = io.BytesIO(f.read(size))
        with Image.open(src) as im:
            im.draft('RGB', (draft, draft))
            rgb = im.convert('RGB')
        if resize is not None and max(rgb.size) > draft:
            scale = draft / max(rgb.size)
            rgb = rgb.resize(tuple(max(1, round(d * scale)) for d in rgb.size), resize)
        return rgb

    def export(self, run, groups):
        # Check all groups before writing. build_pools reads every JPEG, including stale labels.
        plans = {}
        for folder, rows in groups.items():
            files = {f"{run.name}-{r['n']:05d}.jpg": r['picture'] for r in rows}
            stale = next((p for p in folder.glob('*.jpg') if p.name not in files), None)
            if stale:
                raise ValueError(f'{stale} is outside the current selection. Export to a fresh folder.')
            plans[folder] = files
        for folder, files in plans.items():
            folder.mkdir(parents=True, exist_ok=True)
            for name, picture in files.items():
                save_image(self.load(picture, resize=Image.LANCZOS), folder / name, quality=92)


def read_index(run):
    rows = json.loads((run / 'pictures.json').read_bytes())
    numbered = all(type(row['n']) is int and row['n'] == n for n, row in enumerate(rows))
    if not numbered or len({PureWindowsPath(p['picture']) for p in rows}) != len(rows):
        raise ValueError(f'{run}: expected unique pictures numbered in order')
    return rows


def checks(files):
    for path in files:
        for line in Path(path).read_text(encoding='utf-8').splitlines():
            if line.strip():
                yield json.loads(line)


def checked_sheets(files, count):
    sheets, text = set(), set()
    valid = {f'p{i // PER_SHEET:03d}' for i in range(0, count, PER_SHEET)}
    for row in checks(files):
        sheet = row['sheet']
        if sheet not in valid or sheet in sheets:
            raise ValueError(f'unknown or duplicate sheet {sheet}')
        sheets.add(sheet)
        if not isinstance(row['text'], list):
            raise ValueError(f'{sheet}: expected a list of picture numbers')
        for n in row['text']:
            if type(n) is not int or not 0 <= n < count or f'p{n // PER_SHEET:03d}' != sheet:
                raise ValueError(f'{sheet}: picture {n} is not on this sheet')
            text.add(n)
    return sheets, text


def classifications(files, count, kinds):
    rows = {}
    for row in checks(files):
        n = row['n']
        if type(n) is not int or not 0 <= n < count or n in rows:
            raise ValueError(f'unknown or duplicate picture {n}')
        if row['kind'] not in kinds or type(row.get('tilted', False)) is not bool:
            raise ValueError(f'invalid classification for picture {n}')
        rows[n] = row
    return rows
