"""Build the cjshopt page from the same descriptors as cjshopt --help."""

from pathlib import Path
import re

REGISTRY = Path("cjsh-core/src/builtin/cjshopt/cjshopt_registry.cpp")

# These defaults live outside the help strings.
DEFAULTS = {
    "style_def": "Built-in token styles. Use `preview` to inspect them or `--reset` to restore them.",
    "dialect": "`cjsh` by default. Choose `posix` (alias `sh`) or experimental `bash` for scripts.",
    "hint-delay": "0 milliseconds. Values above 5000 use 5000.",
    "line-wrap-marker": "`↵`. Use `''` to hide the marker.",
    "line-numbers-continuation": "`off`",
    "status-line-callback": "`off`",
    "agent-mode": "Enabled with Alt+A and no executor. See [agent setup](../how-to/editing.md#agent-assisted-command-writing).",
    "keybind": "`emacs`. See [key bindings](../how-to/editing.md#key-bindings) for profiles and actions.",
    "set-history-max": "1000 entries. Use 0 to 5000. Zero stops new writes. `HISTFILESIZE` sets a separate limit for the file.",
    "set-completion-max": "1000 entries. Use a positive integer.",
}


def render(root):
    source = (root / REGISTRY).read_text()
    body = source.split("commands = {", 1)[1].split("\n    };", 1)[0]
    entries = re.split(r'(?m)^\s*(?=cjshopt_toggle\(|\{"[-\w]+",\s*[\w:]+,\s*")', body)[1:]
    if not entries or len(entries) != len(re.findall(r'(?m)^        \S', body)):
        raise ValueError("Check the cjshopt registry format.")
    sections = {}
    for entry in entries:
        strings = re.findall(r'"([^"]*)"', entry)
        name = strings[0]
        if entry.startswith("cjshopt_toggle"):
            usage, description = "<on|off|status>", strings[2]
            choices = []
        else:
            usage, description = strings[2:4]
            choices = re.findall(r'\{"([-\w]+)",\s*"([^"]+)"', entry)
        match = re.search(r"\(default:? ([^)]+)\)|The default is ([^.]+)\.", description)
        if match:
            default = f"`{match[1] or match[2]}`"
            description = description.replace(match[0], "").strip().replace(" .", ".")
        elif name.startswith("generate-"):
            default = "Use the home directory. Keep existing files unless you specify `--force`."
        else:
            default = DEFAULTS[name]
        if name in {"history-preview", "completion-preview"}:
            description += " Use a positive integer for the row limit or `on` for all available rows."
        if name == "multiline-bottom-lines":
            description += " Use 0 to disable the margin."
        if name in sections:
            raise ValueError(f"Duplicate cjshopt command {name}.")
        section = [f"## {name}", description, f"`cjshopt {name} {usage}`",
                   f"**Default**  \n{default}"]
        if choices:
            section.append("\n".join(f"- `{key}` — {text}" for key, text in choices))
        sections[name] = "\n\n".join(section)
    return "\n\n".join(sections[name] for name in sorted(sections))


def on_page_markdown(markdown, page, config, **kwargs):
    if page.file.src_uri == "reference/cjshopt.md":
        return markdown + "\n\n" + render(Path(__file__).resolve().parents[2])
