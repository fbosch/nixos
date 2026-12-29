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
    write() {}, hideCursor() {}, showCursor() {}, stop() {},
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
