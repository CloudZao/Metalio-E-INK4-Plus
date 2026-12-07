#!/usr/bin/env python3
"""Apply maintained defaults before IDF evaluates Kconfig, without timestamp churn."""

import argparse
import hashlib
import json
from pathlib import Path
import re


OPTION = re.compile(r"^(CONFIG_\w+)=.*$|^# (CONFIG_\w+) is not set$")


def write_changed(path, text):
    if not path.exists() or path.read_text(encoding="utf-8") != text:
        path.write_text(text, encoding="utf-8")


def signature(config, defaults):
    digest = hashlib.sha256()
    for path in [Path(__file__), *defaults]:
        digest.update(str(path.resolve()).encode("utf-8"))
        digest.update(path.read_bytes())
    return {"defaults": digest.hexdigest(),
            "config": hashlib.sha256(config.read_bytes()).hexdigest() if config.exists() else None}


def synchronize(config, defaults, state):
    current = signature(config, defaults)
    if state.exists() and json.loads(state.read_text(encoding="utf-8")) == current:
        return
    options = {}
    for path in defaults:
        for line in path.read_text(encoding="utf-8").splitlines():
            match = OPTION.fullmatch(line)
            if match:
                options[match.group(1) or match.group(2)] = line
    original = config.read_text(encoding="utf-8") if config.exists() else ""
    # IDF regenerates deprecated aliases; stale aliases must not undo canonical values.
    original = original.split("# Deprecated options for backward compatibility", 1)[0]
    lines = []
    for line in original.splitlines():
        match = OPTION.fullmatch(line)
        if match and (match.group(1) or match.group(2)) in options:
            if lines and lines[-1].startswith("# default:"):
                lines.pop()
            continue
        lines.append(line)
    text = "\n".join(lines).rstrip() + "\n\n" + "\n".join(options.values()) + "\n"
    config.parent.mkdir(parents=True, exist_ok=True)
    write_changed(config, text.lstrip("\n"))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=["sync", "record"])
    parser.add_argument("--config", type=Path, required=True)
    parser.add_argument("--state", type=Path, required=True)
    parser.add_argument("defaults", type=Path, nargs="+")
    args = parser.parse_args()
    if args.action == "sync":
        synchronize(args.config, args.defaults, args.state)
    else:
        write_changed(args.state, json.dumps(signature(args.config, args.defaults), sort_keys=True) + "\n")


if __name__ == "__main__":
    main()
