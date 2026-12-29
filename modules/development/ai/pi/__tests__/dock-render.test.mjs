import assert from "node:assert/strict";
import { join } from "node:path";
import { test } from "node:test";
import { pathToFileURL } from "node:url";

const pkg = process.env.PI_TEST_PACKAGE;
assert.ok(pkg, "PI_TEST_PACKAGE must point to the installed Pi package");
const { TuiAltScreen } = await import(pathToFileURL(join(pkg, "../pi-tui/dist/index.js")).href);
const { createChatViewport } = await import(pathToFileURL(join(pkg, "dist/modes/interactive/chat-viewport.js")).href);

function fixture(t) {
  const terminal = {
    rows: 10, columns: 60,
    start(input) { this.input = input; },
    write(data) { this.output = data; }, hideCursor() {}, showCursor() {}, stop() {},
  };
  const ui = new TuiAltScreen(terminal);
  const blank = { render: () => [], invalidate() {} };
  const state = { reads: 0, message: "first", gutter: "glow" };
  const editor = { ...blank, render: () => [state.gutter] };
  const document = { ...blank, render(width) { state.reads++; return [`${state.message}:${width}`]; } };
  const { root } = createChatViewport({ document, editor, status: blank, pendingMessages: blank, footer: blank });
  ui.setLayoutRoot(root);
  ui.start();
  t.after(() => ui.stop());
  ui.doRender();
  return { ui, terminal, editor, state };
}

test("a gutter color change writes just the rail; prompt edits still repaint the row", (t) => {
  const { ui, terminal, editor } = fixture(t);
  let rgb = "75;87;89";
  let prompt = " æøå 🚀 e\u0301";
  const side = () => `\x1b[48;2;${rgb}m \x1b[0m`;
  const bottom = () => `\x1b[38;2;${rgb}m▀\x1b[39m`;
  editor.render = () => [side() + "\x1b[48;2;34;34;34m" + prompt, bottom() + "\x1b[38;2;34;34;34m▀▀▀"];
  ui.requestRender();
  ui.doRender();
  rgb = "132;169;174";
  ui.requestDockRender();
  ui.doRender();
  assert.ok(terminal.output.includes(side()));
  assert.ok(terminal.output.includes(bottom()));
  assert.ok(!terminal.output.includes("\x1b[2K"));
  assert.ok(!terminal.output.includes(prompt));
  assert.ok(ui.getScreenLines().some(line => line.includes(prompt)));

  prompt = " edited";
  ui.requestDockRender();
  ui.doRender();
  assert.ok(terminal.output.includes("\x1b[2K" + side()));
  assert.ok(terminal.output.includes(prompt));
  terminal.columns = 44;
  rgb = "75;87;89";
  ui.requestDockRender();
  ui.doRender();
  assert.ok(terminal.output.includes("\x1b[2K" + bottom()));
});

test("dock animation reuses the transcript but never hides concurrent content or resize", (t) => {
  const { ui, terminal, state } = fixture(t);
  const reads = state.reads;
  assert.ok(reads > 0);
  state.gutter = "pulse";
  ui.requestDockRender();
  ui.doRender();
  assert.equal(state.reads, reads);
  assert.match(ui.getScreenLines().join("\n"), /pulse/);
  for (const [message, order] of [["second", ["requestRender", "requestDockRender"]], ["third", ["requestDockRender", "requestRender"]]]) {
    state.message = message;
    for (const method of order) ui[method]();
    ui.doRender();
    assert.ok(ui.getScreenLines().some(line => line.includes(message)));
  }
  const beforeResize = state.reads;
  terminal.columns = 44;
  ui.requestDockRender();
  ui.doRender();
  assert.ok(state.reads > beforeResize);
});

test("fullscreen focus reports reach extension listeners but not editor input", (t) => {
  const { ui, terminal, editor } = fixture(t);
  const observed = [], typed = [];
  ui.addInputListener(data => { observed.push(data); });
  editor.handleInput = data => { typed.push(data); };
  ui.setFocus(editor);
  for (const data of ["\x1b[O", "\x1b[I", "a"]) terminal.input(data);
  assert.deepEqual(observed, ["\x1b[O", "\x1b[I", "a"]);
  assert.deepEqual(typed, ["a"]);
});
