# ESP32 IR / RF Controller

**A phone-controlled universal remote built with an ESP32: it captures, saves and replays infrared remote signals, and sends 433 MHz messages with an optional CC1101 module.**

![The web interface with saved signals and live log](images/application.png)

| Prototype | Top view |
|---|---|
| ![ESP32 with the IR receiver and transmitters on a breadboard](images/device1.jpeg) | ![The same prototype from above](images/device2.jpeg) |

*The photos show the infrared part, without the optional CC1101 radio module.*

## What it does

- **Web interface:** control everything from a phone or computer browser, no app needed.
- **Automatic IR capture:** point a remote at the receiver and the signal appears on the page with its protocol, code and raw timing.
- **10 saved slots:** name a signal and keep it in flash memory, even after a power loss.
- **Replay:** send any captured or saved signal from either of two IR transmitters.
- **Hold mode:** repeats a signal for a set number of seconds, like holding a remote button.
- **Manual codes:** enter a NEC, Samsung, Sony, RC5, RC6 or Panasonic code by hand.
- **Universal power:** sends power codes for common TV and projector brands.
- **433 MHz radio:** sends text messages through an optional CC1101 module.
- **Live log:** shows system events on the page as they happen.

## How it works

```mermaid
flowchart LR
    Remote[IR remote] --> RX[IR receiver]
    RX --> ESP[ESP32]
    Phone[Phone browser] <-- WiFi --> ESP
    ESP --> TX[2 IR transmitters]
    TX --> Device[TV or projector]
    ESP -- SPI --> RF[CC1101 433 MHz radio]
    ESP <--> Flash[Saved slots in flash]
```

## Hardware

| Module | Used for |
|---|---|
| ESP32 Dev Module | Main controller and web server |
| IR receiver, 38 kHz | Capturing remote signals |
| 2 IR transmitters | Sending signals |
| CC1101 module, 433 MHz (optional) | Sending radio messages |

## Wiring

| Module | Pin | ESP32 |
|---|---|---|
| IR receiver | OUT | GPIO 14 |
| IR transmitter 1 | Signal | GPIO 17 |
| IR transmitter 2 | Signal | GPIO 16 |
| CC1101 | SCK | GPIO 18 |
| CC1101 | MISO | GPIO 19 |
| CC1101 | MOSI | GPIO 23 |
| CC1101 | CSN / CS | GPIO 25 |
| CC1101 | GDO0 | GPIO 26 |
| CC1101 | VCC | 3V3 (**not 5V**) |
| All modules | GND | GND |

If you use bare IR LEDs instead of transmitter modules, drive them through a transistor and a resistor.

## Getting started

1. Install the ESP32 boards package in the Arduino IDE.
2. Install the `IRremoteESP8266` and `RadioLib` libraries from the Library Manager. For `RadioLib` choose version **7.8.1**, because version 8 changed the functions used here.
3. Copy `ir_rf_controller/secrets_example.h`, name the copy `secrets.h` and enter your WiFi name and password.
4. Open `ir_rf_controller/ir_rf_controller.ino`, select **ESP32 Dev Module** and upload it.
5. Open the Serial Monitor at 115200 baud. The IP address appears after `OPEN IN BROWSER`.
6. Open that address, or `http://irremote.local`, in a browser on the same WiFi network.

Without a CC1101 module the infrared features still work and the page shows the radio as not ready.

## An engineering detail

The receiver sits next to the transmitters, so the device would record its own signals. Captures are ignored for a short time around every transmission, and repeated frames from the same button press are filtered by comparing raw timings with a tolerance.

## Responsible use

Use it only with devices you own or have permission to control, and follow your local rules for 433 MHz transmission. The web page has no password, so run it only on a network you trust.
