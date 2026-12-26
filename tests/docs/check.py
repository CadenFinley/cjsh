"""Check the rendered site, including links that MkDocs cannot see in templates."""

import json
import re
from pathlib import Path
from urllib.parse import unquote, urljoin, urlsplit

from bs4 import BeautifulSoup

root = Path("docs/site").resolve()
isocline_url = "https://github.com/cjshell/isocline"
for source in ("src/edit/editline_help.c", "src/isocline.h"):
    assert isocline_url in (Path("cjsh-isocline") / source).read_text(), source
base = "https://cjshell.github.io/cjsh/"
pages = {path: BeautifulSoup(path.read_text(), "html.parser") for path in root.rglob("*.html")}
ids = {path: {tag["id"] for tag in page.select("[id]")} for path, page in pages.items()}
targets = set()
releases = pages[root / "changelog/index.html"].select(".changelog h2[id]")
latest = next((h for h in releases if re.match(r"^\d.* - \d{4}-\d{2}-\d{2}$", h.text)), None)
assert latest, "Add a dated release to the changelog."
version = "v" + latest.text.split(" - ")[0]
release_url = base + "changelog/#" + latest["id"]

for path, page in pages.items():
    page_url = base + path.relative_to(root).as_posix()
    links = page.select("header a.release[href]")
    assert len(links) == 1 and links[0].text.strip() == version, (path, version)
    assert urljoin(page_url, links[0]["href"]) == release_url, (path, release_url)
    for tag in page.select("[href], [src], object[data], [data-recording], [data-guide], [data-module]"):
        for attr in ("href", "src", "data", "data-recording", "data-guide", "data-module"):
            if not tag.has_attr(attr):
                continue
            link = tag[attr]
            url = urlsplit(urljoin(page_url, link))
            if url.netloc != urlsplit(base).netloc:
                continue
            assert url.path.startswith("/cjsh/"), (path, link)
            dest = (root / unquote(url.path.removeprefix("/cjsh/"))).resolve()
            if dest.is_dir():
                dest /= "index.html"
            assert dest.is_relative_to(root) and dest.is_file(), (path, link)
            if url.fragment and dest in pages:
                assert unquote(url.fragment) in ids[dest], (path, link)
            targets.add((dest, url.fragment))

assert pages[root / "how-to/editing/index.html"].find("a", href=isocline_url)
home = pages[root / "index.html"]
assert home.select_one('link[rel="canonical"]')["href"] == base
recordings = {Path(tag["data-recording"]).name for tag in home.select("[data-recording]")}
assets = {path.name for path in Path("docs/src/demos").glob("*.svg")}
assert recordings == assets, recordings ^ assets


def pass_rate(score):
    match = re.search(r"(\d+) / (\d+) \((\d+\.\d%)\)$", score.replace(",", ""))
    assert match, score
    passed, total, rate = match.groups()
    assert rate == f"{int(passed) / int(total):.1%}", score
    return rate


compatibility = pages[root / "reference/language-compatibility/index.html"]
scores = compatibility.find(id="conformance-tests").find_next("table")
readme = unquote(Path("README.md").read_text())
for row in scores.select("tbody tr"):
    dialect, oils, reference, yash = [cell.get_text(strip=True) for cell in row.select("td")]
    label = f"{dialect.split()[0]} mode vs {reference.split()[0]}"
    rates = f"{pass_rate(oils)} vs {pass_rate(reference)}"
    assert f"img.shields.io/badge/{label}-{rates}-" in readme, label
    if yash != "No yash suite":
        pass_rate(yash)

index = json.loads((root / "search/search_index.json").read_text())
locations = {doc["location"] for doc in index["docs"]}
for name in ("builtins", "cjshopt"):
    article = pages[root / "reference" / name / "index.html"].article
    headings = article.select("h2")
    assert headings and "```" not in article.text, name
    label = "Exit status" if name == "builtins" else "Default"
    assert len(article.find_all("strong", string=label)) == len(headings), name
    if name == "builtins":
        examples = article.select(".language-sh pre code")
        assert len(examples) == len(headings), "Include one example for each builtin."
        for heading, example in zip(headings, examples):
            assert example.find_previous("h2") is heading and example.text.strip(), heading.text
    for heading in headings:
        location = f"reference/{name}/#{heading['id']}"
        assert location in locations, location
    print(f"Verified {len(headings)} searchable {name} entries.")

print(f"Verified {len(pages)} pages, {len(targets)} local destinations and {len(recordings)} recordings.")
