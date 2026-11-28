# Benutzerablauf

## Controller und Klemmen erfassen

Der Anwender verbindet den CX7000 mit dem LAN, öffnet die WebUI und
wählt das gefundene Gerät anhand von IP, Name und AMS Net ID. Linux
braucht für die ADS-Abfragen eine Route. Der erste Aufbau sollte nur
den CX7000 mit einem O1→I1-Loopback enthalten.

Der E-Bus-Scan zeigt Hersteller, Produktcode, Revision und Position
der erreichbaren Klemmen. Der lokale ESI-Katalog liefert die
Standard-PDOs der gefundenen Revision. Der Anwender prüft Namen,
Datentyp und Zuordnung jedes Kanals. Die exportierten Modbus-Adressen
gelten für genau diese Topologie und Reihenfolge.

## Als Modbus-I/O-Gerät

Der Anwender öffnet die Vorschau, stellt den Controller-Watchdog auf
100 ms bis 24 h und aktiviert die Konfiguration. Vor einer
Hardwareaktivierung sollen Ziel, vorhandene Anwendung, neue
Konfiguration und Ausgänge sichtbar sein. Die Aktivierung muss die
alten Bootdateien sichern und die neue Konfiguration nach dem
Neustart prüfen. Die allgemeine Hardwareaktivierung aus dem Browser
ist derzeit offen.

Die Live-Ansicht zeigt den Zustand der Eingänge. Ausgänge können zur
Inbetriebnahme mit einem typgerechten Wert überschrieben werden.
Ein aktiver Override hat Vorrang vor Modbus und endet nach Freigabe
oder Deaktivieren. Der geplante Hardwaretransport sendet das
vollständige Ausgangsabbild gemeinsam alle 50 ms, auch während eines
Overrides. Ein unabhängiger Watchdog auf dem CX7000 soll bei
ausbleibenden gültigen Bildern auf die konfigurierten Ersatzwerte
wechseln. Der Simulator verwendet null.

Der JSON-Export dient als Schnittstellenvertrag für eine weitere
Steuerung oder einen Modbus-Client. Er enthält Unit ID, Adressbasis,
Bereich, Registerbreite, Byte- und Wortreihenfolge, Kanalname und
Datentyp.

## Als eigenständige SPS

Der Anwender exportiert dieselbe I/O-Zuordnung als JSON,
`cx7000_io.hpp` und `IO.md`. Die Markdown-Datei erklärt die Pins,
die Datentypen und die Wertebereiche. Sie kann mit einer
Funktionsbeschreibung an eine KI weitergegeben werden.

Das eigene Programm verwendet:

- `setup()` für den Anfangszustand und `loop()` für den zyklischen Code
- `millis()` für Zeitabstände zwischen Aktionen
- `digitalRead()` und `digitalWrite()` für BOOL-Pins
- `analogRead()` und `analogWrite()` für numerische PDO-Pins

Für ein Blinklicht wechselt `loop()` O1 beispielsweise alle 500 ms.
Im laufenden Standalone-Modus bestimmt das SPS-Programm die von ihm
belegten Ausgänge. Modbus-Schreibzugriffe und WebUI-Overrides brauchen
eine explizite Freigabe im Programm, wenn beide Betriebsarten
kombiniert werden sollen.

Linux soll den Sketch kompilieren, die Pin-Zuordnung mit der
ausgewählten Topologie prüfen und das Paket zum Einspielen anbieten.
Der gezeigte C++-Bootpacker beherrscht bereits den festen Codeblock
einer passenden, lokal bereitgestellten Referenz. Das automatische
Einspielen von Sketches aus dem Browser steht aus.

## Blinky-Beispiel lokal bauen

Voraussetzungen für diesen Entwicklungsbuild sind der erzeugte Header
`cx7000_io.hpp` aus dem digitalen Onboard-Profil und eine kompatible
eigene Bootreferenz mit `Port_851.app` und `Port_851.crc`. Die
Referenz muss O1 auf Ausgangsbit 17 und I1–I8 auf Bits 22–29 des
bestehenden SPS-Prozessabbilds abbilden. Das Beispiel berührt nur O1
und benutzt keine Gleitkommaoperationen. Das bestehende Anlagenprogramm
muss für einen Hardwareversuch zuerst gesichert werden.

```sh
sudo apt install g++-arm-linux-gnueabihf
mkdir -p local
# cx7000_io.hpp aus der WebUI nach local/ speichern
arm-linux-gnueabihf-g++ -std=c++20 -Os \
  -DCX7000_WATCHDOG_REFERENCE -I include -I local \
  -mthumb -mcpu=cortex-m7 -mfloat-abi=hard -mfpu=fpv5-d16 \
  -ffreestanding -fpie -fvisibility=hidden -mpic-data-is-text-relative \
  -fno-exceptions -fno-rtti -fno-unwind-tables -fno-asynchronous-unwind-tables \
  -nostdlib -static -no-pie -Wl,--build-id=none,--emit-relocs \
  -T examples/standalone/watchdog-reference.ld \
  examples/standalone/entry.cpp examples/standalone/blinky.cpp -o local/sketch.elf
arm-linux-gnueabihf-objdump -r -j .text local/sketch.elf
arm-linux-gnueabihf-objcopy -j .text -O binary local/sketch.elf local/main.bin
./build/cx7000-bootpack /pfad/zur/Port_851.app local/main.bin local/boot-blinky
```

Für das Beispiel enthält `.text` nur einen relativen Thumb-Aufruf.
Zusätzliche ELF-Abschnitte und nicht vom Bootpacker verarbeitete
absolute Relokationen passen nicht in dieses Referenzformat. Die
Dateien in `local/boot-blinky` sind für eine passende
Controller-Konfiguration bestimmt und gehören nicht ins GitHub-Repo.
