"""Select the existing E: CUDA build for Text Mask only. No package installation or system changes."""
from env44 import *
assert 'torch' not in sys.modules
os.environ.update(CUDA_CACHE_PATH=str(W/'cudaY'),TRITON_CACHE_DIR=str(W/'tritonY'),TORCH_EXTENSIONS_DIR=str(W/'extensionsY'),TORCH_HOME=str(W/'torch'),XDG_CACHE_HOME=str(W/'cache'),TORCHINDUCTOR_CACHE_DIR=str(W/'torch-cache'))
site=Path('E:/ApolloDev/venvs/artistic-policy/Lib/site-packages')
# env44 already loaded and pinned NumPy, ONNX and Pillow. Resolve the existing torch package, then restore sys.path.
sys.path.insert(0,str(site))
try:
    import torch
finally:
    sys.path.pop(0)
assert Path(torch.__file__).is_relative_to(site) and torch.__version__=='2.11.0+cu128'
assert np is sys.modules['numpy'] and PIL is sys.modules['PIL'] and onnx is sys.modules['onnx']
def identity():
    return {name:dict(file=str(mod.__file__),version=mod.__version__) for name,mod in [('torch',torch),('numpy',np),('PIL',PIL),('onnx',onnx)]}
