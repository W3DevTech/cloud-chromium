/** Synthetic worker page for the registered viewer's input-to-pixel acceptance test. */
export const nativeViewerFixtureHtml = `<!doctype html>
<meta charset="utf-8">
<title>Native login fixture</title>
<style>
  body { margin: 0; height: 100vh; display: grid; place-items: center; background: rgb(32, 54, 180); }
  body::after { content: ""; position: absolute; top: 180vh; width: 1px; height: 1px; }
  body.edited { background: rgb(32, 180, 54); }
  input { box-sizing: border-box; width: 65vw; height: 32vh; padding: 10px; }
  #remote-upload, #download { position: absolute; left: 20px; display: block; width: 240px; height: 40px; }
  #remote-upload { top: 24px; }
  #download { top: 122px; }
</style>
<input aria-label="Fixture text" autocomplete="off">
<input id="remote-upload" aria-label="Remote file upload" type="file">
<a id="download" href="/download" download="fixture.bin">Download file</a>
<script>
  let scrolled = false;
  addEventListener("scroll", () => {
    scrolled = true;
    document.title = scrollY > 0 ? "Scrolled fixture" : "Native login fixture";
  });
  addEventListener("resize", () => {
    if (scrolled) document.title = "Resized " + innerWidth + " × " + innerHeight +
      " content " + document.documentElement.clientWidth + " × " + document.documentElement.clientHeight;
  });
  addEventListener("pageshow", event => {
    if (event.persisted) document.title = "Native login fixture";
  });
  const field = document.querySelector("input");
  field.onfocus = () => { document.title = "Fixture field focused"; };
  field.oninput = () => {
    document.title = "Typed " + field.value;
    document.body.classList.add("edited");
  };
  document.querySelector("#remote-upload").onchange = async (event) => {
    await fetch("/received", {method: "POST", body: event.target.files[0]});
    document.title = "Uploaded";
  };
</script>`;

export async function exerciseNativeViewerPage(
  evaluateViewer: (expression: string) => Promise<unknown>,
): Promise<void> {
  const title = "document.querySelector('#remote-title').textContent";
  const ready = "!document.querySelector('#go').disabled";
  const pixel = "document.querySelector('#surface').getContext('2d').getImageData(4, 4, 1, 1).data";
  async function waitFor(expression: string, description: string) {
    const deadline = Date.now() + 30_000;
    do {
      if (await evaluateViewer(expression)) return;
      await Bun.sleep(125);
    } while (Date.now() < deadline);
    throw new Error("Timed out waiting for " + description);
  }

  await waitFor(`${ready} && ${pixel}[2] > 140 && ${pixel}[1] < 95`, "blue fixture frame");
  await evaluateViewer(`(() => {
    const canvas = document.querySelector('#surface');
    const rect = canvas.getBoundingClientRect();
    canvas.dispatchEvent(new MouseEvent('click', {
      clientX: rect.left + rect.width / 2, clientY: rect.top + rect.height / 2
    }));
  })()`);
  await waitFor(`${ready} && ${title} === "Fixture field focused"`, "worker input focus");
  // A fresh value ties the metadata and repaint to this viewer command.
  const text = "viewer-" + crypto.randomUUID().slice(0, 8);
  const latency = await evaluateViewer(`new Promise((resolve, reject) => {
    const canvas = document.querySelector('#surface');
    const context = canvas.getContext('2d');
    let frame;
    const timer = setTimeout(() => {
      cancelAnimationFrame(frame);
      reject(new Error('missing worker repaint'));
    }, 30000);
    document.querySelector('#remote-text').value = ${JSON.stringify(text)};
    const start = performance.now();
    document.querySelector('#send-text').requestSubmit();
    function observeFrame() {
      const color = context.getImageData(4, 4, 1, 1).data;
      if (color[1] > 140 && color[2] < 95) {
        clearTimeout(timer);
        resolve(performance.now() - start);
      } else {
        frame = requestAnimationFrame(observeFrame);
      }
    }
    frame = requestAnimationFrame(observeFrame);
  })`);
  if (typeof latency !== "number" || !Number.isFinite(latency) || latency < 0) {
    throw new Error("Missing input-to-pixel measurement");
  }
  await waitFor(`${title} === ${JSON.stringify("Typed " + text)}`, "typed worker value");
  console.log("Viewer text submission to visible worker repaint (ms): " + latency.toFixed(1));
  await waitFor(ready, "clipboard controls");
  await evaluateViewer(`(() => {
    document.querySelector('#clipboard-controls').open = true;
    const canvas = document.querySelector('#surface');
    const rect = canvas.getBoundingClientRect();
    const scale = Math.min(rect.width / canvas.width, rect.height / canvas.height);
    const width = canvas.width * scale;
    const left = rect.left + (rect.width - width) / 2;
    const y = rect.top + rect.height / 2;
    for (const [type, x] of [['pointerdown', 0.18], ['pointerup', 0.82]]) {
      canvas.dispatchEvent(new PointerEvent(type, {button: 0, clientX: left + x * width, clientY: y}));
    }
  })()`);
  await waitFor("!document.querySelector('#clipboard-read').disabled", "remote selection");
  await evaluateViewer("document.querySelector('#clipboard-read').click()");
  await waitFor(`document.querySelector('#clipboard-text').value === ${JSON.stringify(text)}`,
    "Space clipboard selection");
  const pasted = "paste-" + crypto.randomUUID().slice(0, 8);
  await evaluateViewer(`document.querySelector('#clipboard-text').value = ${JSON.stringify(pasted)};
    document.querySelector('#clipboard-paste').click()`);
  await waitFor(`${title} === ${JSON.stringify("Typed " + pasted)} && document.querySelector('#clipboard-text').value === ""`,
    "explicit paste and cleared local buffer");
  await waitFor(ready, "reload control");
  await evaluateViewer("document.querySelector('#reload').click()");
  await waitFor(`${ready} && ${title} === "Native login fixture" && ${pixel}[2] > 140 && ${pixel}[1] < 95`,
    "original fixture after remote reload");
  for (const [delta, expectedTitle] of [[420, "Scrolled fixture"], [-1100, "Native login fixture"]] as const) {
    await evaluateViewer(`(() => {
      const canvas = document.querySelector('#surface');
      const rect = canvas.getBoundingClientRect();
      canvas.dispatchEvent(new WheelEvent('wheel', {clientX: rect.left + rect.width / 2,
        clientY: rect.top + rect.height / 2, deltaY: ${delta}}));
    })()`);
    await waitFor(`${ready} && ${title} === ${JSON.stringify(expectedTitle)}`, "worker scroll position");
  }
  const viewport = "document.querySelector('#remote-viewport').textContent";
  const before = await evaluateViewer(viewport);
  const desired = await evaluateViewer(`(() => {
    const stage = document.querySelector('#stage');
    return Math.min(1920, Math.max(240, Math.round(stage.clientWidth))) + ' × ' +
      Math.min(1080, Math.max(160, Math.round(stage.clientHeight)));
  })()`);
  if (typeof desired !== "string" || before === desired) throw new Error("Missing distinct resize target");
  await evaluateViewer("document.querySelector('#resize').click()");
  await waitFor(`${ready} && ${title} === ${JSON.stringify("Resized " + desired + " content ")} + ${viewport}`,
    "requested window size and synchronized content viewport").catch(async error => {
    console.error("Resize observations", { before, desired, reported: await evaluateViewer(viewport),
      fixtureSize: await evaluateViewer(`${title}.match(/^Resized [0-9 ×]+ content [0-9 ×]+$/)?.[0]`) });
    throw error;
  });
  const url = "document.querySelector('#remote-url').value";
  const firstUrl = await evaluateViewer(url);
  if (typeof firstUrl !== "string") throw new Error("Missing initial worker page URL");
  const secondUrl = new URL("/second", firstUrl).href;
  await evaluateViewer(`${url} = ${JSON.stringify(secondUrl)}; document.querySelector('#navigate').requestSubmit()`);
  await waitFor(`${ready} && ${title} === "Second document" && !document.querySelector('#back').disabled`, "new history entry");
  for (const [button, href, pageTitle] of [
    ["back", firstUrl, "Native login fixture"], ["forward", secondUrl, "Second document"],
    ["back", firstUrl, "Native login fixture"],
  ] as const) {
    await waitFor(`!document.querySelector('#${button}').disabled`, "history control");
    await evaluateViewer(`document.querySelector('#${button}').click()`);
    await waitFor(`${ready} && ${url} === ${JSON.stringify(href)} && ${title} === ${JSON.stringify(pageTitle)}`,
      "worker URL and title after " + button);
  }
  const loadingUrl = new URL("/loading", firstUrl).href;
  await evaluateViewer(`${url} = ${JSON.stringify(loadingUrl)}; document.querySelector('#navigate').requestSubmit()`);
  try {
    await waitFor(`${url} === ${JSON.stringify(loadingUrl)} && document.querySelector('#remote-status').textContent ===
      'Loading remote page' && document.querySelector('#go').disabled`, "loading indicator and input fence");
  } finally {
    const released = await fetch(new URL("/release-resource", firstUrl), { method: "POST" });
    if (!released.ok) throw new Error("Worker fixture did not hold the loading resource");
  }
  await waitFor(`${ready} && ${title} === "Loading fixture"`, "worker load completed");
  await evaluateViewer("document.querySelector('#back').click()");
  await waitFor(`${ready} && ${url} === ${JSON.stringify(firstUrl)} && ${title} === "Native login fixture"`,
    "restored fixture after loading check");
  console.log("PASS in-flight worker loading state disables viewer commands until the resource completes");
  console.log("PASS worker scrolling, viewport resize, and back/forward history synchronized with the viewer");
  console.log("PASS viewer canvas click, text insertion, worker repaint, scoped clipboard copy/paste and reload");
}
