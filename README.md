# CYD Home Hub 2.1.0

This firmware targets the **ESP32-2432S028R** with the **TPM408-2.8** resistive touch display and 4 MB of flash. It runs in 320 × 240 landscape mode.

## Install from the release

1. Extract the complete ZIP. From the extracted project folder, run:

   ```sh
   python -m http.server 8000 --bind 127.0.0.1 --directory web
   ```

2. Open [http://127.0.0.1:8000](http://127.0.0.1:8000) in desktop Chrome or Edge. The browser flasher loads ESP Web Tools from its CDN.
3. Connect the CYD using a USB data cable, close any serial monitor, and choose **Connect & install**. For an upgrade, leave the erase option unchecked to retain compatible settings.
4. If the device cannot enter flash mode, hold **BOOT**, tap **RST**, and release **BOOT**. Try the installer again.

## Set up the hub

1. Open **Wi-Fi** and tap **Scan**. Select your 2.4 GHz network or tap **Enter SSID** for a hidden network. Passwords are masked unless you tap **Show**. The hub remembers the last successful connection.
2. Follow the [Web Bridge setup](bridge/README.md) to connect Home Assistant, an existing eWeLink API, or both. The bridge runs on a computer, Pi or NAS on your trusted home network.
3. On the CYD, open **Settings → Web Bridge**. Enter the bridge's local HTTP address and access key. Tap **Test connection**.
4. Open **Devices** to list up to 20 supported devices. Tap an available device to toggle it. Use **Refresh** to update older states.

The **Bluetooth** app runs a five-second BLE discovery scan. The **IR remote** app transmits an eight-digit NEC code through GPIO 27 using a compatible external transmitter. **Settings** controls the theme, time zone and display sleep timer. With sleep enabled, the first touch after the backlight goes out wakes the screen.

## Build and package

```sh
pio run
python scripts/package_installer.py
```

Use `pio run -t upload` from the project folder to install directly with PlatformIO. To publish the browser installer, serve `web/` via HTTPS or use the included GitHub Pages workflow.

The firmware uses the known TPM408-2.8 display configuration, including reset on GPIO 12, backlight on GPIO 21 and the separate XPT2046 touch pins on GPIO 33/25/32/39.

## Hotspot and DNS

Open **Wi-Fi → Hotspot** after joining your upstream Wi-Fi. The hub shows the hotspot SSID and its generated password. Tap the DNS row to set an IPv4 resolver, then tap **Start**. Connected clients receive that resolver through DHCP. Rejoin the hotspot after editing DNS. This release shares IPv4 through the upstream Wi-Fi and supports TCP, UDP and ping. VPN tunneling and IPv6 forwarding require separate implementations.

## Saved BLE

Open **Bluetooth → Scan**. Tap a discovered device to save or remove it. **Saved** keeps the list across restarts and shows signal strength from the latest scan. Devices that rotate their Bluetooth addresses may appear as new entries.

## LED radio

In **IR remote → LED radio**, select the installed module to check SPI communication. The check also reports to USB Serial at 115200 baud. It does not identify the LED remote protocol. The marking RF alone does not specify the frequency or protocol. The adapter must expose the board's SD SPI lines on GPIO 18 (SCK), 19 (MISO), 23 (MOSI), and 5 (CS), with common ground. Verify the adapter pin map and use a module-compatible 3.3 V supply before powering it.
