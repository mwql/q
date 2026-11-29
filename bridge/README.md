# CYD Home Web Bridge

Run the bridge with Node.js 18 or newer on a computer, Pi or NAS reachable by the CYD over your home Wi-Fi. Set up at least one device source.

| Source | What to put in `config.json` |
| --- | --- |
| Home Assistant | Set `homeAssistantUrl` and a Home Assistant long-lived access token in `homeAssistantToken`. Sonoff devices already exposed as Home Assistant switches can use this source. |
| Existing eWeLink API | Set `ewelinkUrl` to the API's HTTP(S) base address. The API needs `GET /api/ewelink/devices` and `POST /api/ewelink/action`. Set `ewelinkToken` if the API expects a bearer token. Older `mwaqqpUrl` configurations are also accepted. |

1. Copy `config.example.json` to `config.json`.
2. Set the device source fields and replace `cydKey` with a private key of 8–128 printable ASCII characters without spaces. Keep `config.json` private.
3. From the `bridge` folder, run `npm start`.
4. On the CYD, open **Settings → Web Bridge** and enter `http://<bridge-host-LAN-IP>:8787` and the same key. Tap **Test connection**.

The hub talks to the bridge over local HTTP. Keep the bridge on a trusted LAN and avoid forwarding its port to the internet. The bridge connects separately to your configured device sources and keeps their tokens in `config.json`.

Run `npm test` to exercise the bridge with local Home Assistant and eWeLink mocks.
