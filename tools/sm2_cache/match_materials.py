"""Join observed draws to native materials and the shader cache, without guessing a variant."""

import argparse
import json
from pathlib import Path
import re


def stage(cache, digest, kind):
    if not isinstance(digest, str) or not re.fullmatch("[0-9a-f]{64}", digest):
        raise ValueError("Invalid program digest")
    meta = cache / (digest + ".meta")
    entries = dict(line.split("=", 1) for line in
                   meta.read_text("utf-8").splitlines() if "=" in line)
    if entries.get("target") != kind + "_6_0":
        raise ValueError("Wrong shader stage")
    with (cache / (digest + ".dxil")).open("rb") as stream:
        header = stream.read(32)
        if (len(header) != 32 or header[:4] != b"DXBC" or
                not any(header[4:20]) or
                int.from_bytes(header[24:28], "little") != stream.seek(0, 2)):
            raise ValueError("Missing or incomplete cache container")
    return digest


def identity(draw):
    fields = []
    for key, width in (("mat", 16), ("par_family", 16), ("state_20", 24),
                       ("first_texture", 16)):
        value = draw[key]
        if value is None and key in ("par_family", "first_texture"):
            fields.append(None)
        elif isinstance(value, str) and re.fullmatch(f"[0-9a-f]{{{width}}}", value):
            fields.append(value)
        else:
            raise ValueError("Invalid material field " + key)
    count = draw["layers"]
    if type(count) is not int or count < 0:
        raise ValueError("Invalid layer count")
    return (*fields, count)


def join(inventory, observations, cache):
    # A family or a material may have several scene-dependent variants.
    known = {}
    for draw in observations:
        key = identity(draw)
        pair = tuple(stage(cache, draw[kind], kind) for kind in ("vs", "ps"))
        known.setdefault(key, set()).add(pair)
    rows = []
    for page, draws in inventory["materials"].items():
        for draw in draws:
            choices = known.get(identity(draw), set())
            rows.append(dict(page=page, **draw, candidates=len(choices),
                             observed=next(iter(choices)) if len(choices) == 1 else None))
    return rows


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("inventory", type=Path)
    cli.add_argument("observations", type=Path)
    cli.add_argument("cache", type=Path)
    args = cli.parse_args()
    print(json.dumps(join(json.loads(args.inventory.read_text("utf-8")),
                          json.loads(args.observations.read_text("utf-8")),
                          args.cache)))
