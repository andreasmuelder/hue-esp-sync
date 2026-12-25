# hue-esp-sync

Ambilight for Samsung TVs with Philips Hue lamps, without an HDMI box or a capture card. An ESP32 receives the colours
of the TV picture over Wi-Fi and streams them to the Hue bridge.

```
Samsung TV (TizenAmbilight) --UDP--> ESP32 --Hue Entertainment (DTLS)--> Hue bridge --> lamps
```

Tested with a Samsung Q95T (2020), two Hue Play bars and an ESP32-D0WDQ6.

<p>
  <img src="docs/desktop.png" width="70%" alt="Web interface on a computer: lamps around the TV picture, sliders below">
  <img src="docs/mobile.png" width="26%" alt="Web interface on a phone">
</p>

## Features

- Web interface on the ESP32: drag the lamps to where they stand around the TV, with a live preview
- Brightness, saturation and smoothness for all lamps, brightness per lamp
- Light strips with several segments
- Exact colours: lamps get chromaticity values (CIE xy) instead of RGB
- Releases the lamps when the TV is off or the picture stays black
- Creates its own entertainment area on the bridge and leaves the others alone

The web interface is in German.

## What you need

- A Samsung TV running [TizenAmbilight](https://github.com/RitwickVerma/TizenAmbilight). The
  [fork for 2020 models](https://github.com/vitals5/TizenAmbilight) has a settings page on the TV, which the steps below use.
- A Philips Hue bridge (the square one) and lamps that support Hue Entertainment
- An ESP32 with 4 MB flash and a 2.4 GHz Wi-Fi

## Install on the ESP32

1. Install [PlatformIO](https://platformio.org/install/cli), connect the board over USB and run:

   ```sh
   cd firmware
   pio run -t upload
   ```

2. Join the Wi-Fi `Hue-Ambilight` with the password `ambilight`, open `http://192.168.4.1` and enter your Wi-Fi. You can
   set a password for the web interface there, the user name is `admin`.
3. Go back to your own Wi-Fi, open `http://hue-ambilight.local`, click **Verbinden** and press the button on the bridge.
4. Drag your lamps to their places.
5. Point the TV to the ESP32, see below.

On an iPhone or iPad, *Share > Add to Home Screen* installs the web interface as an app. Android needs HTTPS for that and
only adds a shortcut.

To change the Wi-Fi later, hold the BOOT button for five seconds.

## Set up the TV

Open `http://<tv-ip>:8765` and set:

| Setting | Value | Why |
|---|---|---|
| `wledIp` | IP address of the ESP32 | target of the colours |
| `wledPort` | `21324` | |
| `gain` | `1` | the default curve is made for LED strips and turns red into purple on Hue lamps |
| `gamma` | `1` | same |
| `adaptiveGamma` | `0` | same |
| `targetFps` | `12` | see below |
| `bars`, `barRows` | `1` | reads the colours inside the black bars of wide films. May misfire in very dark scenes |

A 2020 Q95T delivered only about 150 new pictures per 10 seconds. Without a limit the app used them up early and the
colours froze for 2 to 6 seconds, every 10 seconds. If yours freezes in a fixed rhythm, lower `targetFps`.

Give the ESP32 a fixed address in your router, otherwise the TV may lose it.

## Desktop version

The same program for macOS, Windows and Linux, useful for trying things out. It needs Python 3.10 or newer and
`python-mbedtls`, which has ready-made packages only for some systems.

```sh
cd desktop
python -m pip install -r requirements.txt
python hue_ambilight.py
```

On a Mac you can double-click `start.command` instead. If the bridge cannot be reached, allow your terminal under
*System Settings > Privacy & Security > Local Network*.

`tools/copy_to_esp.py` copies the pairing, lamp positions and settings from the desktop version to the ESP32 over USB.

## Security

- The ESP32 stores your Wi-Fi password and the bridge key unencrypted in its flash. Erase it before you give it away:
  `pio run -t erase`.
- The web interface uses plain HTTP. Do not make it reachable from the internet.
- The certificate of the bridge is remembered when pairing. If it changes, the connection is refused.

## Development

```sh
cd firmware
pio test -e native   # colour code, runs on your computer
pio run              # firmware
```

| Path | Content |
|---|---|
| `firmware/lib/color` | picture to lamp colours, no hardware needed |
| `firmware/src` | bridge, streaming, Wi-Fi setup and web server |
| `firmware/web` | web interface, shared with the desktop version |
| `desktop` | Python version |

## Credits

[TizenAmbilight](https://github.com/RitwickVerma/TizenAmbilight) by Ritwick Verma reads the picture on the TV. This
project is not affiliated with Signify, Philips Hue or Samsung.

## License

[MIT](LICENSE)
