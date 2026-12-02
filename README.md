# ESP32 Wi-Fi Phone Counter

An M5Stack CoreS3 that counts roughly how many phones are nearby, just by listening. It
joins no network, sends nothing, and keeps nothing.

## How it works

- **Phones announce themselves.** A phone looking for Wi-Fi broadcasts probe requests
  ("is anyone there?", "is network X here?"), unencrypted, with its address in them. It
  does this even when it is not connected to anything.
- **The CoreS3 listens.** It listens to channels 1, 6 and 11 in turn, a fifth of a second
  each, and picks out the probe requests. Those are the three 2.4 GHz channels that don't
  overlap, so nearly every router is on one of them. A phone scanning for any network
  probes every channel, so it is heard whichever channel the CoreS3 is on; a phone looking
  for a network it knows may probe only that network's channel, and the hopping catches it.
- **Phones use random addresses.** Phones now search with random addresses that change
  often, so one phone shows up under many. Those are grouped by the rest of the probe
  request (what the phone says it supports), which stays the same when the address
  changes, and each group counts as one phone.
- **Everything else uses a fixed address.** Laptops, speakers, cars, smart plugs and
  routers: shown as other devices, with who made them. The first half of a fixed address
  is the maker's ID, looked up in a table of 62 common makers (`firmware/src/makers.h`).
  Some devices also say their model in the probe request (the WPS part).

It shows phones near (strong signals, roughly the same room) and in range (through walls
too) for the last 1, 5 or 15 minutes, the other devices by maker, and the probe requests
every 10 seconds.

![](docs/screen.png)

### How good is it?

It's an estimate:

- **It misses quiet phones.** A phone with its screen off, or already connected, may only
  probe every few minutes.
- **Same-model phones can merge.** Two phones of the same model and software can look
  alike once grouped.
- **It hears through walls.** In a block of flats or a busy street, "in range" includes
  the neighbours. "Near" is the number for the room.
- **It only hears 2.4 GHz.** The ESP32-S3 has no 5 GHz radio, so probe requests phones
  send on 5 GHz are missed. Phones still scan 2.4 GHz often enough to be counted.

## Privacy

Addresses and fingerprints are scrambled with a random number picked at each start, kept
only in memory, and forgotten after 15 minutes. The network names phones ask for are never
read, nor the device names some devices send (they can be a person's name). Only counts,
makers and models are shown or printed.

## Run it

Needs [PlatformIO](https://platformio.org). From `firmware/`:

```bash
pio run -t upload
```

Tap the button to change the time window.

Over serial (115200), `log` prints the counts every 10 seconds, `list` prints the other
devices with their signal strength, `shot` sends the screen to `tools/screenshot.py`, and
`tap X Y` touches the screen there.

To rebuild the maker table, download the IEEE list (3.9 MB) and run `tools/makers.py`:

```bash
curl -L -o data/oui.csv https://standards-oui.ieee.org/oui/oui.csv
```

```bash
python3 tools/makers.py data/oui.csv
```

## Licence

MIT (`LICENSE`).
