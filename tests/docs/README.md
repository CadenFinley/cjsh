# Website tests

Run these commands from the repository root. Use Python 3.13, Node.js 24, and Docker.

```sh
python3 -m pip install -r docs/requirements.txt
bash .github/scripts/playground/build.sh
mkdocs build --strict --config-file docs/mkdocs.yml
python3 tests/docs/check.py
npm ci --prefix tests/docs --ignore-scripts
bash tests/docs/run-linux.sh
```

Rebuild the site after you change pages, hooks, or assets.
Rebuild the playground before the site after you change the shell source. The script needs Emscripten 7.0.5 or Docker.
Playwright serves the build at `http://127.0.0.1:4173/cjsh/` during each run.
The container uses the same path as GitHub Pages and has no external network access.

| Check | Coverage |
| --- | --- |
| Static | Local links, fragments, recordings, version links, generated examples, defaults, and search entries |
| Interactions | Search, navigation, installation tabs, release history, theme persistence, recordings, reduced motion, and a playground session in Chromium, Firefox, and WebKit |
| Accessibility | Axe checks each page in both themes in Chromium. It also checks the open mobile drawer and recording dialog. |
| Screenshots | Chromium compares the homepage and quick start at desktop and mobile sizes in both themes. |

## Run part of the suite

Pass Playwright filters to the script. For example, run the search tests in Firefox.

```sh
bash tests/docs/run-linux.sh interactions --project=firefox -g search
```

For faster checks without Docker, install the browsers on your machine.
Run the interaction and accessibility tests with the local browsers.

```sh
(cd tests/docs && npx playwright install chromium firefox webkit)
npm --prefix tests/docs test -- interactions accessibility
```

## Review failures

The documentation workflow blocks deployment if any check fails.
Download the `docs-test-results` artifact for browser failures. CI keeps it for seven days.
Local runs save failure details under `tests/docs/test-results/`.

Compare the expected, actual, and difference images before you accept a visual change.
The screenshot tests use a fixed version label and the paused demo frame.
The static tests check the release number against the changelog.

After an intentional layout change, regenerate the screenshots in the Linux container.
Review the changed PNG files in `tests/docs/screenshots/` before you commit them.

```sh
bash tests/docs/run-linux.sh visual --update-snapshots
bash tests/docs/run-linux.sh visual
```

When you upgrade Playwright, match the image tag in `run-linux.sh` to the version in `package.json`.
Update the lockfile and review the screenshots again.
