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
CHECKPOINT = HERE / 'weights' / 'text_mask_small_a13_step16000.pt'
PLATES_WITH_TEXT = HERE / 'plates_with_text.json'
PACKAGED = HERE.parents[1] / 'src_assets' / 'windows' / 'assets' / 'models'
# The publisher's weights with the batch normalization kept apart; only the MASK_BN=1 trial reads them.
BN_WEIGHTS = Path(os.environ.get('TEXT_MASK_BN_WEIGHTS', HERE / 'weights' / 'PP-OCRv6_small_det.safetensors'))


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
