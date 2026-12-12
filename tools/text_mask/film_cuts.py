"""Common FFmpeg sampling and review sheets for the drawn-film training and test sets."""
import json
import math
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory
from urllib.parse import unquote

from PIL import Image, ImageDraw, ImageFont

import paths
from review_files import Sheets

HEAD, TAIL, TRAIN_EVERY = 8, 15, 20
TEST_FILMS = {'Pepper&Carrot_Episode_3': 'pc3', 'Vad_': 'whiteboard', 'El_Ni': 'elnino'}
FILMS = {**TEST_FILMS, 'Morevna_Project_-_Pepper': 'pc6', 'Morevna_Episode_3': 'morevna3',
         'Explaining_the_Circular': 'circular'}


def film_key(video, keys=FILMS):
    return next((v for k, v in keys.items() if unquote(video.name).startswith(k)), None)


def is_test_plate(name):
    key = name.casefold().rsplit('_', 1)[0].rsplit('_', 1)[-1]
    return key in TEST_FILMS.values() or key == 'pc6'


def cut(src, dst, key_for, every, *, scale=False):
    if every <= 0:
        raise ValueError('sampling interval must be positive')
    videos = {}
    for video in sorted(src.iterdir()):
        if not video.is_file() or video.suffix.lower() not in ('.webm', '.ogv'):
            continue
        key = key_for(video)
        if key is None:
            continue
        if not key or key.casefold() in videos:
            raise ValueError(f'empty or duplicate frame prefix {key!r} for {video}')
        videos[key.casefold()] = (key, video)

    ffmpeg, ffprobe = paths.ffmpeg()
    dst.mkdir(parents=True, exist_ok=True)
    names = []
    filters = ['-vf', 'scale=1920:1080'] if scale else []
    with TemporaryDirectory(dir=dst) as temp:
        for key, video in videos.values():
            result = subprocess.run([ffprobe, '-v', 'error', '-show_entries', 'format=duration',
                                     '-of', 'json', str(video)], capture_output=True, check=True)
            duration = float(json.loads(result.stdout)['format']['duration'])
            if not math.isfinite(duration) or duration <= 0:
                raise ValueError(f'{video}: invalid duration {duration}')
            t = HEAD
            while t < duration - TAIL:
                out = dst / f'{key}_{t:04d}.png'
                pending = Path(temp) / out.name
                # FFmpeg can exit successfully without producing a frame at the requested time.
                if not out.exists():
                    subprocess.run([ffmpeg, '-nostdin', '-v', 'error', '-ss', str(t), '-i', str(video),
                                    '-frames:v', '1', *filters, str(pending)], check=True)
                    if not pending.is_file():
                        raise OSError(f'{video}: no frame at {t}s')
                with Image.open(pending if pending.exists() else out, formats=['PNG']) as im:
                    if scale and im.size != (1920, 1080):
                        raise ValueError(f'{out}: expected a 1920x1080 frame')
                    im.verify()
                if pending.exists():
                    pending.replace(out)
                names.append(out.name)
                t += every
    if not names:
        raise ValueError(f'{src}: no eligible frames')
    return names


def review_sheets(src, dst, names, per=12, quality=85, *, band=False):
    cols = 1 if band else 4 if per > 12 else 3
    tw = 1920 // cols
    font = ImageFont.truetype(str(paths.fonts() / 'segoeui.ttf'), 22 if band else 20)
    sheets = Sheets(dst, 'sheet_', per, quality, columns=cols, digits=2)
    for name in names:
        with Image.open(src / name) as im:
            if band:
                tile = im.convert('RGB').crop((0, im.height - 320, im.width, im.height)).resize((960, 160))
                canvas = Image.new('RGB', (960, 190), (20, 20, 20))
                canvas.paste(tile, (0, 30))
            else:
                tile = im.convert('RGB')
                tile.thumbnail((tw, tw * 9 // 16))
                canvas = Image.new('RGB', (tw, tw * 9 // 16 + 32), (20, 20, 20))
                canvas.paste(tile, (0, 32))
        ImageDraw.Draw(canvas).text((6, 2 if band else 4), name, font=font, fill=(240, 240, 240))
        sheets.add(canvas)
    sheets.flush()
