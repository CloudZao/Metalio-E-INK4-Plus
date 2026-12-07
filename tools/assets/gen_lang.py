"""Read build-time language resources from main/assets/lang_home.cc."""

import argparse
import ast
import re
from pathlib import Path


def read_catalog(source: Path, macro: str, columns: int) -> list[tuple[str, ...]]:
    text = source.read_text(encoding="utf-8").replace("\\\n", "")
    match = re.search(r"^#define " + re.escape(macro) + r"\(X\)([^\n]*)", text, re.M)
    if match is None:
        raise ValueError("Missing language catalog: " + macro)
    literal = r'"(?:\\.|[^"\\])*"'
    value = literal + r"(?:\s*" + literal + r")*"
    pattern = r"X\(\s*(\w+)" + (r",\s*(" + value + r")") * columns + r"\s*\)"
    entries = [m.groups() for m in re.finditer(pattern, match[1])]
    if not entries or len(entries) != len(re.findall(r"\bX\(", match[1])):
        raise ValueError("Invalid language catalog: " + macro)
    names = [entry[0] for entry in entries]
    if len(names) != len(set(names)):
        raise ValueError("Duplicate language identifier in " + macro)
    return entries


def web_strings(source: Path) -> dict[str, tuple[str, str]]:
    entries = read_catalog(source, "LANG_WEB_STRING_LIST", 2)
    entries.extend(entry for entry in read_catalog(source, "LANG_STRING_LIST", 2)
                   if entry[0] in ("TRANSFER_WAITING", "TRANSFER_CANCELLING"))
    return {
        "@@" + name + "@@": (ast.literal_eval(zh), ast.literal_eval(en))
        for name, zh, en in entries
    }


def generate(source: Path, output: Path) -> None:
    lines = ["// Generated from main/assets/lang_home.cc; do not edit.", "#pragma once", ""]
    for name, value in read_catalog(source, "LANG_EXTERNAL_LITERAL_LIST", 1):
        lines.append("#define LangLiteral_" + name + " " + value)
    lines.extend(["", "#ifdef EBOOK_EMULATOR"])
    runtime = read_catalog(source, "LANG_STRING_LIST", 2)
    for name, _, en in runtime:
        lines.append("#define LangString_" + name + " " + en)
    _, home_zh, home_en = next(entry for entry in runtime if entry[0] == "BOOK_TOC_HOME")
    lines.append("#define LangBookHomeLabel(chinese) ((chinese) ? " + home_zh + " : " + home_en + ")")
    lines.extend(["#endif", ""])
    content = "\n".join(lines)
    output.parent.mkdir(parents=True, exist_ok=True)
    if not output.exists() or output.read_text(encoding="utf-8") != content:
        output.write_text(content, encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    generate(args.source, args.output)
