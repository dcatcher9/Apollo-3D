# Aster45 training

The shipped [checkpoint](../weights/text_mask_simple_Aster45_161334d291f8.pt) comes from
`fit45/background/04096/state.pt`. This is the eighth 512-step snapshot of a 20,480-step
arm. The final `net.pt` is a different model.

[fit45.py](original/data45/fit45.py) resumes C4096 at optimizer step 10,496 with both
AdamW groups and CPU and CUDA RNG states. The background arm expands the background
pool and keeps the control text schedule. Each batch contains five matched pairs
and two real samples. [mixedY.py](original/data44/mixedY.py) runs each resolution
separately and reduces all four losses in the original sample order.

## What was recovered

`original/` preserves training source from the archived mask-1211 edits, including
the checkpointed Simple backbone, sampling, label checks, rendering, split checks,
training, resume and audit. The reconstructed [lock.json](lock.json) matches the
SHA-256 embedded in the shipped checkpoint. It pins the trainer, serial launcher,
audit script, schedule, pilot, split and starting state. Other recovered files
do not all have independent recorded hashes. Keep the original bytes intact.

`restore.py` and `pack.py` are new utilities. The latter implements the two original
packaging commands. After saving the plain model, they halve the last pre-ReLU
convolution's weights and bias and double the next convolution's weights.

## Verify without training data

From the repository root, use PyTorch 2.11.0 (original build `2.11.0+cu128`).
The check runs on CPU. It reverses the scaling, checks the unscaled SHA-256,
repackages the checkpoint and compares every byte and the runtime provenance.

```powershell
$torch = 'E:\ApolloDev\venvs\artistic-policy\Scripts\python.exe'
& $torch -B tools/text_mask/aster45/pack.py
```

## Restore the original workspace

A full replay requires external inputs missing from this checkout. These include
the sealed round 44 data and ledgers, reviewed source images and masks, round 45
review records, fonts, the pilot board and manifests, and the C4096 files
`dose40/L/s4096.pt` and `dose40/L/net4096.pt` under the tempo directory.
The shipped weights lack the starting optimizer and RNG states.

The following commands use the recorded Windows paths. Restore reads the
historical shared modules from Git commit `e7a4a3ace` (requires its history),
checks the model source and backbone hashes and refuses to overwrite differing
files. It installs only code and the backbone. The original scripts check
absolute paths, runtime fingerprints, prior seals, available GPU memory and
data hashes. Use an isolated workspace with the original inputs in place.

```powershell
$root = 'E:\Git\Repo\Apollo-3D\cmake-build-relwithdebinfo\mask-1211'
& $torch -B tools/text_mask/aster45/restore.py $root
$y = "$root\fusion\sequence\native-pair\video-next\fullframe\diverse\ornament\xr\study\phase2\phase3\motion\still\select\arena\tempo"
$d = "$root\data45"
$env:TEMP = $env:TMP = $env:TMPDIR = $d
$env:PYTHONIOENCODING = 'utf-8'
$env:OPENBLAS_NUM_THREADS = '1'
$py = 'E:\ApolloDev\modelopt-py312\Scripts\python.exe'
& $py -B -u "$d\serial45.py" $y test
if ($LASTEXITCODE -ne 0) { throw 'Training preflight failed' }
& $py -B -u "$d\serial45.py" $y run
```

The test mode performs 24 updates per arm and restores at step 12. Run mode
trains all four arms. The original preparation sequence from reviewed inputs
used `screenMerge45 abc`, `priorReplay45`, `targets45`, `pool45 abc`, `proposal45 abc`,
`lossAudit45 abc`, `match45 abc`, `pilot45`, `overlap45 abc`, `comparePool45 abc`,
`auditTrain45` and `lockSplit45`. Each script takes the tempo path first.
Human review and holdout records are external prerequisites.

To package the exact original selected state if recovered, run the following.
The command checks the original state, lock and both model hashes before writing.

```powershell
& $torch -B tools/text_mask/aster45/pack.py --run "$d\fit45" --output "$d\Aster45R.pt"
```
