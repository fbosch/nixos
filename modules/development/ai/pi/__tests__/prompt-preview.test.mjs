import assert from "node:assert/strict";
import { join } from "node:path";
import { test } from "node:test";
import { pathToFileURL } from "node:url";

const pkg = process.env.PI_TEST_PACKAGE;
assert.ok(pkg);
const load = path => import(pathToFileURL(join(pkg, path)).href);
const { InteractiveMode } = await load("dist/modes/interactive/interactive-mode.js");
const { Container } = await load("../pi-tui/dist/index.js");
const { initTheme, getMarkdownTheme } = await load("dist/modes/interactive/theme/theme.js");
initTheme("dark");

function fixture(prompt) {
  const chat = new Container();
  const frames = [];
  let draft = "";
  const ui = {
    renderNow() { frames.push(chat.render(80).join("\n")); },
    requestRender() {},
  };
  const host = Object.assign(Object.create(InteractiveMode.prototype), {
    ui, isInitialized: true, chatContainer: chat, pendingMessagesContainer: new Container(),
    editor: { getText: () => draft, setText: text => { draft = text; } },
    footer: { invalidate() {} }, programStatus: { handleEvent() {} }, pendingBashComponents: [],
    getAllQueuedMessages: () => ({ steering: [], followUp: [] }), outputPad: 1,
    getMarkdownThemeWithSettings: getMarkdownTheme, getMarkdownTransformers: () => [],
  });
  Object.defineProperty(host, "session", { value: { prompt } });
  return { host, frames, chat, submit: text => host.submitInteractivePrompt(text) };
}

for (const accepted of ["first\nsecond", "transformed"]) {
  test(`submitted text renders as a user message before preflight; accepted: ${accepted}`, async () => {
    const gate = Promise.withResolvers();
    const f = fixture(async () => {
      assert.match(f.frames[0], /first[\s\S]*second/);
      await gate.promise;
    });
    const run = f.submit("first\nsecond");
    await f.host.handleEvent({ type: "queue_update" });
    assert.equal(f.chat.render(80).join("\n"), f.frames[0]);
    await f.host.handleEvent({ type: "message_start", message: { role: "user", content: accepted } });
    const expected = fixture(() => {});
    expected.host.addMessageToChat({ role: "user", content: accepted });
    assert.deepEqual(f.chat.render(80), expected.chat.render(80));
    if (accepted === "first\nsecond") assert.equal(f.frames[0], f.chat.render(80).join("\n"));
    gate.resolve();
    await run;
    assert.equal(f.chat.children.length, 1);
  });
}

test("consumed input clears; rejected input restores only an empty editor", async () => {
  const f = fixture(async text => { if (text === "reject") throw Error("rejected"); });
  await f.submit("handled");
  assert.deepEqual(f.chat.children, []);
  await assert.rejects(f.submit("reject"), /rejected/);
  assert.equal(f.host.editor.getText(), "reject");
  f.host.editor.setText("new draft");
  await assert.rejects(f.submit("reject"), /rejected/);
  assert.equal(f.host.editor.getText(), "new draft");
  assert.deepEqual(f.chat.children, []);
  await f.submit("/settings");
  assert.equal(f.frames.length, 3);
});
