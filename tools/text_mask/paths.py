"""Where this pipeline's files are.

The backbone, the trained checkpoint and the list of unusable background frames are in this
folder.  Everything else is outside the repository and is named by an environment variable; a
script that needs one stops with the variable's name when it is not set.  README.md says what
each folder holds.
"""
import os
from pathlib import Path

HERE = Path(__file__).resolve().parent
BACKBONE = HERE / 'weights' / 'pp_ocrv6_small_stem_neck.onnx'
# The packaged model: the whole-picture model of the live round, lu27 (README.md, "Whole-picture model");
# Mask() loads it as it is (its least logo size is model.LOGO_OPEN, the one the package was exported with).
CHECKPOINT = HERE / 'weights' / 'text_mask_whole_lu27_step2000.pt'
SIMPLE_CHECKPOINT = HERE / 'weights' / 'text_mask_simple_Aster45_161334d291f8.pt'  # the packaged model (export_simple.py)
PLATES_WITH_TEXT = HERE / 'plates_with_text.json'
PACKAGED = HERE.parents[1] / 'src_assets' / 'windows' / 'assets' / 'models'


def outside(variable, what, default=None):
    value = os.environ.get(variable, default)
    if not value:
        raise SystemExit(f'{variable} is not set: {what}')
    path = Path(value)
    if not path.exists():
        raise SystemExit(f'{variable} names {path}, which does not exist: {what}')
    return path


def study():
    return outside('TEXT_MASK_STUDY', "the caption study's folder: labelled captions, released H52 masks, source videos")


def has_study():
    return bool(os.environ.get('TEXT_MASK_STUDY'))


def work():
    return outside('TEXT_MASK_WORK', "this pipeline's own folder for the background frames (plates/) and previews")


def fonts():
    return outside('TEXT_MASK_FONTS', 'the folder of font files the generator draws with', 'C:/Windows/Fonts')


def sequence():
    return outside('TEXT_MASK_SEQUENCE', 'manifest.json of the sixty-frame moving-shot holdout')


def floor():
    return outside('TEXT_MASK_FLOOR', 'the folder of the floor-carving frames (literal-inputs/, literal-treatment/)')


def ffmpeg():
    """(ffmpeg.exe, ffprobe.exe): the FFmpeg the host's build ships, or the one in the folder TEXT_MASK_FFMPEG names."""
    tools = outside('TEXT_MASK_FFMPEG', 'the folder with ffmpeg.exe and ffprobe.exe', str(HERE.parents[1] / 'cmake-build-relwithdebinfo' / 'tools'))
    return str(tools / 'ffmpeg.exe'), str(tools / 'ffprobe.exe')


# The whole-picture model's data (README.md, "Whole-picture model").
def blender():
    return outside('TEXT_MASK_BLENDER', 'the Blender films: download/, cut/ and the kept frames hard/')


def mine():
    return outside('TEXT_MASK_MINE', 'the mining runs (one folder per source) and their eye checks (check/)')


def mined():
    return outside('TEXT_MASK_MINED', 'the mined pictures the eye check found free of text (animebg/, steamboat/)')


def sorted_text():
    return outside('TEXT_MASK_SORTED', 'the mined pictures with text, sorted by eye (<source>/train, test-scene, test-overlay)')


def pd12m():
    return outside('TEXT_MASK_PD12M', 'the PD12M metadata, pick.json and the downloaded pictures (images/<style>/)')


def pools():
    return outside('TEXT_MASK_POOLS', "build_pools.py's folder: pools.json and test_groups.json")


def fp_test():
    return outside('TEXT_MASK_FP_TEST', 'the text-free test groups: films/, doodles-rows/test2/, doodles-cols/test3/')


def drawings_test():
    return outside('TEXT_MASK_DRAWINGS_TEST', "the line-drawing test: drawings_cut.py's frames/ and exclude.txt")


def overlay_test():
    return outside('TEXT_MASK_OVERLAY_TEST', "make_overlay_test.py's folder: the overlay test, one folder per kind (mark/ holds corner logos)")


def overlay_fonts():
    return outside('TEXT_MASK_OVERLAY_FONTS', 'the 32 Google Fonts families of fetch_assets.sh, one folder each')


def code_files(*entries, nested=True):
    """The scripts of this folder that the entry scripts (names like 'train2.py') import, directly or through each
    other, found by reading their import statements (none is run): what a code hash covers (audit 2 E3). nested
    False follows only the imports at a module's top, leaving out those inside functions: train2 and evaluate2 import
    the picture generator only inside the functions that render a bank or pack a tier, whose manifests key it."""
    import ast
    todo, seen = list(entries), set()
    while todo:
        name = todo.pop()
        if name in seen or not (HERE / name).is_file():
            continue
        seen.add(name)
        tree = ast.parse((HERE / name).read_text(encoding='utf-8'))
        for node in (ast.walk(tree) if nested else tree.body):
            mods = [a.name for a in node.names] if isinstance(node, ast.Import) else \
                [node.module] if isinstance(node, ast.ImportFrom) and node.module and not node.level else []
            todo += [m.split('.')[0] + '.py' for m in mods]
    return sorted(seen)


def code_hash(*entries, nested=True):
    """A hash of the contents of code_files(*entries, nested), line endings left out (they are not code)."""
    import hashlib
    h = hashlib.sha256()
    for name in code_files(*entries, nested=nested):
        h.update(name.encode() + (HERE / name).read_bytes().replace(b'\r\n', b'\n'))
    return h.hexdigest()[:16]


# The simple model's data (README.md, "Simple model").
SIMPLE_LABELS = HERE / 'data' / 'simple'  # the readers' verdicts and boxes, and the out-of-scope test's numbers


def p1():
    return outside('TEXT_MASK_P1', "the redesign's working folder: banks, tiers, the real mixes and the test banks")


def simple_work():
    """The folder of the simple model's working files (sheets, extracted frames, the depth cache): <P1>/p2/m."""
    return p1() / 'p2' / 'm'


def research():
    return outside('TEXT_MASK_RESEARCH', 'the folder that holds the outside test sets and the downloaded clips')


def depth_anything():
    """(the Depth Anything V2 code folder, its small model's weights), for the depth cache."""
    return (outside('TEXT_MASK_DEPTH_CODE', "Depth Anything V2's repository"),
            outside('TEXT_MASK_DEPTH_WEIGHTS', 'depth_anything_v2_vits.pth'))
