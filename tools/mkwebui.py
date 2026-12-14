#!/usr/bin/env python3
"""Generate src/webui.h (the page served at GET /) from src/webui.html.

    python3 tools/mkwebui.py src/webui.html src/webui.h          write the header
    python3 tools/mkwebui.py --check src/webui.html src/webui.h  exit 1 if the header is stale

Edit webui.html, never webui.h.  Both are committed, so a build needs no python.
Leading indentation and blank lines are dropped (the page lives in flash); line breaks
are kept, so the script does not depend on semicolon insertion across joined lines.
"""
import sys


def c_literal(line):
    s = line.replace("\\", "\\\\").replace('"', '\\"')
    s = s.replace("??", "?\\?")          # never form a trigraph
    return '"' + s + '\\n"'


def generate(html):
    lines = [l.strip() for l in html.splitlines()]
    body = "\n".join(c_literal(l) for l in lines if l)
    return ("/* webui.h - embedded single page served at GET /\n"
            " * GENERATED from src/webui.html by tools/mkwebui.py - do not edit (make webui) */\n"
            "#ifndef AE_WEBUI_H\n#define AE_WEBUI_H\n"
            "static const char WEBUI_HTML[] =\n" + body + ";\n#endif\n")


def main(argv):
    check = "--check" in argv
    args = [a for a in argv if a != "--check"]
    if len(args) != 2:
        sys.stderr.write(__doc__)
        return 2
    src, dst = args
    with open(src, encoding="utf-8") as f:
        out = generate(f.read())
    if check:
        try:
            with open(dst, encoding="utf-8") as f:
                cur = f.read()
        except OSError:
            cur = None
        if cur != out:
            sys.stderr.write("%s is stale: run 'make webui'\n" % dst)
            return 1
        return 0
    with open(dst, "w", encoding="utf-8", newline="\n") as f:
        f.write(out)
    print("%s: %d bytes of HTML" % (dst, len(out.encode("utf-8"))))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
