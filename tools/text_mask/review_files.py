"""Write review metadata, images and bounded-memory contact sheets."""
from contextlib import contextmanager
import json
from pathlib import Path
from tempfile import NamedTemporaryFile

from PIL import Image


@contextmanager
def pending(path):
    """A failed encoder must not leave a partial image at a name reused on the next run."""
    with NamedTemporaryFile(dir=path.parent, suffix=path.suffix, delete=False) as f:
        tmp = Path(f.name)
    try:
        yield tmp
        tmp.replace(path)
    finally:
        tmp.unlink(missing_ok=True)


def save_image(image, path, **options):
    with pending(path) as tmp:
        image.save(tmp, **options)


def save_json(path, data, **options):
    with pending(path) as tmp:
        tmp.write_text(json.dumps(data, **options), encoding='utf-8')


class Sheets:
    """Compose one page at a time. Only pad the final row, as in the reviewed sheets."""
    def __init__(self, folder, prefix, per_page, quality, columns=4, digits=3):
        if per_page < 1 or columns < 1:
            raise ValueError('page size and columns must be positive')
        self.folder, self.prefix = folder, prefix
        self.per_page, self.quality = per_page, quality
        self.columns, self.digits = columns, digits
        self.count = 0
        self.page = None
        folder.mkdir(parents=True, exist_ok=True)

    def add(self, tile):
        i = self.count % self.per_page
        w, h = tile.size
        if not i:
            self.tile_size = tile.size
            self.page = Image.new('RGB', (w * self.columns, h * -(-self.per_page // self.columns)))
        elif self.tile_size != tile.size:
            raise ValueError('mixed tile sizes on a page')
        self.page.paste(tile, (i % self.columns * w, i // self.columns * h))
        self.count += 1
        if i + 1 == self.per_page:
            self.flush()

    def flush(self):
        if self.page is None:
            return
        page, last = divmod(self.count - 1, self.per_page)
        rows = last // self.columns + 1
        height = self.tile_size[1] * rows
        image = self.page if height == self.page.height else self.page.crop((0, 0, self.page.width, height))
        save_image(image, self.folder / f'{self.prefix}{page:0{self.digits}d}.jpg', quality=self.quality)
        self.page = None
