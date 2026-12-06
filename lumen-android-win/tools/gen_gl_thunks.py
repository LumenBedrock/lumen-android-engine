#!/usr/bin/env python3
# Generates src/gl_thunks.inc: one GLF(ret, name, (params), (args)) line per GLES 3.2 + extension entry point,
# parsed from the NDK's Khronos headers. Usage: gen_gl_thunks.py <ndk sysroot include dir> > gl_thunks.inc
import re, sys
inc = sys.argv[1]
seen, out = set(), []
for h in ["GLES3/gl32.h", "GLES2/gl2ext.h"]:
    for line in open(f"{inc}/{h}"):
        m = re.match(r"GL_APICALL\s+(.+?)\s*GL_APIENTRY\s+(\w+)\s*\((.*)\);", line.strip())
        if not m or m.group(2) in seen or "DebugMessageCallback" in m.group(2):  # callbacks would need reverse thunks
            continue
        ret, name, params = m.group(1).strip(), m.group(2), m.group(3).strip()
        seen.add(name)
        args = []
        if params not in ("", "void"):
            for i, p in enumerate(params.split(",")):
                p = re.sub(r"\[.*?\]", "", p).strip()
                a = re.findall(r"(\w+)\s*$", p)
                args.append(a[0] if a and len(p.split()) > 1 else f"a{i}")
        out.append(f"GLF({ret}, {name}, ({params}), ({', '.join(args)}))")
print("\n".join(out))
