import assert from "node:assert/strict";
import http from "node:http";
import { once } from "node:events";
import test from "node:test";
import { createBridge } from "./bridge.js";

const key = "local-demo-key";

async function listen(t, server) {
  server.listen(0, "127.0.0.1");
  await once(server, "listening");
  t.after(() => new Promise(done => server.close(done)));
  return "http://127.0.0.1:" + server.address().port;
}

const reply = (res, data, status = 200) => {
  res.writeHead(status, { "content-type": "application/json" });
  res.end(JSON.stringify(data));
};

test("requires a private access key and a configured source", () => {
  assert.throws(() => createBridge({}), /cydKey/);
  assert.throws(() => createBridge({ cydKey: key }), /Configure Home Assistant/);
  assert.throws(() => createBridge({ cydKey: key, ewelinkUrl: "https://name:pass@example.com" }), /base URL/);
});

test("joins both device lists, reports failures and uses the right toggle endpoints", async t => {
  const ha = {
    "light.office": { entity_id: "light.office", state: "off", attributes: { friendly_name: "Office" } },
    "cover.blind": { entity_id: "cover.blind", state: "open" },
    "fan.offline": { entity_id: "fan.offline", state: "unavailable" },
    "sensor.room": { entity_id: "sensor.room", state: "20" },
  };
  let unavailable = false;
  let cloudState = "off";
  let cloudFailure = false;
  let confirmCloud = true;
  let cloudListRequests = 0;
  const commands = [];
  const source = await listen(t, http.createServer(async (req, res) => {
    if (req.url.startsWith("/ha/") && req.headers.authorization !== "Bearer ha-demo-token") return reply(res, {}, 401);
    if (req.url.startsWith("/cloud/") && req.headers.authorization !== "Bearer ewelink-demo-token") return reply(res, {}, 401);
    if (req.url === "/ha/api/states") return reply(res, Object.values(ha), unavailable ? 503 : 200);
    const id = req.url.match(/^\/ha\/api\/states\/([^/]+)$/)?.[1];
    if (id) return ha[id] ? reply(res, ha[id]) : reply(res, {}, 404);
    if (req.url === "/cloud/api/ewelink/devices") {
      ++cloudListRequests;
      return reply(res, { devices: [
        { deviceid: "room-switch", params: { switch: cloudState } },
        { deviceid: "offline", params: { switch: "on" }, online: false },
      ] }, cloudFailure ? 503 : 200);
    }
    let data = "";
    for await (const chunk of req) data += chunk;
    if (!data) return reply(res, {}, 404);
    const body = JSON.parse(data);
    commands.push([req.url, body]);
    if (req.url === "/ha/api/services/light/turn_on") {
      ha[body.entity_id].state = "on";
      return reply(res, []);
    }
    if (req.url === "/ha/api/services/cover/close_cover") {
      ha[body.entity_id].state = "closing";
      return reply(res, []);
    }
    if (req.url === "/cloud/api/ewelink/action") {
      cloudState = "on";
      return reply(res, confirmCloud ? { success: true, newState: cloudState } : { success: false });
    }
    reply(res, {}, 404);
  }));

  const base = await listen(t, createBridge({
    cydKey: key,
    homeAssistantUrl: source + "/ha/",
    homeAssistantToken: "ha-demo-token",
    ewelinkUrl: source + "/cloud",
    ewelinkToken: "ewelink-demo-token",
  }));
  const request = (path, method = "GET") => fetch(base + "/api/v1" + path, {
    method, headers: { "x-cyd-key": key },
  });
  const toggle = id => request("/devices/" + id + "/toggle", "POST");
  const auth = await fetch(base + "/api/v1/status");
  assert.equal(auth.status, 401);
  assert.equal(auth.headers.get("access-control-allow-origin"), null);

  const status = await (await request("/status")).json();
  assert.equal(status.ok, true);
  assert.equal(status.partial, false);
  const list = await (await request("/devices")).json();
  assert.deepEqual(list.devices.map(item => item.id), ["light.office", "cover.blind", "fan.offline", "room-switch", "offline"]);
  assert.equal(list.devices.find(item => item.id === "fan.offline").online, false);
  assert.equal(list.devices.find(item => item.id === "room-switch").online, true);
  assert.equal((await (await toggle("light.office")).json()).state, "on");
  assert.equal((await (await toggle("cover.blind")).json()).state, "closing");
  assert.equal((await toggle("cover.blind")).status, 409);
  assert.equal((await toggle("fan.offline")).status, 409);
  assert.equal((await toggle("offline")).status, 409);
  assert.equal((await toggle("switch.missing")).status, 404);
  assert.equal((await toggle("sensor.room")).status, 400);
  assert.equal((await toggle("%ZZ")).status, 400);
  const beforeToggle = cloudListRequests;
  assert.equal((await (await toggle("room-switch")).json()).state, "on");
  assert.equal(cloudListRequests, beforeToggle);
  assert.deepEqual(commands, [
    ["/ha/api/services/light/turn_on", { entity_id: "light.office" }],
    ["/ha/api/services/cover/close_cover", { entity_id: "cover.blind" }],
    ["/cloud/api/ewelink/action", { deviceid: "room-switch", action: "turn" }],
  ]);

  confirmCloud = false;
  assert.equal((await toggle("room-switch")).status, 502);
  unavailable = true;
  const partial = await (await request("/devices")).json();
  assert.equal(partial.partial, true);
  assert.equal(partial.devices.length, 2);
  cloudFailure = true;
  assert.equal((await request("/status")).status, 502);
});

test("rejects overlapping toggles for the same device", async t => {
  let started;
  let release;
  const startedAction = new Promise(resolve => { started = resolve; });
  const releaseAction = new Promise(resolve => { release = resolve; });
  const source = await listen(t, http.createServer(async (req, res) => {
    if (req.url.endsWith("/devices")) return reply(res, [{ deviceid: "lamp", params: { switch: "off" } }]);
    started();
    await releaseAction;
    reply(res, { newState: "on" });
  }));
  const base = await listen(t, createBridge({ cydKey: key, ewelinkUrl: source }));
  const toggle = () => fetch(base + "/api/v1/devices/lamp/toggle", { method: "POST", headers: { "x-cyd-key": key } });
  const first = toggle();
  await startedAction;
  try {
    assert.equal((await toggle()).status, 409);
  } finally {
    release();
  }
  assert.equal((await first).status, 200);
});
