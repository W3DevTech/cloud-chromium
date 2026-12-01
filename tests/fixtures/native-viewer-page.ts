/** Synthetic worker page for the registered viewer's input-to-pixel acceptance test. */
export const nativeViewerFixtureHtml = `<!doctype html>
<meta charset="utf-8">
<title>Native login fixture</title>
<style>
  body { margin: 0; height: 100vh; display: grid; place-items: center; background: rgb(32, 54, 180); }
  body.edited { background: rgb(32, 180, 54); }
  input { width: 65vw; height: 32vh; }
</style>
<input aria-label="Fixture text" autocomplete="off">
<script>
  const field = document.querySelector("input");
  field.onfocus = () => { document.title = "Fixture field focused"; };
  field.oninput = () => {
    document.title = "Typed " + field.value;
    document.body.classList.add("edited");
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
  const text = "viewer-" + crypto.randomUUID();
  await evaluateViewer(`document.querySelector('#remote-text').value = ${JSON.stringify(text)};
    document.querySelector('#send-text').requestSubmit()`);
  await waitFor(`${title} === ${JSON.stringify("Typed " + text)} && ${pixel}[1] > 140 && ${pixel}[2] < 95`,
    "typed worker value and green frame");
  await waitFor(ready, "reload control");
  await evaluateViewer("document.querySelector('#reload').click()");
  await waitFor(`${ready} && ${title} === "Native login fixture" && ${pixel}[2] > 140 && ${pixel}[1] < 95`,
    "original fixture after remote reload");
  console.log("PASS viewer canvas click, text insertion, worker repaint and reload");
}
