# Making and installing the game

A script builds the app (VPK) and the game's data on your computer, from your own disc. Please keep the files it makes to yourself: they contain the game.

## You need
- **The disc**: Zone of the Enders, European version (SLES-50111, version 1.00), as an `.iso` of a disc you own. The American one does not work yet
- **A PS Vita that runs homebrew**, with [VitaShell](https://github.com/TheOfficialFloW/VitaShell), "unsafe homebrew" allowed in the HENkaku settings,
  `libshacccg.suprx` in `ur0:data/`, and 1 GB free (2 GB if you copy the zip and unpack it there)
- Better with it, not required: the CapUnlocker plugin. The game then uses the fourth core, too
- **A computer** with Python 3.11 or newer. The app itself can only be built on Linux (on Windows: WSL, not tried yet)
- [VitaSDK](https://vitasdk.org), with `VITASDK` set to its folder

## Make it
```
git clone https://github.com/SaNch0sE/zote-vita-recomp
cd zote-vita-recomp
python3 -m venv venv && . venv/bin/activate
pip install -r docs/zoe/requirements.txt
python3 zoe.py check
python3 zoe.py all "path/to/your disc.iso"
```
`check` says what is still missing. `all` took about ten minutes on a PC with 16 threads, running 10 compilers
at a time. It uses 5 of every 8 threads unless you say otherwise: `--jobs 6` runs six at a time and takes longer. It leaves in `out/`:

| | |
| --- | --- |
| `zone-of-the-enders-0.1.0.vpk` | the app |
| `zoe-vita-data-0.1.0.zip` | the game's files and its movies, 0.9 GB. The disc has 1.9 GB: the old movie pictures are left out, because the movies are converted |
| `zoe-vita/` | the same files, not packed |

If it stops, start it again: the files it finished are kept. `python3 zoe.py data` and `python3 zoe.py vpk` make one of the two.

## Install it
1. Copy the VPK to the Vita and install it with VitaShell. It asks once more because the app needs extended permissions (it asks the
   system which Vita it is, for the size of the rear touch panel).
2. Unpack the zip to `ux0:data/`, or copy the folder `zoe-vita` there. There must be a file `ux0:data/zoe-vita/disc/ZOE.DAT`.
   By FTP or USB the folder is quicker than the zip.
3. Start it. The first start makes the shaders, so new effects may stutter once.

If a file is missing or was not copied completely, the game says which. The complete `ZOE.DAT` of the disc works in place of the shorter one, too.

## Controls
As on the PS2, except: **L** lock on, **R** dash, **hold the rear touch panel** guard, **left third of the screen** cancel lock-on.
More: [04-controls.md](04-controls.md).

## Your saves
`ux0:data/zoe-vita/mc`. A new VPK or data folder leaves them alone; deleting `ux0:data/zoe-vita` deletes them.

## If something goes wrong
[Make an issue](https://github.com/SaNch0sE/zote-vita-recomp/issues) with `ux0:data/zoe-vita/log.txt` and where in the game it was. If you have
started the game again since, it is `log_before.txt`.

## Settings
None are needed. A file `ux0:data/zoe-vita/args.txt` can change some, one on each line:

| Line | |
| --- | --- |
| `--wide 0` | 4:3 instead of 16:9 |
| `--core3 0` | leaves the fourth core alone |
| `--clock 0` | leaves the clocks alone (normally 444 MHz, GPU 222) |
