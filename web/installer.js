const installer = document.querySelector("esp-web-install-button");
const status = document.querySelector("#status");
const espWebTools = "https://unpkg.com/esp-web-tools@10/dist/web/install-button.js?module";

async function openInstaller() {
  if (location.protocol === "file:" || !globalThis.isSecureContext) {
    status.textContent = "Serve this folder over HTTPS or open it on localhost.";
    return;
  }
  if (!("serial" in navigator)) {
    status.textContent = "Web Serial is unavailable. Open this page in desktop Chrome or Edge.";
    return;
  }

  let manifest;
  try {
    const signal = AbortSignal.timeout(7000);
    const url = new URL(installer.getAttribute("manifest"), location.href);
    const response = await fetch(url, { signal, cache: "no-cache" });
    if (!response.ok) throw new Error("Manifest unavailable");
    manifest = await response.json();
    const parts = manifest.builds.find(build => build.chipFamily === "ESP32")?.parts;
    if (parts?.length !== 4) throw new Error("Incomplete ESP32 image");
    await Promise.all(parts.map(async part => {
      const file = await fetch(new URL(part.path, url), { method: "HEAD", signal });
      if (!file.ok || file.headers.get("content-type")?.startsWith("text/html")) throw new Error("Firmware file unavailable");
    }));
  } catch {
    status.textContent = "Firmware files are unavailable. Extract the complete release or rebuild the installer.";
    return;
  }

  const timer = setTimeout(() => {
    status.textContent = "Still loading the browser flasher. PlatformIO is available as a fallback.";
  }, 7000);
  try {
    await import(espWebTools);
    if (!customElements.get("esp-web-install-button")) throw new Error("Flasher unavailable");
    installer.hidden = false;
    status.textContent = "Firmware " + manifest.version + " ready to install.";
  } catch {
    status.textContent = "The browser flasher failed to load. Check your internet connection or use PlatformIO.";
  } finally {
    clearTimeout(timer);
  }
}

openInstaller();
