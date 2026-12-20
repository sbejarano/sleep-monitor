# Mimics the Arduino IDE step that adds a prototype for every function above the first function,
# so a type used in a signature but defined later ("'X' does not name a type") shows up before flashing.
# Usage: python3 ide_prototypes.py ../wrist_c5.ino > /tmp/sketch.cpp, then compile /tmp/sketch.cpp.
import re, sys
s = open(sys.argv[1]).read().split('\n')
pat = re.compile(r'^((?:static )?(?:inline )?[A-Za-z_][A-Za-z0-9_<>:*& ]*?\s\**[A-Za-z_][A-Za-z0-9_]*\(.*?\))\s*\{')
protos, first = [], None
for i, l in enumerate(s):
    m = pat.match(l)
    if m:
        first = i if first is None else first
        protos.append(m.group(1) + ';')
print('#include "Arduino.h"\n' + '\n'.join(s[:first] + protos + s[first:]))
