#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Jimmy Chen
# SPDX-License-Identifier: GPL-3.0-or-later
"""Export the current Chinese and English TeX manuals to Markdown. Add --pdf to typeset both with XeLaTeX."""
import argparse
import re
import shutil
import stat
import subprocess
import tempfile
from collections import deque
from pathlib import Path

MANUAL_DIR = Path(__file__).resolve().parent
SYMBOLS = {
    "rightarrow": "→", "Rightarrow": "⇒", "leftarrow": "←", "uparrow": "↑",
    "downarrow": "↓", "rightleftharpoons": "⇌", "geq": "≥", "leq": "≤",
    "times": "×", "pm": "±", "angle": "∠", "oplus": "⊕", "ominus": "⊖",
    "ldots": "…", "pi": "π", "alpha": "α", "beta": "β", "delta": "δ", "eta": "η", "bullet": "•",
    "checkmark": "✓", "ddag": "‡", "textcopyright": "©", "textasciitilde": "~",
    "textasciicircum": "^", "textbackslash": "\\", "textless": "<", "textgreater": ">",
}
SCRIPTS = {"sub": ("0123456789+-", "₀₁₂₃₄₅₆₇₈₉₊₋"), "sup": ("0123456789+-n", "⁰¹²³⁴⁵⁶⁷⁸⁹⁺⁻ⁿ")}
CONTROL = re.compile(r"\\([A-Za-z]+\*?|.)")


class UnclosedGroup(ValueError):
    pass


def group(text, pos):
    """Read a balanced TeX argument, including nested groups and escaped braces."""
    while pos < len(text) and text[pos].isspace():
        pos += 1
    if text[pos:pos + 1] != "{":
        raise ValueError(f"Expected a TeX argument near {text[pos:pos+45]!r}")
    start, depth = pos + 1, 1
    pos = start
    while pos < len(text):
        if text[pos] == "\\":
            pos += 2
            continue
        if text[pos] == "{":
            depth += 1
        elif text[pos] == "}":
            depth -= 1
            if not depth:
                return text[start:pos], pos + 1
        pos += 1
    raise UnclosedGroup(f"Unclosed TeX group near {text[start:start+45]!r}")


def script_text(kind, content):
    digits, glyphs = SCRIPTS[kind]
    if all(c in digits for c in content):
        return content.translate(str.maketrans(digits, glyphs))
    return f"<{kind}>{content}</{kind}>"


def backticks(text, minimum=1):
    return "`" * max(minimum, 1 + max((len(x) for x in re.findall(r"`+", text)), default=0))


def inline(text, literal=False, math=False):
    out = []
    pos = 0
    while pos < len(text):
        ch = text[pos]
        if ch == "{":
            content, pos = group(text, pos)
            out.append(inline(content, literal, math))
            continue
        if ch == "$":
            end = re.search(r"(?<!\\)\$", text[pos + 1:])
            if not end:
                raise ValueError("Unclosed inline math: " + text[pos:])
            formula = text[pos + 1:pos + 1 + end.start()]
            try:
                out.append(inline(formula, literal, math=True))
            except ValueError:
                out.append("$" + formula + "$")
            pos += end.end() + 1
            continue
        if math and ch in "_^":
            if text[pos + 1:pos + 2] == "{":
                arg, pos = group(text, pos + 1)
            else:
                arg, pos = text[pos + 1:pos + 2], pos + 2
            out.append(script_text("sub" if ch == "_" else "sup", inline(arg, True, True)))
            continue
        if ch != "\\":
            if ch == "~" and not literal:
                out.append("\N{NO-BREAK SPACE}")
            else:
                out.append("−" if math and ch == "-" else ch)
            pos += 1
            continue

        token = CONTROL.match(text, pos)
        if token is None:
            raise ValueError("Incomplete TeX command")
        cmd, pos = token.group(1), token.end()
        if len(cmd) == 1 and cmd in r"%&#_${}":
            out.append(cmd)
        elif cmd in SYMBOLS:
            out.append(SYMBOLS[cmd])
            if text[pos:pos+2] == "{}":
                pos += 2
        elif cmd in ("color", "vspace", "vspace*"):
            _, pos = group(text, pos)
        elif cmd in ("allowbreak", "par", "bfseries", "Huge", "large", "small", "centering", "vfill", "keysym"):
            if text[pos:pos+2] == "{}":
                pos += 2
            while pos < len(text) and text[pos] == " ":
                pos += 1
        elif cmd in ("textbf", "textit", "emph", "texttt", "mathrm", "text", "textsuperscript", "textsubscript"):
            arg, pos = group(text, pos)
            is_script = cmd in ("textsuperscript", "textsubscript")
            value = inline(arg, literal or cmd == "texttt" or is_script, math)
            if is_script:
                value = script_text("sup" if cmd == "textsuperscript" else "sub", value)
            elif not literal and cmd == "texttt":
                fence = backticks(value)
                pad = " " if value.startswith("`") or value.endswith("`") else ""
                value = fence + pad + value + pad + fence
            elif not literal and cmd in ("textbf", "textit", "emph"):
                mark = "**" if cmd == "textbf" else "*"
                value = mark + value + mark
            out.append(value)
        else:
            raise ValueError(f"Unsupported TeX command: {token.group()}")
    return "".join(out)


def table(lines):
    # Each row ends with a double backslash. Ignore column geometry and retain all cells.
    content = " ".join(line for line in lines if line not in
                       (r"\toprule", r"\midrule", r"\bottomrule", r"\endhead"))
    content = re.sub(r"\\rowcolor\{[^}]*\}", "", content)
    rows = []
    for row in re.split(r"\\\\", content):
        if row.strip():
            cells = [inline(c.strip()).replace("|", r"\|") for c in re.split(r"(?<!\\)&", row)]
            rows.append(cells)
    if not rows or any(len(cells) != len(rows[0]) for cells in rows):
        raise ValueError("Inconsistent number of columns in longtable")
    rows.insert(1, ["---"] * len(rows[0]))
    return "\n".join("| " + " | ".join(cells) + " |" for cells in rows)


def convert(source):
    body = re.search(r"(?m)^\s*\\begin\{document\}(.*?)^\s*\\end\{document\}", source, re.S)
    if not body:
        raise ValueError("Expected a complete document between \\begin{document} and \\end{document}")
    lines = deque(body[1].splitlines())
    blocks, environments, lists, list_rows, pending = [], [], [], [], []

    def flush():
        if pending:
            rendered = inline(" ".join(pending)).strip()
            if rendered:
                if lists:
                    if not list_rows:
                        raise ValueError("Text before first list item")
                    list_rows[-1] += rendered
                else:
                    blocks.append(rendered)
            pending.clear()

    def keep_remainder(rest):
        if rest.strip():
            lines.appendleft(rest)

    def argument(rest):
        """Allow manual line wrapping within a structured command argument."""
        while True:
            if rest.strip():
                try:
                    value, end = group(rest, 0)
                    return value, rest[end:]
                except UnclosedGroup:
                    pass
            if not lines:
                raise ValueError("Incomplete TeX argument: " + rest[:50])
            rest += " " + uncomment(lines.popleft()).strip()

    def until(end, verbatim=False):
        result = []
        while lines:
            raw = lines.popleft()
            line = raw if verbatim else uncomment(raw)
            if verbatim and line.strip() == end:
                return result
            if not verbatim and end in line:
                before, after = line.split(end, 1)
                if before.strip():
                    result.append(before.strip())
                keep_remainder(after)
                return result
            result.append(line if verbatim else line.strip())
        raise ValueError("Missing " + end)

    while lines:
        line = uncomment(lines.popleft()).strip()
        if not line:
            # A blank line within an item continues the same Markdown list.
            if lists and pending:
                flush()
                list_rows[-1] += "\n\n" + "    " * len(lists)
            else:
                flush()
            continue
        env = re.match(r"\\(begin|end)\{(\w+)\}", line)
        if env:
            flush()
            name, rest = env[2], line[env.end():]
            if env[1] == "end":
                if not environments or environments.pop() != name:
                    raise ValueError(f"Unexpected end of {name}")
                if name in ("enumerate", "itemize"):
                    lists.pop()
                    if not lists:
                        blocks.append("\n".join(list_rows))
                        list_rows.clear()
            elif name == "Verbatim":
                if rest.strip():
                    raise ValueError("Unexpected content after Verbatim opener")
                code = "\n".join(until(r"\end{Verbatim}", verbatim=True))
                fence = backticks(code, 3)
                blocks.append(f"{fence}bash\n{code}\n{fence}")
            elif name == "longtable":
                _, rest = argument(rest)
                keep_remainder(rest)
                blocks.append(table(until(r"\end{longtable}")))
                continue
            elif name == "tipbox":
                keep_remainder(rest)
                blocks.append("> " + inline(" ".join(until(r"\end{tipbox}"))))
                continue
            else:
                if name not in ("titlepage", "minipage", "center", "enumerate", "itemize"):
                    raise ValueError(f"Unsupported TeX environment: {name}")
                environments.append(name)
                if name == "minipage":
                    _, rest = argument(rest)
                if name in ("enumerate", "itemize"):
                    lists.append(1 if name == "enumerate" else 0)
            keep_remainder(rest)
            continue

        cmd = CONTROL.match(line)
        name = cmd[1] if cmd else ""
        rest = line[cmd.end():] if cmd else line
        if name == "item":
            flush()
            if not lists:
                raise ValueError("List item outside of a list")
            count = lists[-1]
            mark = f"{count}." if count else "-"
            if count:
                lists[-1] += 1
            list_rows.append("    " * (len(lists) - 1) + mark + " ")
            pending.append(rest.strip())
        elif name.rstrip("*") in ("section", "subsection", "subsubsection"):
            flush()
            heading, rest = argument(rest)
            blocks.append("#" * (2 + name.count("sub")) + " " + inline(heading))
            keep_remainder(rest)
        elif name == "includegraphics":
            flush()
            rest = re.sub(r"^\s*\[[^\]]*\]", "", rest)
            path, rest = argument(rest)
            blocks.append(f"![{Path(path).stem}]({path})")
            keep_remainder(re.sub(r"^\\\\(?:\[[^\]]*\])?", "", rest))
        elif name in ("vspace", "vspace*", "setlength"):
            _, rest = argument(rest)
            if name == "setlength":
                _, rest = argument(rest)
            keep_remainder(rest)
        elif name in ("newpage", "tableofcontents", "centering", "vfill", "par"):
            flush()
            keep_remainder(rest)
        elif line == r"{\small":
            flush()
            environments.append("small")
        elif line == "}" and environments and environments[-1] == "small":
            flush()
            environments.pop()
        elif re.match(r"\{\\(?:Huge|large|small)\b", line):
            flush()
            text, rest = argument(line)
            prefix = "# " if text.startswith(r"\Huge") else ""
            blocks.append(prefix + inline(text).strip())
            keep_remainder(rest)
        else:
            pending.append(line)
    flush()
    if environments:
        raise ValueError("Unclosed environment: " + environments[-1])
    return "\n\n".join(block for block in blocks if block) + "\n"


def uncomment(line):
    """A percent sign starts a TeX comment unless escaped by an odd number of backslashes."""
    match = re.search(r"(?<!\\)(?:\\\\)*%", line)
    return line[:match.end() - 1] if match else line


def publish(path, data):
    """Only replace completed output. Leave an identical existing file untouched."""
    if path.exists() and path.read_bytes() == data:
        return
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as file:
        staged = Path(file.name)
    try:
        staged.write_bytes(data)
        staged.chmod(stat.S_IMODE(path.stat().st_mode) if path.exists() else 0o644)
        staged.replace(path)
    finally:
        staged.unlink(missing_ok=True)


def manuals(directory):
    cmake = (directory.parents[1] / "CMakeLists.txt").read_text(encoding="utf-8")
    declaration = re.search(r"^\s*project\s*\(\s*jchemdraft\s+VERSION\s+([0-9]+(?:\.[0-9]+)*)\b",
                            cmake, re.IGNORECASE | re.MULTILINE)
    if not declaration:
        raise ValueError("Could not read the JChemDraft project version from CMakeLists.txt")
    return [directory / f"JChemDraft_{language}_Manual_{declaration[1]}.tex" for language in ("CN", "EN")]


def export(directory, pdf):
    sources = manuals(directory)
    outputs = {}
    for tex in sources:
        try:
            outputs[tex.with_suffix(".md")] = convert(tex.read_text(encoding="utf-8")).encode("utf-8")
        except ValueError as error:
            raise ValueError(f"{tex.name}: {error}") from error
    if pdf:
        if not shutil.which("xelatex"):
            raise ValueError("XeLaTeX is required for --pdf")
        with tempfile.TemporaryDirectory() as build_dir:
            for tex in sources:
                command = ["xelatex", "-halt-on-error", "-interaction=nonstopmode",
                           "-output-directory=" + build_dir, tex.name]
                for _ in range(3):
                    subprocess.run(command, cwd=directory, check=True)
                target = tex.with_suffix(".pdf")
                outputs[target] = (Path(build_dir) / target.name).read_bytes()
    for target, data in outputs.items():
        publish(target, data)
        print(target.name)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pdf", action="store_true", help="also build both PDFs with XeLaTeX")
    args = parser.parse_args()
    try:
        export(MANUAL_DIR, args.pdf)
    except (ValueError, OSError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"{parser.prog}: {error}\n")


if __name__ == "__main__":
    main()
