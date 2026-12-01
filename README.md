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

## Erster Start im Simulator

Den Server mit `./build/open-cx7000 serve` starten.

1. `http://127.0.0.1:8080` öffnen und unter **Devices** den
   **CX7000 Simulator** auswählen. Er hat acht digitale Eingänge,
   vier digitale Ausgänge und eine Rückführung von O1 auf I1.
   Mit `serve --simulate` ist der Simulator bereits ausgewählt.
2. Unter **Channel names and Modbus addresses** beispielsweise I1 in
   **Rückführung** umbenennen. Namen dürfen bis zu 256 Unicode-Zeichen
   enthalten.
3. Ein Watchdog-Intervall zwischen **100** und **86400000 ms** wählen.
   **Activate** startet das simulierte Prozessabbild.
4. Bei O1 **Override** drücken und danach **ON** wählen. Unter **Live values** zeigt
   I1 innerhalb einer Sekunde **ON** an. Die Frontansicht zeigt
   gleichzeitig die LEDs von O1 und I1.
5. **Disconnect simulated link** unterbricht das Senden des
   Ausgangsbildes. Sobald der Watchdog abläuft, gehen beide LEDs aus.
   **Reconnect simulated link** sendet wieder das aktuelle Bild.
   Ein weiterer Klick auf **Override** gibt O1 frei. Die
   Vorgabewerte sind dann ausgegraut.
6. Über die drei Export-Schaltflächen die Konfiguration herunterladen.
   Der JSON-Export ist eingerückt und bleibt maschinenlesbar.

Der Modbus-TCP-Server ist standardmäßig auf `127.0.0.1:1502` mit Unit
ID 1 erreichbar. FC 05 schaltet Coil 0 (O1) ein. FC 02 liest Discrete
Input 0 (I1). Ein einzelner Modbus-Schreibbefehl verfällt nach dem
eingestellten Timeout. Ein Override bleibt bis zur Freigabe aktiv.
Nach der Freigabe gilt der letzte noch frische Modbus-Wert. Liegt kein
frischer Wert vor, gilt der Ausgangswert null. Übertragung und
Controller-Watchdog sind getrennte Aufgaben.

Die schematische Frontansicht zeigt alle 16 Klemmen, Versorgung,
Ethernet und USB sowie den microSD-Steckplatz unter der Abdeckung.
Der gezeichnete Draht verbindet O1 an Klemme 7 mit I1 an Klemme 2.
LEDs und Live-Werte aktualisieren sich auf derselben Seite.
[Beckhoff, Aufbau](https://infosys.beckhoff.com/content/1033/cx7000/9743231499.html)
· [E-Bus-Anzeigen](https://infosys.beckhoff.com/content/1031/cx7000/9948411659.html)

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

## Inbetriebnahme ohne TwinCAT-Bootreferenz

Dieser Weg erzeugt die Bootdateien unter Linux aus dem Quellcode und
überträgt sie per ADS auf den CX7000. Voraussetzung ist die vorhandene
Beckhoff-Runtime mit internem E-Bus und eine funktionierende ADS-Route.
Am Labor-CX7000 wurden der physische Scan ohne PLC-Bootdateien und der
Betrieb zweier vollständig unter Linux erzeugter Projekte geprüft. Das
Modbus-TCP-Gateway las Eingänge, und ein eigenständiges C++-Programm
lieferte fortlaufende Zyklen und Analogmesswerte. In beiden Projekten
erreichten alle 14 Klemmen mit insgesamt 257 Kanälen den Zustand `OP`.
Die Übertragung im Labor erfolgte mit einem Linux-ADS-Prüfwerkzeug.
Bei den Labortests blieben alle Ausgänge auf null. Die reguläre
Web-Upload-Funktion und weitere CX7000-Firmwarestände stehen noch für
eigene Hardwaretests aus. Native NOVRAM-Persistenz ist in vollständig
generierten PLC-Projekten derzeit nicht verfügbar.

Beide Sicherungsordner für die folgenden Befehle müssen neu sein und
auf dem Linux-Rechner liegen.

1. Ermittle die IPv4-Adresse des Zielgeräts mit `open-cx7000 discover`.
   Richte bei Bedarf die ADS-Route mit `open-cx7000 route ZIEL_IPV4` ein.
   Installiere das Bootprojekt für den EtherCAT-Master.

   ```sh
   open-cx7000 bootstrap-master ZIEL_IPV4 SICHERUNG_VOR_MASTER
   ```

   Auf einem bereits projektierten Gerät bestätigt `--replace-project`
   den Austausch des laufenden Bootprojekts. Der Befehl sichert die
   bisherige Konfiguration und die PLC-Bootdateien, installiert das
   Masterprojekt, startet TwinCAT neu und prüft die Anmeldung des
   E-Bus-Masters über ADS.

2. Lies den physischen Strang ein. Der Scan enthält die Positionen und
   genauen ESI-Identitäten in Reihenfolge.

   ```sh
   open-cx7000 bootstrap-scan ZIEL_IPV4 --esi ESI_ORDNER > scan.json
   ```

3. Erzeuge und installiere anhand des Scans das I/O-SPS-Programm mit
   Watchdog. Diese Erstinstallation benötigt mindestens eine E-Bus-Klemme.

   ```sh
   open-cx7000 bootstrap-generated ZIEL_IPV4 scan.json PROJEKT_ORDNER SICHERUNG_VOR_SPS --esi ESI_ORDNER
   ```

   Der Befehl prüft die Klemmen vor der Installation erneut. Nach dem
   Neustart verifiziert er PLC `RUN` und die Klemmen in `OP`. Beim
   Gateway prüft er das Ausgangsabbild auf Nullwerte. Mit
   `--sketch PROGRAMM.cpp` installiert er einen eigenen Sketch, der
   beim Booten startet, und prüft dessen fortlaufende Zyklen. Bei einem
   Fehler versucht der Befehl, die vorherigen Bootdateien
   wiederherzustellen. Nach erfolgreicher Prüfung gibt er den
   Paketordner aus. Danach kannst du das Gateway aktivieren. Ein
   installiertes Projekt mit derselben generierten PLC-Runtime lässt
   sich über die WebUI neu kompilieren und hochladen.

Solange ADS erreichbar ist, übernimmt `bootstrap-restore` die
Wiederherstellung. Wenn beide Stufen installiert sind, spiele zuerst
`SICHERUNG_VOR_SPS` und dann `SICHERUNG_VOR_MASTER` zurück.

```sh
open-cx7000 bootstrap-restore ZIEL_IPV4 SICHERUNGSORDNER
```

Falls ADS ausfällt, schalte den CX7000 aus und stelle seine SD-Kopie
wieder her oder mounte die Karte für die manuelle Wiederherstellung.
Kopiere aus `original/` der ADS-Sicherung `CurrentConfig.xml` nach
`TwinCAT/3.1/Boot/` und die vorhandenen `Port_851.*` nach
`TwinCAT/3.1/Boot/Plc/`. Entferne dabei nur Dateien, die im
Abschnitt zum Ausgangsstand in `manifest.txt` als `absent` markiert
sind. Für eine Inbetriebnahme über die gemountete SD-Karte
stehen `bootstrap-master-sd`, `bootstrap-generated-sd` und
`bootstrap-restore-sd` zur Verfügung.

## Erstinstallation mit lokaler Bootreferenz

Mit `bootstrap-sd` lässt sich ein neuer Controller unter Linux mit einem
I/O-Gateway einrichten, wenn `Port_851.app` und `Port_851.crc` auf seiner SD
fehlen. Die native TwinCAT-Laufzeit muss auf der Karte vorhanden sein. Der
erste Build benötigt zwei lokal bereitgestellte Eingaben.

- Eine kompatible Bootreferenz von einem funktionierenden Open-CX7000-Aufbau
  mit demselben CX7000-Firmwarestand. `boot-backup` speichert dafür das
  passende APP/CRC-Paar, `CurrentConfig.xml` und den leeren Autostart-Marker
  in einem neuen Verzeichnis. Ein beliebiges TwinCAT-Programm eignet sich
  wegen der benötigten PLC-Task- und Speicherstruktur nicht als Referenz.
- Eine `config.json` aus einem Scan oder einem vorhandenen Open-CX7000-Build
  mit genau der **Klemmenreihenfolge, Revision und PDO-Auswahl** des Zielaufbaus.
  Bei einer Werkskonfiguration fehlt der konfigurierte EtherCAT-Master für
  den ersten Online-Scan. Daher dient dieser Export zunächst als I/O-Plan.
  Die Seriennummern der einzelnen Klemmen dürfen abweichen.

Für einen neuen Strang kannst du den Plan auch direkt aus den ESI-Identitäten
in physischer Reihenfolge erzeugen. Dabei gelten die Standard-PDOs der
angegebenen Revisionen. Das folgende Beispiel beschreibt genau eine
EL1004 mit der ESI-Revision `0x00120000`.

```sh
open-cx7000 bootstrap-plan --esi ESI_ORDNER 2:0x03ec3052:0x00120000 > config.json
```

Die Erstinstallation unterstützt die dokumentierten linearen E-Bus-Aufbauten
mit mindestens einer Klemme und einem TwinCAT-Systemstart in RUN.

Ermittle IPv4-Adresse und AMS Net ID des **Zielgeräts** im LAN mit
`open-cx7000 discover`, bevor du es ausschaltest. Mounte seine Karte oder
eine vollständige Kopie davon unter Linux. Der Pfad in `SD_ROOT` beginnt
mit dem Verzeichnis, in dem `CX7000Loader.bin` liegt. Projektordner und
Sicherung liegen auf dem Linux-Rechner.

```sh
open-cx7000 boot-backup REFERENZ_CX_IPV4 REFERENZ_ORDNER
open-cx7000 bootstrap-sd SD_ROOT REFERENZ_ORDNER config.json \
  ZIEL_IPV4 ZIEL_AMS_NET_ID PROJEKT_ORDNER NEUER_SICHERUNGSORDNER \
  --esi ESI_ORDNER
```

Der Befehl prüft die Referenz, setzt die unterstützten AMS-Felder auf das
Zielgerät und baut das Gateway mit dem I/O-Plan. Er sichert den Ausgangsstand
der Karte und installiert das neue Bootprojekt mit Autostart. Die
gerätebezogenen Netzwerk-, Lizenz- und Zertifikatsdateien stammen weiterhin
von der Zielkarte. Eine vorhandene PLC-Anwendung, ein unvollständiges
APP/CRC-Paar oder eine fremde aktive TwinCAT-Konfiguration lösen einen
Abbruch aus.

Hänge die SD aus und starte den CX7000. Richte bei Bedarf die ADS-Route mit
`open-cx7000 route ZIEL_IPV4` ein. Prüfe dann den ausgegebenen Paketordner,
bevor du das Gateway aktivierst.

```sh
open-cx7000 bootstrap-check ZIEL_IPV4 PAKET_ORDNER
```

Die Prüfung liest PLC `RUN`, die Konfiguration, die Klemmen in `OP` und das
Ausgangsabbild mit Nullwerten über ADS. Danach kannst du den CX7000 in der
WebUI scannen, `Activate` wählen oder wie gewohnt eine neue I/O-SPS oder
einen eigenen Sketch bauen. Bei fehlgeschlagenem Erststart hängst du die
Karte wieder unter Linux ein und stellst ihre Bootdateien aus der Sicherung
wieder her.

```sh
open-cx7000 bootstrap-restore-sd SD_ROOT SICHERUNGSORDNER
```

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
   `http://127.0.0.1:8080` öffnen und **Scan for devices** anklicken.
   Beim gewünschten LAN-Gerät **Scan E-bus** wählen. Bei einem vorhandenen Master liest der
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
lassen sich die Listener beim Start anpassen. **Modbus TCP → TCP port**
ändert in der WebUI den Port für den laufenden Server. Ein erfolgreicher
Wechsel trennt die bestehenden Modbus-Verbindungen. JSON- und
Markdown-Export zeigen den tatsächlich verwendeten Port. Für einen
festen Startwert dient `--modbus-port`.

Die Geräteliste zeigt Name, IPv4-Adresse und AMS Net ID. Jeder
Server verwaltet jeweils ein ausgewähltes Gerät. Modbus TCP hat hier keine
Authentifizierung. Den Modbus-Port nur für die vorgesehenen
Steuerrechner im Anlagennetz zugänglich machen.

### I/O-SPS im Browser kompilieren und hochladen

Für den ARM-Build zusätzlich die Linux-Crosscompiler installieren:

```sh
sudo apt install gcc-arm-none-eabi libstdc++-arm-none-eabi-dev libnewlib-dev
./build/open-cx7000 serve --esi /pfad/zum/esi-katalog --projects ~/cx7000-projects/controller
```

Nach **Scan for devices → Scan E-bus** zeigt **I/O-SPS kompilieren**
die aus dem Scan ermittelte Kanalzahl. Der Button erzeugt die typisierten
SPS-Verknüpfungen, kompiliert den ARM-C++-Empfänger mit Watchdog und
packt die Bootanwendung. **Upload** sichert den Controller, überträgt
Anwendung und Konfiguration und prüft PLC RUN, E-Bus OP sowie die
Quittung für ein Ausgangsbild mit Nullwerten. Danach startet **Activate**
den Modbus-/WebUI-Betrieb. Compile und Upload zeigen ihren Fortschritt
ohne Neuladen der Seite.

Der Compiler erzeugt ein variables Prozessabbild mit bis zu 64 KiB je
Richtung. BOOL, vorzeichenbehaftete und vorzeichenlose Ganzzahlen sowie
`float` und `double` werden anhand der PDO-Breite zugeordnet. Für den
Aufbau CX7000 + EL1004 + EL2008 + EL1862 + EL2872 entstehen einschließlich
Onboard-I/Os **28 DI und 28 DO**. Identität und Revision müssen exakt im
ESI-Katalog vorliegen. Native Startbefehle, PDO-Zuordnung und Kopierregeln
werden unter Linux erzeugt. Unter **PDO-Auswahl** kann der Anwender andere
vom ESI angebotene PDOs wählen; ungültige Kombinationen werden abgewiesen.
Das erweitert die Softwareunterstützung; neue Klemmtypen und Betriebsarten
benötigen weiterhin eine Prüfung am realen Aufbau. Die Größenangabe ist
die Grenze der Software-ABI, kein zugesicherter EtherCAT-Durchsatz.

Die generische Konfiguration unterstützt skalare PDOs mit konkreten
ESI-Angaben zu SyncManagern/FMMUs und Standard-CoE/FoE. Änderungen der
PDO-Zuordnung benötigen die entsprechende CoE-Fähigkeit der Klemme;
feste Zuordnungen erscheinen schreibgeschützt. Unbekannte Datentyp-Aliase,
zusammengesetzte Datentypen, andere Mailboxprotokolle und herstellerspezifisch
dynamische oder Oversampling-PDOs werden ausdrücklich abgewiesen.
Die Plattformkonfiguration ist auf lineare E-Bus-Stränge (KK) und
auflösbare Standard-DC-Einstellungen mit `OSFac=1` begrenzt. Ein einzelnes
Klemmenfenster muss in einen nativen Ethernet-Frame passen; die nativen
Framepuffer teilen sich höchstens 64 KiB. Nicht unterstützte Einstellungen
werden vor dem Upload abgewiesen.

Ein geänderter Scan, Kanalname, Watchdog oder Modbus-Port verlangt einen
neuen Build. Beim Upload werden außerdem die gespeicherte Referenz und
das Kompilat erneut geprüft. Projektdateien und Sicherungen bleiben im
privaten Projektordner; ohne `--projects` liegt er unter
`~/.local/share/open-cx7000`. Python, Windows und TwinCAT XAE werden
für diesen Ablauf nicht aufgerufen.

[Versorgung und Anschlüsse am CX7000](https://infosys.beckhoff.com/content/1033/cx7000/9743561483.html)
· [Multifunktions-I/Os](https://infosys.beckhoff.com/content/1033/cx7000/981352551510374264587.html)
· [ESI-Katalog von Beckhoff](https://download.beckhoff.com/download/configuration-files/io/ethercat/xml-device-description/Beckhoff_EtherCAT_XML.zip)

### Wenn der CX7000 im Browser fehlt

- Bei getrennten VLANs oder blockiertem UDP-Broadcast die IP aus der
  DHCP-Liste verwenden und bei **IPv4 (optional)** eintragen.
- Die AMS Net ID ist die Adresse des Geräts innerhalb von Beckhoff ADS.
  Die Gerätesuche ermittelt sie automatisch aus der Antwort des CX7000.
  `0x745` bedeutet, dass eine ADS-Abfrage keine rechtzeitige Antwort
  erhalten hat. [Beckhoff ADS-Fehlercodes](https://infosys.beckhoff.com/content/1033/tcplclib_tc2_system/374277003.html)
- Wenn die Suche klappt, der Scan aber einen ADS-Fehler zeigt, die
  Route aus Schritt 4 prüfen. Die erfolgreiche Suche bestätigt nur,
  dass der Controller auf UDP-Discovery antwortet.
- Wenn das Gerät auch mit vorgegebener IP fehlt, zuerst den
  Ethernet-Link und die IP-Zuordnung prüfen. Beim Loopback außerdem
  die separate I/O-Versorgung `Up` kontrollieren.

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

Eigene Arduino-ähnliche C++-Programme lassen sich unter Linux kompilieren
und als eigenständige Anwendung auf den CX7000 laden. Dazu zusätzlich
die Cortex-M7-Toolchain installieren:

```sh
sudo apt install gcc-arm-none-eabi libstdc++-arm-none-eabi-dev libnewlib-dev
```

Im WebUI nach dem Hardware-Scan den Quelltext im Sketch-Editor schreiben
oder über **C++-Datei laden** eine `.cpp`- oder `.ino`-Datei übernehmen.
**Sketch kompilieren** zeigt Code-, Daten-, BSS- und Modulgröße.
**Upload** sichert den bisherigen Stand, lädt den Sketch und prüft seine
Kennung, den Zykluszähler und den E-Bus. Der Sketch läuft danach auf
dem Controller, auch wenn Linux oder der Browser nicht mehr verbunden ist.
Eine Quelltextänderung verlangt vor dem nächsten Upload einen neuen Build.

**Sketch stoppen** pausiert das Programm und setzt seine Ausgänge auf
null. **Sketch starten** setzt es mit den erhaltenen Variablen fort.
Das Deaktivieren des Live-Monitors beendet nur die Beobachtung; zum
Pausieren des Programms dient ausdrücklich **Sketch stoppen**. Modbus
und WebUI-Overrides schreiben im Sketch-Modus keine konkurrierenden
Ausgangswerte.

Die WebUI exportiert drei Dateien derselben Vorschau.

| Datei | Verwendung |
| --- | --- |
| `config.json` | Modbus-Adressen, PDO-Identität, Datentypen und Eigenschaften je Kanal |
| `cx7000_io.hpp` | Typisierte Pin-Konstanten für eigene C++-Quellen |
| `IO.md` | Lesbare Zuordnung vom Kanalnamen zum C++-Pin und zur Modbus-Adresse, mit Rohwertbereich und Signalbeschreibung |

Für eigene Programme liefern `Arduino.h` beziehungsweise
`cx7000/arduino.hpp` die freien Funktionen `millis()`, `digitalRead()`,
`digitalWrite()` und `pinMode()`. Ein Programm implementiert `setup()`
und `loop()`. Die Runtime initialisiert globale und statische Daten,
nullt BSS, ruft globale C++-Konstruktoren und danach einmal `setup()`
auf. Anschließend wird `loop()` zyklisch aufgerufen. `pinMode()` prüft
die im I/O-Projekt festgelegte Richtung; es ändert keine Hardware-Multiplexer.
`millis()` liefert die Zeit modulo 2³² in Millisekunden.
Ein Zeitabstand wie `millis() - letzterWechsel >= 500` bleibt beim
Überlauf korrekt.

```cpp
#include <Arduino.h>
#include "cx7000_io.hpp"
using namespace cx7000::io;

unsigned long letzterWechsel = 0;

void setup()
{
    pinMode(digital_outputs[0], OUTPUT);
    digitalWrite(digital_outputs[0], LOW);
}

void loop()
{
    if (millis() - letzterWechsel >= 500) {
        letzterWechsel = millis();
        digitalWrite(digital_outputs[0], !digitalRead(digital_outputs[0]));
    }
}
```

`digital_inputs` und `digital_outputs` enthalten die typisierten Pins
des Scans. Die benannten Pins stehen ebenfalls im exportierten Header
und in `IO.md`. Die Eingabe wird als C++20 kompiliert; Hilfsfunktionen
müssen vor ihrer Verwendung deklariert sein. Eine automatische
Arduino-IDE-Prototypenerzeugung findet nicht statt.

Programme dürfen globale Variablen, initialisierte Arrays, BSS,
Klassenkonstruktoren, lokale statische Variablen, Hilfsfunktionen und
Funktionszeiger verwenden. Integer-, 64-Bit- und Gleitkommaberechnungen
werden mit der Cortex-M7-Toolchain gebaut. Der Modulbereich umfasst
höchstens **960 KiB insgesamt**, einschließlich Code, Daten, BSS,
der unveränderten Kopie der Initialdaten und Relokationsmetadaten.
Der bisherige 424-Byte-MAIN-Block enthält nur noch den Einsprung in
dieses größere Modul.

Die Umgebung ist freestanding: Ausnahmen, RTTI sowie Betriebssystem-
und beliebige Arduino-Boardbibliotheken werden nicht mitgeliefert.
`loop()` muss zügig zurückkehren; Zeitabläufe sollten `millis()` nutzen.
Start/Stopp wird zwischen den Zyklusaufrufen ausgewertet. Ein unabhängiges
Abbrechen einer Endlosschleife ist noch nicht nachgewiesen. Der
Netzwerk-Watchdog des I/O-Empfängers gehört zum I/O-Modus; ein autonomer
Sketch hängt nicht vom Empfang solcher Telegramme ab.

Eigene Programme verwenden numerische Kanäle mit `analogRead(pin)` und
`analogWrite(pin, wert)`. Bei numerischen Exporten folgt der C++-Typ
dem PDO. Es gibt keine
globale 0–1023-Skala. Für einen EL3208-0010 im dokumentierten
Pt1000-Standardmodus entspricht beispielsweise ein Rohwert von
`2350` genau `23,50 °C`. Ein anderer CoE-Modus kann dieselben
Bits als Widerstandswert interpretieren.

Die WebUI zeigt veröffentlichte Programmvariablen, Logmeldungen und
Zyklusdiagnosen. `CX_EXPORT(variable)` erlaubt typisierte Diagnosezugriffe,
`CX_EXPORT_READONLY(variable)` schützt Werte vor Änderungen.
Retain-API, Startreihenfolge und die noch offene physische NOVRAM-Prüfung
stehen in [Runtime-API](docs/runtime-api.md) und
[NOVRAM-Audit](docs/native-retain-audit.md). SD-Dateifunktionen gehören
nicht zum Umfang. Ein unabhängiger CPU-Watchdog ist experimentell und
standardmäßig gesperrt; seine sichere Wiederaufnahme ist am Gerät offen.

Gespeicherte Referenzen lassen sich vollständig offline unter Linux bauen:

```sh
./build/open-cx7000 sketch-build REFERENZ_ORDNER config.json programm.cpp PROJEKT_ORDNER --esi ESI_ORDNER
# I/O-Empfänger statt eigenem Programm: programm.cpp durch - ersetzen.
```

Der Referenzordner enthält `Port_851.app`, `Port_851.crc`,
`CurrentConfig.xml` und `Port_851.autostart`. Die WebUI verlangt vor dem
Upload einen aktuellen Online-Scan und einen dazu passenden Build.

Die Aufgaben für Mensch oder KI lassen sich mit `IO.md`,
`cx7000_io.hpp` und dem Zeit- und Funktionsziel beschreiben.
Der Export allein ändert die Anwendung auf dem Controller nicht.
Den Build-, Upload- und Prüfablauf beschreibt [Benutzerablauf](docs/workflow.md#als-eigenständige-sps).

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
- Der Linux-ADS-Sender und der ARM-Watchdog wurden am selben Prüfgerät
  mit O1 → I1 geprüft. Beim eingestellten Watchdog von 500 ms wurde
  der Low-Pegel 543 ms nach dem letzten Sendeaufruf beobachtet.
- **Activate** verbindet die WebUI bei installiertem ARM-Empfänger
  mit den verknüpften Kanälen. Auf Hardware wurden Modbus-Schreiben
  und -Lesen über O1 → I1 sowie der WebUI-Override verifiziert.
  Die CLI kann passende Bootpaare sichern, installieren und wiederherstellen.
  Dieser Ablauf wurde mit dem Empfänger am CX7000 geprüft: O1 → I1
  schaltete, der 500-ms-Watchdog wurde nach 545 ms als AUS gelesen,
  und anschließend wurden alle ursprünglichen Bootdateien bytegenau
  wiederhergestellt und RUN bestätigt.
  Die WebUI kann aus dem Scan eine digitale I/O-SPS kompilieren und
  hochladen. Dabei werden passende native EtherCAT-Startprofile
  weiterverwendet; das Erzeugen beliebiger neuer Startprofile steht aus.
  Für CX7000 + EL1004 + EL2008 + EL1862 + EL2872 wurden alle 56
  Kanäle zugeordnet. Die 16 Rückführungen EL2872 → EL1862, Modbus,
  Override und Watchdog wurden am Gerät geprüft. Die Abschaltung
  wurde 558 ms nach Beginn des letzten Sendeaufrufs bei 500 ms
  konfiguriertem Watchdog gelesen.
  [Bootpaar installieren](docs/workflow.md#bootpaar-sichern-installieren-und-wiederherstellen)
  · [ARM-Empfänger und Datenformat](docs/workflow.md#arm-empfänger-prüfen)
- Ein größeres natives Sketch-Modul mit initialisierten globalen Daten,
  BSS, Konstruktor und Funktionszeiger lief auf dem CX7000. Es schaltete
  die EL2872→EL1862-Rückführung eigenständig; Pause, Fortsetzung und
  fortlaufender Zykluszähler wurden geprüft. Die große Variante von
  `examples/custom/ring_sequencer.cpp` mit 166.552 Byte Modulgröße,
  einem initialisierten Array von 64 KiB und einem BSS-Array von 32 KiB
  besteht die QEMU-Prüfungen und lief auf dem CX7000. Alle 16
  EL2872→EL1862-Schritte, eigenständiger Betrieb über vier Sekunden,
  Pause/Fortsetzung und erneuter Lauf nach Controller-Reset wurden
  bestätigt. Danach wurde der vorherige Stand bytegenau wiederhergestellt.

## Lizenz

Eigene Quellen und Dokumentation stehen unter der [MIT-Lizenz](LICENSE).
Die [Hinweise zu Drittkomponenten](docs/third-party.md) beschreiben,
welche Dateien lokal bereitgestellt werden und welche Lizenzen gelten.
