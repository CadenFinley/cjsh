# Playground

Run a cjsh builtin in your browser. Edit the command or choose an example, then press ++enter++.

<form class="playground" data-module="../assets/playground.wasm">
  <div class="examples" aria-label="Examples" role="group">
    <button type="button">echo -e 'one\ntwo'</button>
    <button type="button">echo --help</button>
    <button type="button">true</button>
    <button type="button">false</button>
  </div>
  <div class="command-line">
    <label for="command" aria-hidden="true">❯</label>
    <input id="command" aria-label="Command" value="echo -e 'Hello,\ncjsh'" maxlength="1024" required spellcheck="false" autocomplete="off" autocapitalize="off">
    <button type="submit" disabled>Run</button>
  </div>
  <div role="status">
    <pre></pre>
    <output for="command">Loading cjsh…</output>
  </div>
</form>
<script type="module" src="../assets/playground.js"></script>

## What to try

- Remove `-e` from the [echo](reference/builtins.md#echo) example. Compare how the two commands print `\n`.
- Run [true](reference/builtins.md#true) and [false](reference/builtins.md#false). Both leave the output empty. Compare their exit statuses.
- Try `echo -e '\x43\x4a'` to print two characters from hexadecimal values.

## How it works

The playground runs the cjsh implementations of `echo`, `true`, and `false` with WebAssembly.
It accepts literal words and single- or double-quoted arguments. It has no access to your files or environment.

For variables, pipelines, scripts, and external programs, [start a local session](how-to/quick-start.md).
