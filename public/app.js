const button = document.querySelector("#probe");
const result = document.querySelector("#result");

button.hidden = false;
button.addEventListener("click", async () => {
  button.disabled = true;
  result.textContent = "Requesting stylesheet…";
  try {
    const response = await fetch("/style.css", { cache: "no-store" });
    const body = await response.arrayBuffer();
    result.textContent = `HTTP ${response.status} · ${body.byteLength} bytes`;
  } catch {
    result.textContent = "The server could not be reached.";
  } finally {
    button.disabled = false;
  }
});
