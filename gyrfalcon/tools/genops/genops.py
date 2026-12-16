#!/usr/bin/env python3
"""Forwarding wrapper — kdp/ops/ops.json is THE authority.

KDP v0.0.1 moved the table, the generator and the generated artefacts into
kdp/. This path stays because renderer code and consumers still include
gyrfalcon/ops/generated/*; every file under gyrfalcon/ops is a byte-identical
compatibility mirror, regenerated and checked by the kdp generator.

    python3 gyrfalcon/tools/genops/genops.py             # write both trees
    python3 gyrfalcon/tools/genops/genops.py --check     # gate both trees

No table edit belongs here. Change kdp/ops/ops.json and run the kdp generator.
"""

import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
GYRFALCON_ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
KDP_GENERATOR = os.path.abspath(
    os.path.join(GYRFALCON_ROOT, "..", "kdp", "tools", "genops", "genops.py"))
KDP_ROOT = os.path.abspath(os.path.join(GYRFALCON_ROOT, "..", "kdp"))


def main():
    if not os.path.isfile(KDP_GENERATOR):
        sys.stderr.write("genops: missing KDP authority generator: %s\n" % KDP_GENERATOR)
        return 1
    command = [sys.executable, KDP_GENERATOR, "--mirror", GYRFALCON_ROOT]
    command.extend(sys.argv[1:])
    return subprocess.call(command, cwd=KDP_ROOT)


if __name__ == "__main__":
    sys.exit(main())
