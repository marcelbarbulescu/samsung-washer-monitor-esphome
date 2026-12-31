# Samsung Washer Monitor for ESPHome

Monitor your Samsung washer in Home Assistant. An ESP32 listens to the
serial link (UART) between the panel and main board. It works locally
without a Samsung account or changes to the washer firmware.

**Receive-only.** You cannot start, stop or change a wash remotely.

[Example readings](#what-you-get) · [Safety](#safety) · [Setup](#setup) · [Check the connection](#check-the-connection)

## Main features

- **Live panel readings:** See the program, displayed time and selected
  temperature, spin and rinse settings.
- **Cycle status:** Detect when a wash is running, paused or complete.
  If the panel signals are inconclusive, the status is `Unknown`.
- **[Android notifications](#android-notifications):** Track estimated progress
  in one notification. Only `Completed` triggers the finish alert.
- **Connectivity:** Connect over Wi-Fi or [Thread](#thread-instead-of-wi-fi).
  Thread requires a compatible radio and a border router.

## Choose a configuration

Match `model` to the **control-panel board number**, not the ESP or the
washer's appearance. Read [Safety](#safety) before opening the appliance.

| Panel (tested appliance) | Example YAML |
| --- | --- |
| [DC92-01950B](#connector-pinout-dc92-01950b) (WW11BGA046 washer) | [Wi-Fi](firmware/washer.yaml) or [Thread](firmware/washer-thread.yaml) |
| [DC92-02395A](#dc92-02395a-wiring) (WF45R6100AP/US washer) | [Wi-Fi](firmware/washer-dc92-02395a.yaml) |
| [DC92-02392H](#dc92-02395a-wiring) (WF45T6000AW washer) | [Wi-Fi](firmware/washer-dc92-02392h.yaml) |
| [DC92-02401A](#dc92-02395a-wiring) (DVE45T6000W dryer) | [Wi-Fi](firmware/dryer-dc92-02401a.yaml) |

### Hardware tested

I tested DC92-01950B with an ESP32-C6 SuperMini. [@eyal0](https://github.com/eyal0)
[added and tested DC92-02395A](https://github.com/kralonur/samsung-washer-monitor-esphome/pull/4)
on the WF45R6100AP/US. [@marcelbarbulescu](https://github.com/marcelbarbulescu)
added and tested DC92-02392H (WF45T6000AW washer) and DC92-02401A (DVE45T6000W
dryer) using Seeed Studio XIAO ESP32-C6 boards with BSS138 level shifters.

Each board has been tested on **one washer**. The [parts catalog](https://www.sos-parts.com/display-card-original-control-unit-samsung-dc92-01950b-133080.html)
lists 80 regional variants for DC92-01950B. On another washer, verify the
board, electrical interface, frame format and readings independently.

## Safety

> [!WARNING]
> **Unplug the washer from the mains socket before opening it or changing any
> wiring.** Switching it off at the panel is not enough. Capacitors can stay
> charged after unplugging. If you are not qualified to work on mains-powered
> appliances, do not proceed.
>
> **Disconnect every washer lead, including power and ground, before using
> USB.** Never attach a PC, USB cable or grounded test equipment to the ESP
> while it is connected to the washer. Use network logs and updates instead.

This is an experimental modification. **ESP32 GPIO is not 5 V tolerant.**
Use a suitable 5 V to 3.3 V UART level shifter. Voltage translation does not
establish mains isolation. The receive circuit, power supply and off-state
behavior have not been qualified. If you cannot establish a safe interface
and enclosure, do not install the monitor.

Samsung's [English repair guide](https://downloadcenter.samsung.com/content/EU/202507/20250709163659233/Repair_Guide_Washer_English.pdf)
does not cover this modification.

## Setup

Start with the ESP on its own, disconnected from the washer. Use
[ESPHome Device Builder](https://esphome.io/install/getting-started/)
([installation guide](https://esphome.io/install/)). The examples target
`esp32-c6-devkitc-1` with ESP-IDF. All example YAML files validate with
ESPHome 2026.10.2 and 2026.12.1.

1. Copy **one** [example YAML](#choose-a-configuration) into your Device
   Builder configuration directory. For Wi-Fi, use `washer.yaml` on DC92-01950B
   or `washer-dc92-02395a.yaml` on DC92-02395A. ESPHome fetches the
   [external component](components/samsung_washer/) from this repository's
   `main` branch. You don't need to copy any C++ files.
2. Add the keys in [`secrets.example.yaml`](firmware/secrets.example.yaml)
   to your private `secrets.yaml` without replacing existing entries. Set
   `wifi_ssid`, `wifi_password`, a unique `ota_password` and a generated
   [`api_encryption_key`](https://esphome.io/components/api/#configuration-variables).
   For [Thread instead of Wi-Fi](#thread-instead-of-wi-fi), follow the
   dataset instructions before validating.
3. Check `model` and the [RX pins](#component-configuration). GPIO1 receives
   all readings. GPIO2 is optional. Use **9600 baud** for DC92-01950B or
   **38400 baud** for DC92-02395A. Both use 8N1 (8 data bits, no parity,
   1 stop bit). On DC92-02395A, the
   `cn803_…` substitutions refer to **CN3**. Choose **Validate**.
4. Choose **Install** and flash the ESP over USB **with every washer lead
   disconnected**. Add the node to Home Assistant through the
   [ESPHome integration](https://www.home-assistant.io/integrations/esphome/)
   using its network address and API encryption key. You can check network
   access now. There will be no washer readings yet.
5. Disconnect USB. Review [Safety](#safety) and the wiring for
   [DC92-01950B](#connector-pinout-dc92-01950b) or
   [DC92-02395A](#dc92-02395a-wiring) before installation. Only restore
   mains power after the appliance is safely reassembled.

## Check the connection

With the panel on, open **Samsung washer** in Home Assistant. Look for
**UART link active** under **Diagnostic**. An available ESPHome device
only confirms the network connection.

1. Wait for **UART link active** to turn **On**. The component has received
   a valid frame on the readings input.
2. Select a program on the panel without starting a wash. Check that
   **Program indicator** and **Displayed time** match the panel. Change the
   selection to confirm that the readings follow it.
3. If the link stays off, check the selected board, baud rate and primary
   input against the [pin table](#component-configuration). Use network logs
   only. Unplug the washer before inspecting the wiring.

The [examples](#choose-a-configuration) use **GPIO1 for all readings**.
GPIO2 only adds raw traffic to the [diagnostic log](#contributing).
Both inputs are receive-only and require 5 V to 3.3 V level shifting.

```mermaid
flowchart TD
    uart["3.3 V UARTs"] -->|Optional| extra["GPIO2 RX"]
    uart -->|Required| primary["GPIO1 RX"]
    extra -->|Raw bytes| capture["Raw capture"]
    primary -->|Raw bytes| capture
    primary -->|Valid frames| sensors["Sensors"]
    capture --->|When enabled| logs["Network log"]
```

By default the component checks the link every two seconds. If the last
valid primary frame is at least five seconds old at a check, the link turns
off and **Cycle status** becomes `Unknown`. Other readings can keep their
last values. Check both device availability and the UART link before using
the readings in automations.

## What you get

<img src="docs/images/home-assistant-demo.webp" width="338" alt="Home Assistant Sensors card showing Cotton, 40 °C, 800 rpm, two rinses and 1:05 on the display">

**Demo:** This is the Home Assistant device page for my DC92-01950B. I
replayed recorded panel readings and simulated the `Running` status.

Both boards report the program, temperature, spin and rinse selections,
displayed time (including Delay End), door-lock indicator and cycle status.
These are **panel indications**, not measurements of water temperature,
drum speed, door security or wash stages.

- **DC92-01950B** also reports Option, Panel on, Bubble Soak and Easy Iron.
- **DC92-02395A / DC92-02392H** add cycle stage (`Wash`, `Rinse`, `Spin`),
  soil selection, add garment, Self Clean reminder, child lock, Pre Soak, delay
  and alarm (plus Steam on DC92-02395A; `Activewear` replaces `Sanitize` on
  DC92-02392H).
- **DC92-02401A** (dryer) reports cycle status, cycle stage (`Drying`,
  `Cooling`, `Wrinkle Prevent`), dryer programs, dryness, temperature, time,
  Wrinkle Prevent, Eco Dry, Damp Alert, Sensor Dry, filter check, child lock,
  drum light and alarm. See the [indicator and byte mappings](#dc92-02395a-readings).

### Why cycle status can be unknown

After a reboot or a gap in UART data, the monitor needs fresh evidence.
A lit panel with a program selected does not mean a wash has started.

- **DC92-01950B:** `Running` needs a Start event and three program
  indicator blinks. The monitor can miss Start if it boots mid-cycle. Pause
  and completion have their own events. A blank panel must persist for two
  seconds before the monitor reports `Off`.
- **DC92-02395A / DC92-02392H / DC92-02401A:** Three consecutive blink edges on the status light within
  two seconds indicate `Running` (preventing a single power-on LED transition
  from pulsing `Running` → `Paused`). After that, two seconds without a change
  mean `Paused`. `End` (or `0` at cycle end) and blank `0x23`/`0x33` frames
  after reaching `<= 2` minutes remaining report `Completed`, while powering
  off from idle or cancelling mid-cycle reports `Off`.

Natural finishes appear in recorded data. Cancellations, errors and other
programs need more testing.

## Android notifications

The [Home Assistant blueprint](home-assistant/blueprints/washer_notification.yaml)
updates one Android notification. It estimates progress from the displayed
time, not wash stages. A paused wash shows a fixed time. Delay End shows
the scheduled finish instead of a progress bar.

Only `Completed` triggers **Wash finished**, not a countdown reaching zero.
`Off`, unknown or unavailable status clears the notification.

1. Allow [Companion app notifications](https://companion.home-assistant.io/docs/notifications/notifications-basic/).
   Copy the blueprint to
   `/config/blueprints/automation/samsung_washer/washer_notification.yaml`
   and reload automations.
2. Create a dedicated **Number helper** with minimum `0`, maximum `172800`,
   step `1` and unit `s`. Start it at zero.
3. Create an automation from the blueprint. Select **Cycle status**,
   **Displayed time** and the helper. Enter your phone's
   `notify.mobile_app_…` action and the dashboard or device path to open
   when you tap the notification.

## Thread instead of Wi-Fi

Use [`washer-thread.yaml`](firmware/washer-thread.yaml) for DC92-01950B.
For DC92-02395A, keep its own example and **replace** the `wifi:` block
with the `network:` and `openthread:` blocks from the Thread example.
Keep the model, UARTs and entities unchanged.

[OpenThread](https://esphome.io/components/openthread/) needs a compatible
802.15.4 radio (such as the ESP32-C6, C5 or H2), a Thread border router and
an IPv6 route from Home Assistant. The node joins as a full Thread device
(FTD) and can act as a router. API traffic, logs and OTA all use Thread.

> [!WARNING]
> This configuration has no Wi-Fi fallback. If you switch over Wi-Fi OTA
> with the wrong dataset or no IPv6 route, recovery may require USB.
> Disconnect **every washer lead** before connecting USB.
>
> **Keep the dataset private.** It contains the Thread network key.
> The example uses `!include`, not `!secret`, so `esphome config` can
> print the entire dataset. Do not share that output.

1. Get the active dataset as a hex TLV string from your preferred network
   under **Settings → Devices & services → Thread** if Home Assistant manages
   the border router. Otherwise use `ot-ctl dataset active -x` on the
   OpenThread border router.
2. Copy [`secrets-thread.example.yaml`](firmware/secrets-thread.example.yaml)
   to `secrets-thread.yaml` beside the device YAML. Replace the `tlv` value.
   Keep the API key and OTA password in `secrets.yaml`. Wi-Fi keys are unused.
3. Return to [Setup](#setup) to validate and install the **device YAML**.
   Ignore any Device Builder card for `secrets-thread.yaml`. Do not install it.

## Photos (DC92-01950B)

![Tested Samsung control-panel layout](docs/images/control-panel.webp)

This is my WW11BGA046 panel. Check the installed board number before
using this pinout. A matching layout alone does not establish compatibility.

## Connector pinout (DC92-01950B)

> [!WARNING]
> [Unplug the washer first](#safety). Keep USB and grounded equipment
> disconnected. The UART signals are 5 V, not safe for direct ESP input.

<img src="docs/images/display-board-pinout.webp" width="480" alt="DC92-01950B board oriented vertically, with CN803 above CN201 and pin 1 at the top of each connector">

In this photo, **pin 1 is at the top** of both connectors. Count downwards:
CN803 has eight pins and CN201 has four. Check the pin 1 arrows on your PCB.
The white wire marked CN803 pin 1 in my harness. Do not rely on wire color.

### CN803

| Pin | Signal | Checks and use |
| --- | --- | --- |
| 1 | MAIN_UI_RX | Readings, 5 V to 3.3 V for GPIO1 |
| 2 | MAIN_UI_TX | Raw data, 5 V to 3.3 V for GPIO2 |
| 3 | RESET | Unverified. Do not use. |
| 4 | 5 V | Same rail as CN201 pin 1 |
| 5 | SGND | Ground, as on CN201 pin 2 |
| 6 | 12 V | Unverified. Do not use. |
| 7 | N/C | Unverified. Do not use. |
| 8 | POWER_BUTTON | Power button connects it to pin 5 |

Reference: [Samsung WW6000T service manual, §5-3 “DISPLAY PCB (5000_UI)”](https://manuals.plus/m/f48da46b4831fc53fcb9898bab72945a4b6ee0bb1638cdc777d67fa09850af2a.pdf), with [UART and 5 V/12 V supply description on printed p. 87 / viewer p. 90](https://www.manualslib.fr/manual/406510/Samsung-Ww1-T-Serie.html?page=90). The reference pin labels above were supplied during the original research; the full numbered diagram could not be independently reopened.

Samsung's RX and TX labels describe the panel. **Both ESP pins are inputs.**
I confirmed the UART signals and power-button contact. I also checked
continuity from 5 V to 5 V and from ground to ground across the connectors.
Those checks do not establish mains isolation or verify the other pins.

### CN201

| Pin | My board |
| --- | --- |
| 1 | 5 V; same rail as CN803 pin 4; used to power my ESP |
| 2 | Ground; same as CN803 pin 5 |
| 3–4 | Unidentified programming/debug signals; not connected to the monitor |

These power/ground assignments come from my continuity and operating-voltage checks. No programming/debug protocol was confirmed.

### Prototype photos and voltage dividers

I used tape to hold the ESP32-C6 in the space behind the panel. Do not
copy this mounting method.

<img src="docs/images/washer-monitor-installed.webp" width="310" alt="ESP32-C6 prototype temporarily taped inside the control panel">
<img src="docs/images/esp32-c6-wiring.webp" width="310" alt="Prototype with two resistor dividers on the ESP32-C6 inputs">

> [!WARNING]
> **Not recommended:** the resistor voltage dividers in the photo above and the diagram below are just my prototype hack. Use a proper **5 V→3.3 V UART level shifter** instead.

<details>
<summary>How the prototype dividers worked and why not to copy them</summary>

Each signal had its own divider. I used two 10 kΩ resistors in series for
each 20 kΩ leg.

```text
Samsung UART ── 10 kΩ ──┬── ESP UART RX
                       │
                      20 kΩ
                       │
Samsung ground ────────┴── ESP GND
```

The inputs were separate: CN803 pin 1 to GPIO1, pin 2 to GPIO2, with
ground on CN803 pin 5 / CN201 pin 2. Never join the two signals. Check
actual signal levels and component tolerances against the ESP input limits.

> [!IMPORTANT]
> **If you build this yourself, prefer a proper 5 V→3.3 V UART level shifter rather than copying the resistor dividers.** I used dividers because I already had 10 kΩ resistors on hand and only needed 9600 baud receive. A passive divider has real limitations:
> - **Tight voltage margin:** 10 kΩ / 20 kΩ turns 5.00 V into ~3.33 V, leaving little headroom if the washer's 5 V rail runs high or resistor tolerances shift the ratio.
> - **Power-off / back-powering behavior:** if the washer drives UART high while the ESP is unpowered, current can flow into the ESP input protection network.
> - **Higher source impedance:** resistor dividers and wiring capacitance slow signal edges and reduce noise margin compared with a level shifter.
> - **Receive-only (`5 V → 3.3 V`):** a passive divider only steps voltage down; it cannot step a 3.3 V ESP TX output up to 5 V.

</details>

This is my prototype, not a recommended permanent mounting method or a qualified wiring guide.

## DC92-02395A wiring

Reported by [@eyal0](https://github.com/eyal0) in [#3](https://github.com/kralonur/samsung-washer-monitor-esphome/issues/3) for his WF45R6100AP/US; **DC92-02392H** (WF45T6000AW washer) and **DC92-02401A** (DVE45T6000W dryer) share the exact same bare display PCB (`WM_PBA_A_PJT_DSP Rev 1.5`), connector pinout (`CN6` pin 1 = 5 V, pin 5 = GND; `CN3` pin 4 = readings RX, pin 3 = secondary RX) and 33-byte `38400 8N1` frame format. The board is shown on [page 36 of the WF45R6100AP/US service manual](https://www.manualslib.com/manual/3313659/Samsung-Wf45r6100ap-Us.html?page=36#manual).

> [!WARNING]
> [Unplug the washer first](#safety). Keep USB disconnected. Use a 5 V to
> 3.3 V UART level shifter. **Do not power the ESP from CN5 or CN7.** Those
> 5 V pins use a different rail. @eyal0 observed speaker problems and ESP
> brownouts and reboots on that rail.

![DC92-02395A control-panel layout on the WF45R6100AP/US](docs/images/dc92-02395a-control-panel.webp)

On this WF45R6100AP/US, @eyal0 used **CN6** for 5 V and ground. CN3, CN5,
CN6 and CN7 shared ground. The UART signals are on **CN3**, not CN803:

- **Pin 4** carries all readings. The example uses GPIO1 after translation.
- **Pin 3** carries optional raw diagnostics. The example uses GPIO2 after
  translation. Both streams use 38400 baud, 8N1.

The back of the removed control panel has clips at the marked positions.
There may be additional clips. **Leave the white shield in place.** It clips
onto the display, which can crack if you remove the shield. The connectors
are accessible with it in place.

![Back of the removed DC92-02395A control panel with the release clips circled](docs/images/dc92-02395a-panel-clips.webp)

![DC92-02395A board with 5 V and GND on CN6, and RX on CN3 pin 4 and TX on CN3 pin 3 marked](docs/images/dc92-02395a-pinout.webp)

<details>
<summary>How @eyal0 connected the two inputs</summary>

CN6 had no header, so @eyal0 added a connector. He back-probed CN3 and
insulated the wires with Kapton tape. Green is pin 4 and yellow is pin 3
in this photo only.

![CN3 back-probed with green and yellow wires and insulated with Kapton tape](docs/images/dc92-02395a-back-probe.webp)

</details>

## Component configuration

If you already have an ESPHome node, copy the `external_components`, `uart`
and `samsung_washer` blocks and the RX substitutions from the matching
example. On a different ESP board, review the target, framework, logger
and available RX pins. The examples use the ESP32-C6 USB Serial/JTAG logger.

1. Set `model` to the panel board. `DC92-01950B` is the default (32-byte
   readings). `DC92-02395A`, `DC92-02392H` and `DC92-02401A` use 33 bytes at
   38400 baud (underscore spellings such as `dc92_02395a` also work). ESPHome
   rejects entities the selected board cannot supply.
2. Assign `uart_id` to the readings UART (`cn803_pin1_uart`). For a single
   input, remove `secondary_uart_id` and the entire `cn803_pin2_uart` block.
   Each UART needs a distinct ID and a single reader. Do not enable UART
   debug `dummy_receiver`.
3. Set `cn803_pin1_rx_pin` and, if used, `cn803_pin2_rx_pin`. On DC92-02395A
   those names refer to **CN3**, not a connector marked CN803.

   | Input after level shifting | DC92-01950B | DC92-02395A |
   | --- | --- | --- |
   | GPIO1 (readings) | CN803 pin 1 | CN3 pin 4 |
   | GPIO2 (optional) | CN803 pin 2 | CN3 pin 3 |

   Both inputs use **8N1**. **DC92-01950B** uses **9600 baud**. **DC92-02395A** uses **38400 baud**. Verify connector numbering on your board; do not connect the 5 V UART signals directly to ESP GPIO. Prefer a proper 5 V→3.3 V UART level shifter over the prototype resistor dividers.
4. In Device Builder, **Validate**, then **Install**. First USB installation requires every washer lead disconnected. Later updates can use network OTA (Wi-Fi or Thread).
5. [Check the connection](#check-the-connection) before enabling automations.

All entities are optional. You can add ESPHome options such as `id`, `icon`,
filters and automations. Removing an entity does not disable cycle tracking.
`update_interval` controls link checks, not the rate of incoming frames.

<details>
<summary>Migrate from the original YAML and parser header</summary>

Remove the old `includes: washer_parser.h`, washer globals, interval,
template entities and UART debug lambdas before adding the component.
Keep the entity names to preserve Home Assistant history and automations.
If other YAML refers to old ESPHome IDs such as `cycle_status` or
`packet_diagnostics`, set each `id` explicitly on its new entity.

</details>

### DC92-02395A readings

<details>
<summary>Panel lights, display segments and frame bytes</summary>

Byte numbers count from 0 at the `5A` header.

| Entity | Values | Source |
| --- | --- | --- |
| Cycle status | `Running` after three status-light blink edges; `Paused` when it holds still for two seconds; `Unknown` before the first blink; `Completed` on `End` / `0` or blank byte 29 `0x23`/`0x33` at `<= 2` min remaining; `Off` on blank byte 29 `0x03`/`0x13` (or idle/cancel `0x23`/`0x33` chime) | Byte 7 bit 6, bytes 11/13/15, byte 29 |
| Cycle stage | Washers: `Wash`, `Rinse`, `Spin` (preview combinations with `>>` while idle); Dryer (`DC92-02401A`): `Drying`, `Cooling`, `Wrinkle Prevent` (`Drying >> Cooling` while idle); `None` when off/completed | Bit 7 of bytes 13, 15, 17 (plus byte 7 `0x10` blink on `0` display for `Wrinkle Prevent`) |
| Program indicator | `DC92-02395A`: `Normal`, `Heavy Duty`, `Whites`, `Bedding`, `Sanitize`, `Rinse & Spin`, `Perm Press`, `Delicates`, `Quick Wash`, `Self Clean`. `DC92-02392H`: `Activewear` replaces `Sanitize`. `DC92-02401A`: `Normal`, `Heavy Duty`, `Bedding`, `Activewear`, `Sanitize`, `Delicates`, `Perm Press`, `Quick Dry`, `Time Dry`, `Air Fluff` | Bits 6–7 of bytes 6, 8, 10, 12, 14 |
| Temp. / Dryness selection | Washers `temperature_selection`: `Cold`, `2`, `3`, `4`, `Hot`; Dryer `dryness_selection`: `Less`, `2`, `3`, `4`, `More` (`No indicator` when dark) | Bit 0 of bytes 12, 10, 8, 6, 4 |
| Rinse / Dryer Temp. selection | Washers `rinse_selection`: `0` to `5`; Dryer `temperature_selection`: `No indicator`, `Low`, `2`, `3`, `4`, `High` | Byte 3, low 5 bits |
| Spin / Dryer Time selection | Washers `spin_selection`: `0`, `No Spin`, `2`, `3`, `4`, `High`; Dryer `time_selection`: `No indicator`, `20 min` to `60 min` | Byte 5, low 5 bits |
| Soil / Wrinkle Prevent | Washers `soil_selection`: `0`, `Light`, `2`, `3`, `4`, `Heavy`; Dryer `wrinkle_prevent_indicator`: On when selected or latched across the 1 Hz post-cycle blink | Byte 7, low 5 bits |
| Displayed time | `H:MM`, Delay End `1h` to `24h`, `End`, or 2–3 character 7-segment text such as `dC`, `4C`, `5C`, `UE` or `Sud` | Bytes 11, 13, 15 (segments a–g in bits 0–6; a blank leading digit is zero) |
| Add garment / Sensor Dry indicator | Washers `add_garment_indicator` / `DC92-02401A` `sensor_dry_indicator`: On when set | Byte 17 bit 0 |
| Door lock / Filter check indicator | Washers `door_lock_indicator` (on when set, except during a `dC` door-open warning) / `DC92-02401A` `filter_check_indicator` (on when set or latched across its 1 Hz blink) | Byte 17 bit 1 |
| Self Clean / Dryer Child lock | Washers `self_clean_indicator` (on when set or latched across its 1 Hz reminder blink) / `DC92-02401A` `child_lock_indicator` (on when set) | Byte 17 bit 2 |
| Washer Child lock / Dryer Alarm | Washers `child_lock_indicator` (on when set) / `DC92-02401A` `alarm` (on when clear) | Byte 17 bit 3 |
| Steam / Damp Alert indicator | `DC92-02395A` `steam_indicator` / `DC92-02401A` `damp_alert_indicator`: On when set | Byte 5 bit 6 |
| Pre Soak / Eco Dry indicator | Washers `pre_soak_indicator` / `DC92-02401A` `eco_dry_indicator`: On when set | Byte 3 bit 5 |
| Delay indicator | Washers only: On when set, including the dark half of its 1 Hz blink while a delayed cycle waits | Byte 3 bit 6 |
| Drum light | `DC92-02401A` only: On while the interior drum lamp is lit (opening the door wakes UART even from `Off`; clears when closed, after the ~2 min lamp timer, or on UART timeout) | Byte 29 bit 4 |
| Alarm | On when sound-off LED is dark (`DC92-02395A`: byte 7 bit 5; `DC92-02392H` dedicated Alarm Off button: byte 5 bit 6; `DC92-02401A`: byte 17 bit 3) | Model-specific sound-off bit clear |

Rinse, spin and soil bars fill from bit 4 downward; a pattern that is not a solid bar is `Unknown`. Option, panel-on, Bubble Soak and Easy Iron are not decoded. Child lock and alarm keep their last value through Off, Completed and power-on dial-sweep frames, which turn off every setting LED.

</details>

## Contributing

[Report an issue](https://github.com/kralonur/samsung-washer-monitor-esphome/issues)
with the washer model, board number, expected reading and actual panel
behavior. Please keep the firmware receive-only.

For decoding problems, use **network logs only**. Enable **UART raw capture**
(`uart_raw_capture`), record one panel action, then turn capture off. The
switch defaults to off on reboot. The `washer.raw` tag shows up to 64 bytes
per line, including malformed data. The log labels are the same on both boards:

- `CN803 pin 1` is the readings input (CN3 pin 4 on DC92-02395A).
- `CN803 pin 2` is the optional input (CN3 pin 3 on DC92-02395A).

Review logs and photos before sharing. Never post credentials, Thread
datasets, backups or compiled firmware.

### Development checks

The [CI workflow](.github/workflows/tests.yml) uses Python 3.13 and ESPHome
2026.10.2. Install that version in your Python environment and run these
checks from the repository root with a C++17 compiler:

```sh
python -m unittest discover -s tests -p 'test_*.py'
g++ -std=c++17 -Wall -Wextra -pedantic firmware/test_parser.cpp -o /tmp/washer-parser-test
/tmp/washer-parser-test /dev/null 32 0
esphome compile tests/component.yaml
tests/.esphome/build/washer-component-test/.pioenvs/washer-component-test/program
```

The parser runs built-in tests even with an empty input. To test a binary
capture, replace `/dev/null 32 0` with the file, frame length and expected
valid-frame count. The component test exercises ESPHome entities and filters
with in-memory UARTs on a host, not a washer. A passing run prints
`PASS: component runtime tests`.

To compile `firmware/washer.yaml` against a local checkout before publishing, replace its external component source with:

```yaml
external_components:
  - source:
      type: local
      path: ../components
    components: [samsung_washer]
```

## License

Original project code and configuration are available under the [MIT License](LICENSE). ESPHome and other dependencies retain their own licenses; this does not relicense them. Distributing compiled firmware also requires complying with the licenses of its included components; this project publishes source/configuration, not firmware binaries. Linked Samsung manuals and other third-party material are not covered by this license.

Not affiliated with Samsung.
