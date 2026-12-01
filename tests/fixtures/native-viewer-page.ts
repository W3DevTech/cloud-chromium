/** Synthetic worker page for the registered viewer's input-to-pixel acceptance test. */
export const nativeViewerFixtureHtml = `<!doctype html>
<meta charset="utf-8">
<title>Native login fixture</title>
<style>
  body { margin: 0; height: 100vh; display: grid; place-items: center; background: rgb(32, 54, 180); }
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
  console.log("PASS viewer canvas click, text insertion, worker repaint, scoped clipboard copy/paste and reload");
}
