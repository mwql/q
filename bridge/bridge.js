import http from "node:http";
import { createHash, timingSafeEqual } from "node:crypto";
import { readFileSync } from "node:fs";
import { resolve } from "node:path";
import { pathToFileURL } from "node:url";

const haId = /^(switch|light|fan|cover)\.[a-z0-9_]{1,100}$/;
const ewelinkId = /^[A-Za-z0-9_-]{1,100}$/;
const availableStates = new Set(["on", "off", "open", "closed", "opening", "closing"]);
const apiTimeout = 8000;
const digest = value => createHash("sha256").update(value).digest();

class BridgeError extends Error {
  constructor(status, message) {
    super(message);
    this.status = status;
  }
}

function baseUrl(value, label) {
  if (!value) return "";
  try {
    const url = new URL(value);
    if (!["http:", "https:"].includes(url.protocol) || url.username || url.password || url.search || url.hash) {
      throw new Error();
    }
    return url.href.replace(/\/+$/, "");
  } catch {
    throw new Error(`${label} must be an HTTP(S) base URL without credentials, a query or a fragment.`);
  }
}

function send(response, status, body) {
  const json = JSON.stringify(body);
  response.writeHead(status, {
    "content-type": "application/json; charset=utf-8",
    "content-length": Buffer.byteLength(json),
    "cache-control": "no-store",
  });
  response.end(json);
}

async function requestJson(base, path, signal, { token, body } = {}) {
  const headers = { accept: "application/json" };
  if (token) headers.authorization = `Bearer ${token}`;
  if (body) headers["content-type"] = "application/json";
  const response = await fetch(base + path, {
    method: body ? "POST" : "GET",
    headers,
    body: body ? JSON.stringify(body) : undefined,
    redirect: "error",
    signal,
  });
  if (response.status === 404) throw new BridgeError(404, "Upstream item was not found");
  if (!response.ok) throw new BridgeError(502, `Upstream returned HTTP ${response.status}`);
  return response.status === 204 ? null : response.json();
}

function device(id, name, type, state, online) {
  const actualState = typeof state === "string" ? state.slice(0, 24) : "unknown";
  return {
    id,
    name: typeof name === "string" && name.trim() ? name.trim().slice(0, 64) : id,
    type,
    state: actualState,
    online: online && availableStates.has(actualState),
  };
}

function homeAssistantProvider(base, token) {
  const get = (path, signal, body) => requestJson(base, "/api" + path, signal, { token, body });
  const normalize = item => device(item.entity_id, item.attributes?.friendly_name,
    item.entity_id.split(".")[0], item.state, true);
  return {
    name: "Home Assistant",
    matches: id => haId.test(id),
    async list(signal) {
      const items = await get("/states", signal);
      if (!Array.isArray(items)) throw new BridgeError(502, "Invalid Home Assistant device list");
      return items.filter(item => haId.test(item?.entity_id ?? "")).map(normalize);
    },
    async toggle(id, signal) {
      const state = normalize(await get(`/states/${id}`, signal));
      if (state.id !== id || !state.online || ["opening", "closing"].includes(state.state)) {
        throw new BridgeError(409, "Device state is unavailable or changing");
      }
      const service = state.type === "cover"
        ? (state.state === "open" ? "close_cover" : "open_cover")
        : (state.state === "on" ? "turn_off" : "turn_on");
      await get(`/services/${state.type}/${service}`, signal, { entity_id: id });
      return normalize(await get(`/states/${id}`, signal));
    },
  };
}

function ewelinkProvider(base, token) {
  let devices = new Map();
  let listedAt = -Infinity;
  const maxAgeMs = 15000;
  const get = (path, signal, body) => requestJson(base, "/api/ewelink" + path, signal, { token, body });
  const normalize = item => device(item.deviceid, item.name, "switch",
    item.params?.switch ?? item.state, item.online !== false);
  const provider = {
    name: "eWeLink",
    matches: id => ewelinkId.test(id),
    async list(signal) {
      const response = await get("/devices", signal);
      const items = Array.isArray(response) ? response : response?.devices;
      if (!Array.isArray(items)) throw new BridgeError(502, "Invalid eWeLink device list");
      const list = items.filter(item => typeof item?.deviceid === "string" && ewelinkId.test(item.deviceid)).map(normalize);
      devices = new Map(list.map(item => [item.id, item]));
      listedAt = performance.now();
      return list;
    },
    async toggle(id, signal) {
      if (performance.now() - listedAt >= maxAgeMs || !devices.has(id)) await provider.list(signal);
      const current = devices.get(id);
      if (!current) throw new BridgeError(404, "eWeLink device was not found");
      if (!current.online) throw new BridgeError(409, "Device state is unavailable");
      // Never retry a toggle automatically. A lost reply can follow a successful action.
      devices.delete(id);
      const result = await get("/action", signal, { deviceid: id, action: "turn" });
      if (result?.success === false || !["on", "off"].includes(result?.newState)) {
        throw new BridgeError(502, "eWeLink did not confirm the new state");
      }
      const updated = { ...current, state: result.newState };
      devices.set(id, updated);
      return updated;
    },
  };
  return provider;
}

export function createBridge(config) {
  const key = config.cydKey;
  if (typeof key !== "string" || key.length < 8 || key.length > 128 ||
      !/^[\x21-\x7e]+$/.test(key) || key === "CHOOSE_A_PRIVATE_LOCAL_KEY") {
    throw new Error("Set cydKey to a private 8-128 character value using printable ASCII without spaces.");
  }

  const providers = [];
  const haToken = config.homeAssistantToken;
  if (haToken && !haToken.startsWith("PASTE_")) {
    const base = baseUrl(config.homeAssistantUrl, "homeAssistantUrl");
    if (!base) throw new Error("Set homeAssistantUrl for the Home Assistant token.");
    providers.push(homeAssistantProvider(base, haToken));
  }
  const ewelink = baseUrl(config.ewelinkUrl || config.mwaqqpUrl, "ewelinkUrl");
  if (ewelink) providers.push(ewelinkProvider(ewelink, config.ewelinkToken));
  if (!providers.length) throw new Error("Configure Home Assistant, an eWeLink API, or both.");

  const keyDigest = digest(key);
  const activeDevices = new Set();
  const server = http.createServer(async (request, response) => {
    request.resume();
    try {
      const providedKey = request.headers["x-cyd-key"];
      if (typeof providedKey !== "string" || !timingSafeEqual(keyDigest, digest(providedKey))) {
        return send(response, 401, { error: "Wrong bridge access key" });
      }
      const path = new URL(request.url, "http://localhost").pathname;
      const signal = AbortSignal.timeout(apiTimeout);
      if (request.method === "GET" && ["/api/v1/status", "/api/v1/devices"].includes(path)) {
        const results = await Promise.allSettled(providers.map(provider => provider.list(signal)));
        if (results.every(result => result.status === "rejected")) {
          throw new BridgeError(502, "All configured device sources are unavailable");
        }
        const sources = providers.map((provider, index) => ({
          name: provider.name,
          online: results[index].status === "fulfilled",
        }));
        const partial = sources.some(source => !source.online);
        if (path.endsWith("/status")) return send(response, 200, { ok: true, partial, sources });
        const devices = results.flatMap(result => result.status === "fulfilled" ? result.value : []);
        const unique = [...new Map(devices.map(item => [item.id, item])).values()];
        return send(response, 200, { devices: unique.slice(0, 20), partial, total: unique.length });
      }

      const match = path.match(/^\/api\/v1\/devices\/([^/]+)\/toggle$/);
      if (request.method !== "POST" || !match) return send(response, 404, { error: "Not found" });
      let id;
      try {
        id = decodeURIComponent(match[1]);
      } catch {
        return send(response, 400, { error: "Invalid device ID" });
      }
      const provider = providers.find(candidate => candidate.matches(id));
      if (!provider) return send(response, 400, { error: "Unsupported device" });
      if (activeDevices.has(id)) return send(response, 409, { error: "Device request already in progress" });
      activeDevices.add(id);
      try {
        return send(response, 200, await provider.toggle(id, signal));
      } finally {
        activeDevices.delete(id);
      }
    } catch (error) {
      if (error instanceof BridgeError) return send(response, error.status, { error: error.message });
      return send(response, 502, { error: "Device source did not respond or returned invalid data" });
    }
  });
  server.requestTimeout = 15000;
  return server;
}

if (process.argv[1] && import.meta.url === pathToFileURL(resolve(process.argv[1])).href) {
  try {
    const config = JSON.parse(readFileSync(new URL("./config.json", import.meta.url), "utf8"));
    const port = Number(config.port ?? 8787);
    if (!Number.isInteger(port) || port < 1 || port > 65535) throw new Error("Set port to 1-65535.");
    const host = config.host || "0.0.0.0";
    const bridge = createBridge(config);
    bridge.on("error", error => {
      console.error(`Bridge could not listen: ${error.code || error.message}`);
      process.exitCode = 1;
    });
    bridge.listen(port, host, () => console.log(`CYD Home Web Bridge listening on http://${host}:${port}`));
  } catch (error) {
    console.error(error.code === "ENOENT" ? "Copy bridge/config.example.json to bridge/config.json and fill it in." : error.message);
    process.exitCode = 1;
  }
}
