#!/usr/bin/env python3
"""Extract the DHT11 code of the first version from its src/main.c.

Copies the DHT_*_US timing defines and the dht_wait_level() and
dht_read_real() functions verbatim, so the check runs the original code,
not a re-typed copy. Usage: extract.py OLD_MAIN_C OUT_C
"""
import re
import sys

src = open(sys.argv[1], encoding="utf-8").read()
defs = re.findall(r"^#define DHT_(?:RESP|BIT)_\w+.*$", src, re.M)
start = src.index("static int dht_wait_level")
read_start = src.index("int dht_read_real")
end = src.index("\n}", read_start) + 2
out = ["// Extracted verbatim from " + sys.argv[1], '#include "zephyr_mock.h"', ""]
out += defs + ["", src[start:end], ""]
open(sys.argv[2], "w", encoding="utf-8").write("\n".join(out))
