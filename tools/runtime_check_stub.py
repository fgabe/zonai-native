"""Write the files tools/build_game.py --make-runtime-lib reads from a generation, for a CI runtime compile.

    python tools/runtime_check_stub.py work/ci-gen
    python tools/build_game.py --make-runtime-lib --gen work/ci-gen --expected work/ci-gen/expected.json ...

layout.json and layout.h hold the module load addresses, <module>/manifest.json lists no chunks (its table file is an empty placeholder), and expected.json the ExeFS hashes of the supported game profile
(config/games/hwaoi-update-196608.json); both are public identifiers, not game content. The runtime library compiled
with them is the one a player's install compiles, minus the generated game code.
"""
import json
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "recomp"))
import layout  # noqa: E402
# recomp/layout.py places the modules of HWAoI 196608 at these addresses (a local generation writes the same table).
LAYOUT = [{"name": "main", "base": "0x7000000000", "size": "0x29a0000"},
          {"name": "subsdk0", "base": "0x7002a00000", "size": "0x140000"},
          {"name": "sdk", "base": "0x7002c00000", "size": "0xff0000"}]


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    profile = json.loads((ROOT / "config/games/hwaoi-update-196608.json").read_text(encoding="utf-8"))
    hashes = {**profile["modules"], "main.npdm": profile["npdm_sha256"]}
    missing = [m["name"] for m in LAYOUT if m["name"] not in hashes]
    if missing:
        sys.exit(f"the game profile has no hash for {missing}")
    layout.write([(m["name"], int(m["base"], 16), int(m["size"], 16)) for m in LAYOUT], out)   # layout.json, layout.h
    for module in LAYOUT:   # read before the runtime-only branch; no chunks are compiled
        (out / module["name"]).mkdir(exist_ok=True)
        (out / module["name"] / "manifest.json").write_text('{"chunks": []}\n', encoding="utf-8")
        (out / module["name"] / f"{module['name']}_table.c").write_text("// placeholder: not compiled\n", encoding="utf-8")
    (out / "expected.json").write_text(json.dumps({"exefs_sha256": hashes}, indent=1) + "\n", encoding="utf-8")
    print(f"{out}: layout.json, layout.h, expected.json, empty module manifests")


if __name__ == "__main__":
    main()
