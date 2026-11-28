# open-cx7000

Linux-Werkzeug für den Beckhoff CX7000. Der Browser dient zur
Geräteauswahl, I/O-Konfiguration und Diagnose. Derselbe C++-Prozess
stellt das Prozessabbild auch über Modbus TCP bereit.

## Schnellstart unter Debian oder Ubuntu

Das Repository über **Code → Clone** klonen und im geklonten Ordner
die folgenden Befehle ausführen. Der erste Build lädt die offizielle
Beckhoff-AdsLib. Der Build benötigt CMake 3.23 oder neuer und einen
C++20-Compiler.

```sh
sudo apt install build-essential cmake git libboost-dev libtinyxml2-dev rapidjson-dev libssl-dev
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

CMake lädt die in `CMakeLists.txt` festgelegte Revision der offiziellen
Beckhoff-AdsLib. Für Offline-Builds kann man mit
`-DCX7000_ADS_SOURCE=/pfad/zum/ADS-checkout` einen lokalen Checkout
verwenden. Python und Windows sind für den Build des Linux-Werkzeugs
überflüssig.

## Minimalaufbau mit einem echten CX7000

1. Den CX7000 mit 24 V DC versorgen. Die Anschlüsse für CPU (`Us`) und
   Multifunktions-I/O (`Up`) entsprechend der Gerätebeschriftung
   versorgen. Für den Loopback am spannungsfreien Aufbau **O1** mit
   **I1** verbinden. Bei O1 keine externe Spannung einspeisen. Es sind
   keine zusätzlichen EtherCAT-Klemmen nötig.
2. Den CX7000 per Ethernet ins selbe IPv4-LAN wie den Linux-Rechner
   verbinden. Die Geräte-IP liefert der DHCP-Server oder die am
   Controller installierte Netzkonfiguration.
3. `./build/open-cx7000 discover` listet antwortende Controller. Für
   eine vorgegebene IP geht auch `./build/open-cx7000 discover <IP>`.
4. Falls Linux noch keine ADS-Route hat, `./build/open-cx7000 route <IP>`
   ausführen. Das Programm bestimmt die lokale IPv4-Adresse über die
   Linux-Routingtabelle, prüft die Identität des Ziels und fragt das
   Controller-Passwort im Terminal ab. Das Kennwort bleibt außerhalb
   des Exports.
5. `./build/open-cx7000 serve` starten. Im Browser
   `http://127.0.0.1:8080` öffnen und **Find controllers**,
   dann **Scan E-bus** wählen. Bei einem vorhandenen Master liest der
   Scanner die physisch erreichbaren EtherCAT-Identitäten. Ein
   nicht antwortender Master ergibt **unavailable** statt einer
   vermeintlich bestätigten Zahl. Die Vorschau zeigt das digitale
   Onboard-Profil.
6. Sind weitere EtherCAT-Klemmen vorhanden, den zugehörigen ESI-Katalog
   lokal entpacken und mit `--esi /pfad/zum/katalog` angeben. Revision,
   Produktcode und Hersteller müssen zum Gerät passen. Die Vorschau
   berechnet Einträge der standardmäßig belegten PDOs. Eine passende
   ESI-Datei allein garantiert noch keine auf dem Controller aktivierbare
   Konfiguration.

Die Linux-Standardports 8080 und 1502 brauchen kein Root. Mit
`--web-address`, `--modbus-address`, `--http-port` und `--modbus-port`
lassen sich die Listener anpassen. Modbus TCP hat hier keine
Authentifizierung. Den Modbus-Port nur für die vorgesehenen
Steuerrechner im Anlagennetz zugänglich machen.

[Versorgung und Anschlüsse am CX7000](https://infosys.beckhoff.com/content/1033/cx7000/9743561483.html)
· [Multifunktions-I/Os](https://infosys.beckhoff.com/content/1033/cx7000/981352551510374264587.html)
· [ESI-Katalog von Beckhoff](https://download.beckhoff.com/download/configuration-files/io/ethercat/xml-device-description/Beckhoff_EtherCAT_XML.zip)

### Wenn der CX7000 im Browser fehlt

- Bei getrennten VLANs oder blockiertem UDP-Broadcast die IP aus der
  DHCP-Liste verwenden und bei **IPv4 (optional)** eintragen.
- Wenn die Suche klappt, der Scan aber einen ADS-Fehler zeigt, die
  Route aus Schritt 4 prüfen. Die erfolgreiche Suche bestätigt nur,
  dass der Controller auf UDP-Discovery antwortet.
- Wenn das Gerät auch mit vorgegebener IP fehlt, zuerst den
  Ethernet-Link und die IP-Zuordnung prüfen. Beim Loopback außerdem
  die separate I/O-Versorgung `Up` kontrollieren.

## Optional ohne Hardware ausprobieren

Den Simulator mit `./build/open-cx7000 serve --simulate` starten.

1. `http://127.0.0.1:8080` öffnen. Der Simulator hat acht digitale
   Eingänge, vier digitale Ausgänge und eine Rückführung von O1 auf I1.
2. Unter **Channel names and Modbus addresses** beispielsweise I1 in
   **Rückführung** umbenennen. Namen dürfen bis zu 256 Unicode-Zeichen
   enthalten.
3. Ein Watchdog-Intervall zwischen **100** und **86400000 ms** wählen.
   **Activate** startet das simulierte Prozessabbild.
4. Bei O1 **ON** und **Override** wählen. Unter **Live values** zeigt
   I1 innerhalb einer Sekunde **ON** an. Mit **Release override** lässt
   sich der Schalter wieder freigeben.
5. Über die drei Export-Schaltflächen die Konfiguration herunterladen.

Der Modbus-TCP-Server ist standardmäßig auf `127.0.0.1:1502` mit Unit
ID 1 erreichbar. FC 05 schaltet Coil 0 (O1) ein. FC 02 liest Discrete
Input 0 (I1). Ein einzelner Modbus-Schreibbefehl verfällt nach dem
eingestellten Timeout. Ein Override bleibt bis zur Freigabe aktiv.
Nach der Freigabe gilt der letzte noch frische Modbus-Wert. Liegt kein
frischer Wert vor, gilt der Ausgangswert null. Übertragung und
Controller-Watchdog sind getrennte Aufgaben.

| Funktion | Bereich | Zugriffe |
| --- | --- | --- |
| Digitaler Eingang | Discrete Input | FC 02 |
| Digitaler Ausgang | Coil | FC 01, FC 05, FC 15 |
| Numerischer Eingang | Input Register | FC 04 |
| Numerischer Ausgang | Holding Register | FC 03, FC 06, FC 16 |

Adressen beginnen bei null. Die Wörter eines Mehrwortwerts werden vom
höchstwertigen zum niedrigstwertigen übertragen. Jedes Wort verwendet
die Modbus-Byte-Reihenfolge. Acht-Bit-Werte liegen im unteren Byte.
Schreibzugriffe müssen sämtliche Wörter des Zielwerts gemeinsam liefern.
Die vollständige Zuordnung steht im JSON-Export.

## Ein Ordner pro Aufbau

Zum Einstieg kann man die drei Downloads in einen selbst gewählten
Ordner speichern, etwa `~/cx7000-projects/loopback/`.

```text
loopback/
├── config.json         exportierte I/O- und Modbus-Zuordnung
├── cx7000_io.hpp       aus derselben Zuordnung erzeugte C++-Pins
├── IO.md              lesbare Kanal- und Pinliste
├── sketch.cpp          optionaler SPS-Quellcode
├── build/              lokal erzeugte Dateien
└── backups/            lokale Sicherungen des Controllers
```

Für ein reines Modbus-Projekt reicht `config.json`. Sobald ein Sketch
dazukommt, sollten die drei Exporte und der Quellcode gemeinsam
versioniert werden. Nach einer Änderung an Namen oder Belegung alle
drei Dateien aus derselben Vorschau neu exportieren.

## Eigenständiges SPS-Programm

Die WebUI exportiert drei Dateien derselben Vorschau.

| Datei | Verwendung |
| --- | --- |
| `config.json` | Modbus-Adressen, PDO-Identität, Datentypen und Eigenschaften je Kanal |
| `cx7000_io.hpp` | Typisierte Pin-Konstanten für eigene C++-Quellen |
| `IO.md` | Lesbare Zuordnung vom Kanalnamen zum C++-Pin und zur Modbus-Adresse, mit Rohwertbereich und Signalbeschreibung |

Der Header verwendet die Schnittstelle in `include/cx7000/sketch.hpp`.
Ein Programm implementiert Arduino-ähnliche Methoden `setup()` und
`loop()`. Der Adapter ruft `setup()` einmal beim Start und `loop()`
zyklisch auf. `millis()` liefert die Zeit modulo 2³² in Millisekunden.
Ein Zeitabstand wie `millis() - letzterWechsel >= 500` bleibt beim
Überlauf korrekt.

```cpp
void loop()
{
    digitalWrite(cx7000::io::io_O1, digitalRead(cx7000::io::io_I1));
}
```

Numerische Kanäle verwenden `analogRead(pin)` und bei Ausgängen
`analogWrite(pin, wert)`. Der C++-Typ folgt dem PDO. Es gibt keine
globale 0–1023-Skala. Für einen EL3208-0010 im dokumentierten
Pt1000-Standardmodus entspricht beispielsweise ein Rohwert von
`2350` genau `23,50 °C`. Ein anderer CoE-Modus kann dieselben
Bits als Widerstandswert interpretieren.

Die Aufgaben für Mensch oder KI lassen sich mit `IO.md`,
`cx7000_io.hpp` und dem Zeit- und Funktionsziel beschreiben.
Der Export ändert die Firmware auf dem Controller nicht. Der
[geplante Ablauf zur Aktivierung und zum Einspielen](docs/workflow.md)
beschreibt den nächsten Schritt.

[EL3208-0010, technische Daten](https://infosys.beckhoff.com/content/1031/el32xx/10190835595.html)

## Aktueller Stand

- Die LAN-Suche und ADS-Route wurden mit einem CX7000 im LAN geprüft.
- Der Simulator unterstützt WebUI und Modbus TCP mit gemeinsamem
  Prozessabbild, Livewerten und Override.
- Die drei Exporte wurden aus derselben Vorschau geprüft. Der
  C++-Export diente zum Cross-Compile des Blinky-Sketches.
- Auf dem Prüfgerät lief dieser C++-Sketch mit einer lokal
  bereitgestellten Bootreferenz. Dabei wurde die physische Brücke
  O1 → I1 über ADS gelesen. Sieben aufeinanderfolgende Intervalle
  im Zeitmaß des Controllers betrugen jeweils 500 ms. Danach wurde
  die bisherige Anwendung wiederhergestellt.
- Der allgemeine Hardware-Compiler, die Aktivierung aus der WebUI und
  der einstellbare Geräte-Watchdog mit 50-ms-Bildübertragung sind
  weiterhin in Arbeit.

## Lizenz

Eigene Quellen und Dokumentation stehen unter der [MIT-Lizenz](LICENSE).
Die [Hinweise zu Drittkomponenten](docs/third-party.md) beschreiben,
welche Dateien lokal bereitgestellt werden und welche Lizenzen gelten.
