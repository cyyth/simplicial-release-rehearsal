// The reStructuredText of the built-in toolkits' folders as Markdown (web/scripts/rst.ts), and the toolkits' docs hub
// carrying it (sourceProse): every .rst of engine/toolkit/src converts, and a package's page and a block's page hold
// the prose.
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { test } from "node:test";
import { rstToMarkdown } from "../scripts/rst.ts";
import { sourceProse } from "../scripts/toolkitDocs.ts";

const src = path.join(import.meta.dirname, "../../engine/toolkit/src");

test("titles, literals, links, lists, code blocks and tables; a toctree is left to the hub", () => {
  const md = rstToMarkdown(
    [
      "math",
      "====",
      "",
      "Pointwise ``erf`` and `elementwise <https://example.org/a.html#b>`_ and",
      "see `Flows",
      "<https://example.org/flow>`_. A `base <../base/>`_ block.",
      "",
      ".. toctree::",
      "   :maxdepth: 1",
      "",
      "   blocks/index",
      "",
      "Matrices",
      "--------",
      "",
      "- ``a`` joins ``b``",
      "  and more",
      "- *c*",
      "",
      ".. code-block:: toml",
      "",
      "   [[blocks]]",
      '   use = "x"',
      "",
      ".. list-table::",
      "   :header-rows: 1",
      "",
      "   * - Block",
      "     - form",
      "   * - ``if``",
      "     - a | b",
      "",
      "Run it::",
      "",
      "   $ run",
      "",
    ].join("\n"),
  );
  assert.equal(
    md,
    [
      "# math",
      "",
      "Pointwise `erf` and [elementwise](https://example.org/a.html#b) and",
      "see [Flows](https://example.org/flow). A [base](../base/index.md) block.",
      "",
      "## Matrices",
      "",
      "- `a` joins `b`",
      "  and more",
      "- *c*",
      "",
      "```toml",
      "[[blocks]]",
      'use = "x"',
      "```",
      "",
      "| Block | form |",
      "| --- | --- |",
      "| `if` | a \\| b |",
      "",
      "Run it:",
      "",
      "```",
      "$ run",
      "```",
      "",
    ].join("\n"),
  );
});

test("a block's prose starts its titles under the page's own", () => {
  assert.equal(rstToMarkdown("Kind\n----\n\nText.\n", { level: 2 }), "## Kind\n\nText.\n");
});

test("a construct it lacks fails, naming it", () => {
  assert.throws(() => rstToMarkdown(".. note::\n\n   hi\n", { file: "x.rst" }), /x\.rst:1: .*note/);
  assert.throws(() => rstToMarkdown("See :ref:`x`.\n", { file: "x.rst" }), /role/);
  assert.throws(() => rstToMarkdown("Title\n===\n", { file: "x.rst" }), /shorter/);
});

test("every .rst of the built-in toolkits converts, with no reStructuredText left", () => {
  let n = 0;
  for (const f of fs.readdirSync(src, { recursive: true, encoding: "utf8" })) {
    if (!f.endsWith(".rst")) continue;
    const md = rstToMarkdown(fs.readFileSync(path.join(src, f), "utf8"), { file: f });
    assert.ok(md.trim(), f);
    const prose = md.replace(/^```[\s\S]*?^```$/gm, ""); // the code blocks as they are
    assert.ok(!/``|^\.\. |`_/m.test(prose), `${f}: markup left over`);
    n++;
  }
  assert.ok(n >= 17, `${n} files`);
});

test("a package's page and its blocks' pages get the toolkit's own prose", () => {
  const math = sourceProse(path.join(src, "math"));
  const index = math("docs/index.md");
  assert.match(index ?? "", /^# math\n\nPointwise arithmetic and math on signals/);
  assert.ok(!index?.includes("toctree"));
  assert.match(math("docs/index.md") ?? "", /^## Special functions$/m);
  // a block with a doc.rst of its own, one with a page under docs/blocks, one with neither
  assert.match(sourceProse(path.join(src, "continuous"))("pid/doc.md") ?? "", /filters the derivative/);
  assert.match(sourceProse(path.join(src, "signal"))("function/doc.md") ?? "", /text param/);
  assert.equal(math("absolute/doc.md"), undefined);
});
