# Benutzerablauf

## Controller und Klemmen erfassen

Der Anwender verbindet den CX7000 mit dem LAN, öffnet die WebUI und
klickt oben auf **Scan for devices**. Der Simulator und die antwortenden
LAN-Geräte stehen in derselben Liste. Beim LAN-Gerät startet
**Scan E-bus** die Vorschau dieses Geräts. Linux
braucht für die ADS-Abfragen eine Route. Der erste Aufbau sollte nur
den CX7000 mit einem O1→I1-Loopback enthalten.

Der E-Bus-Scan zeigt Hersteller, Produktcode, Revision und Position
der erreichbaren Klemmen. Der lokale ESI-Katalog liefert die
Standard-PDOs der gefundenen Revision. Der Anwender prüft Namen,
Datentyp und Zuordnung jedes Kanals. Die exportierten Modbus-Adressen
gelten für genau diese Topologie und Reihenfolge.

## Als Modbus-I/O-Gerät

Der Anwender öffnet die Vorschau, stellt den Controller-Watchdog auf
100 ms bis 24 h und aktiviert die Konfiguration. Für echte Hardware
muss der zum Bootprojekt passende ARM-Empfänger bereits installiert
sein. **Activate** prüft die laufende Anwendung und wartet auf die
Quittung für ein vollständiges Ausgangsbild mit Nullwerten. Danach
schaltet der Gateway die verknüpften Kanäle frei. In der Vorschau
enthaltene Kanäle ohne Verknüpfung erscheinen als **Unmapped**.

Nach dem Scan bietet die WebUI **PDO-Auswahl**, **I/O-SPS kompilieren**
und danach **Upload**. Linux erzeugt die Zuordnung der digitalen und
numerischen I/Os in variable Prozessabbilder, kompiliert den ARM-Empfänger
mit Netzwerk-Watchdog und lädt Anwendung und `CurrentConfig.xml` gemeinsam.
Startprofile und PDO-Konfiguration werden aus den passenden ESI-Daten
abgeleitet. Unbekannte Revisionen oder nicht unterstützte Betriebsarten
führen zu einem Fehler. Neue Hardwarekombinationen müssen am Gerät
geprüft werden.

Die Live-Ansicht zeigt den Zustand der Eingänge. Ausgänge können zur
Inbetriebnahme mit einem typgerechten Wert überschrieben werden.
Ein aktiver Override hat Vorrang vor Modbus und endet nach Freigabe
oder Deaktivieren. Im Simulator geht das gesamte Ausgangsbild alle
50 ms an den Geräte-Watchdog. Mit **Disconnect simulated link**
stoppt die Übertragung und die Ausgänge fallen nach Ablauf des
Watchdogs auf null. Ein weiterhin gesetzter Override wird bei
**Reconnect simulated link** erneut übertragen. Bei einem Fehler der
Hardwareverbindung deaktiviert der Linux-Gateway die Sitzung und
verwirft den letzten Sollwert. Der Watchdog im CX7000 setzt die
Ausgänge bei ausbleibenden Bildern zurück.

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
- `digitalRead()` und `digitalWrite()` für die typisierten BOOL-Pins
- `pinMode()` zur Prüfung der bereits projektierten Pinrichtung

Für ein Blinklicht wechselt `loop()` einen Ausgang beispielsweise alle
500 ms. Die Runtime liefert die gescannten Pins als `digital_inputs`,
`digital_outputs` und als benannte Konstanten aus `cx7000_io.hpp`.
`Arduino.h` beziehungsweise `cx7000/arduino.hpp` stellt die freien
Arduino-ähnlichen Funktionen bereit. Der Modulcompiler verwendet bis zu
64 KiB Prozessabbild pro Richtung und unterstützt typisierte numerische
Kanäle über `analogRead()` und `analogWrite()`. Die
[Runtime-API](runtime-api.md) beschreibt Diagnose, Retain und Laufzeitgrenzen.

Unter Debian oder Ubuntu benötigen eigene Programme die Cortex-M7-
Toolchain:

```sh
sudo apt install gcc-arm-none-eabi libstdc++-arm-none-eabi-dev libnewlib-dev
```

Die WebUI bietet nach dem bestätigten Hardware-Scan einen Sketch-Editor
und **C++-Datei laden**. Nach Eingabe oder Übernahme einer `.cpp`-/`.ino`-
Datei erzeugt **Sketch kompilieren** den Cortex-M7-Code, prüft die
Relokationen und packt das native Bootmodul. Code-, Daten-, BSS- und
gesamte Modulgröße stehen im Status. Der Quelltext wird als C++20 gebaut;
Hilfsfunktionen benötigen normale C++-Deklarationen vor ihrer Verwendung.

**Upload** prüft die unveränderte Referenz und den seit dem Build
unveränderten Quelltext, sichert den Controller und lädt Anwendung und
I/O-Konfiguration. Nach dem Start werden Sketch-Kennung, Konfigurations-
Tag, fortlaufender Zykluszähler und E-Bus OP geprüft. Das eigene Programm
läuft danach unabhängig vom Browser und vom Linux-Rechner.

**Sketch stoppen** pausiert es zwischen zwei Zyklen und setzt die
Ausgänge auf null. **Sketch starten** setzt es mit den erhaltenen
Variablen fort. Das Deaktivieren des Live-Monitors stoppt den Sketch
nicht. Modbus und Overrides bleiben beim Beobachten eines eigenen
Programms lesend, damit sie seine Ausgänge nicht gleichzeitig steuern.

Der Modulstart stellt initialisierte globale Daten aus einer
unveränderten Vorlage her, nullt BSS, korrigiert Modulzeiger und ruft
C++-Konstruktoren vor `setup()` auf. Die Vorlage und die ursprünglichen
Relokationswerte erlauben einen erneuten Start ohne doppelte
Adresskorrektur. Globale Variablen, Arrays, lokale statische Variablen,
Hilfsfunktionen, Funktionszeiger und 64-Bit-/Gleitkommaberechnungen sind
damit verwendbar. Der feste 424-Byte-MAIN-Block ist nur der Einsprung;
das Programm liegt in einem zusätzlichen geprüften Modulbereich.
Dieser umfasst höchstens **960 KiB einschließlich Code, Daten, BSS,
Initialdatenvorlage und Relokationsmetadaten**.

Die Toolchain baut freestanding ohne Ausnahmen und RTTI. Betriebssystem-
Bibliotheken und beliebige Arduino-Boardbibliotheken sind nicht Teil
dieser Laufzeit. `loop()` muss zurückkehren; Start/Stopp kann einen
bereits laufenden Zyklus nicht unterbrechen. Eine unabhängige
Präemption einer Endlosschleife ist bisher nicht nachgewiesen.
Der Netzwerk-Watchdog des I/O-Empfängers steuert den I/O-Modus;
autonome Sketches benötigen keine fortlaufenden Linux-Telegramme.

Ein eigener Linux-Build mit globalen Daten, BSS, Konstruktor und
Funktionszeiger wurde auf dem CX7000 ausgeführt und über die physische
EL2872→EL1862-Brücke sowie Pause/Fortsetzung geprüft. Die große Variante
von `examples/custom/ring_sequencer.cpp` wird durch
`CX7000_TABLE_WORDS=16384` und `CX7000_HISTORY_WORDS=8192` aktiviert.
Sie umfasst 166.552 Byte Modulgröße mit 64 KiB initialisiertem Array
und 32 KiB BSS-Array und besteht die QEMU-Prüfungen. Auf dem CX7000
wurden alle 16 EL2872→EL1862-Schritte, vier Sekunden eigenständiger
Betrieb, Pause mit Null-Ausgängen und weiterlaufendem Zykluszähler,
Fortsetzung und erneuter Lauf nach einem Controller-Reset bestätigt.
Anschließend wurden ursprüngliche Anwendung und Konfiguration
bytegenau wiederhergestellt und PLC RUN geprüft.

Der Build ist auch über die Linux-CLI möglich:

```sh
mkdir -p local/projects local/backups
./build/open-cx7000 sketch-compile <CX7000-IPv4> sketch.cpp local/projects --esi /pfad/zum/esi-katalog
# PROJECT bezeichnet den vom Compiler ausgegebenen neuen Projektordner.
./build/open-cx7000 boot-install-io <CX7000-IPv4> PROJECT local/backups/before-sketch
./build/open-cx7000 receiver-status <CX7000-IPv4>
./build/open-cx7000 sketch-stop <CX7000-IPv4>
./build/open-cx7000 sketch-start <CX7000-IPv4>
```

Der Projektordner enthält Quelltext, ELF, Modul, native Bootanwendung,
alte und neue I/O-Konfiguration, Exporte und Compilerlog. Für einen
abweichenden lokalen AMS-Absender unterstützt `sketch-compile`
`--local-ams NETID`; die anderen gezeigten Befehle akzeptieren die
lokale AMS Net ID als letztes Argument. Die Sicherung benötigt wie
bei den übrigen Bootbefehlen einen neuen Zielordner.

Das Sequenzbeispiel lässt sich zusätzlich mit dem ARM-Testprogramm unter
QEMU prüfen. `PROJECT` ist sein vom Linux-Compiler erzeugter Projektordner.
Der Test lädt dieselben Modulbytes an zwei verschiedene Adressen und
prüft Konstruktoren, Daten, Zeiger, erneute Initialisierung, Pause und
Uhrenausfall. Er ersetzt die physische I/O-Prüfung nicht.

```sh
sudo apt install g++-arm-linux-gnueabihf qemu-user-static
arm-linux-gnueabihf-g++ -std=c++20 -O2 -static -I include \
  tests/custom_sketch.cpp -o local/custom_sketch_test
qemu-arm-static local/custom_sketch_test PROJECT/main.bin PROJECT/module.bin ring
```

## Historischer Blinky-Build mit festem MAIN-Block

Dieser Entwicklungsbuild dokumentiert den zuerst geprüften, kleinen
Onboard-Adapter. Für eigene Programme mit aktueller Scan-Zuordnung und
größerem Code dient der oben beschriebene Modulcompiler.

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

## Bootpaar sichern, installieren und wiederherstellen

Die CLI installiert den unterstützten MAIN-Codeblock einer kompatiblen
Bootreferenz und gegebenenfalls ein geprüftes natives Sketch-Modul.
`boot-install` verlangt eine unveränderte Hardwarekonfiguration.
Vor dem Installieren den Gateway deaktivieren und andere Programme
beenden, die den Controller konfigurieren oder seine Ausgänge steuern.
Pro Controller verhindert eine lokale Sperre gleichzeitig laufende
Bootbefehle desselben Linux-Benutzers. Andere Rechner werden dadurch
nicht gesperrt.

Ein eigenständiges Backup liest die Anwendung, CRC, Hardwarekonfiguration
und Autostart-Datei zweimal und speichert sie lokal. Der Zielordner muss
neu sein; sein übergeordneter Ordner muss bereits existieren.

```sh
mkdir -p local/backups
./build/open-cx7000 boot-backup <CX7000-IPv4> local/backups/original
```

Der Ordner enthält `Port_851.app`, `Port_851.crc`, `CurrentConfig.xml`,
`Port_851.autostart` und `controller-ams.txt`. Dateien erhalten Modus
0600, der Ordner 0700. Diese lokalen Hersteller- und Konfigurationsdaten
gehören außerhalb des Veröffentlichungsrepositorys.

Für eine Installation die unveränderte `CurrentConfig.xml` des Aufbaus
zum Bootpacker-Ergebnis legen. Beim Empfänger muss dieselbe Datei schon
für `receiver-tag` beim Cross-Compile verwendet worden sein.

```sh
cp local/backups/original/CurrentConfig.xml local/boot-blinky/
./build/open-cx7000 boot-install <CX7000-IPv4> local/boot-blinky local/backups/before-blinky
./build/open-cx7000 boot-restore <CX7000-IPv4> local/backups/before-blinky local/backups/before-restore
```

Optional akzeptiert jeder Bootbefehl als letztes Argument die lokale
AMS Net ID. Die Route muss bereits eingerichtet sein. Installieren und
Wiederherstellen verlangen den PLC-Zustand RUN und den unterstützten
leeren Autostart-Marker. Beide CRC-Paare werden geprüft. Außerhalb des
MAIN-Blocks und des geprüften Modulbereichs müssen die Anwendungen
bytegleich sein, ebenso die lokale
und die am Controller gelesene `CurrentConfig.xml`. Eine Wiederherstellung
prüft zusätzlich die AMS Net ID aus dem Backup. Auch dabei wird der
aktuelle Stand zuerst in einem neuen lokalen Ordner gesichert.

Die Installation synchronisiert die lokale Sicherung auf den Datenträger,
schreibt alte und neue Bootdateien unter temporären Namen auf die SD-Karte
und liest alle vier Dateien zurück. Unmittelbar vor dem Austausch werden
die aktiven Bootdateien erneut verglichen. Nach dem Austausch folgen
Rücklesen, Neustart, eine Sekunde stabile RUN-Abfragen von Systemdienst
und PLC sowie ein weiterer Dateivergleich.
RUN bestätigt den Start der Laufzeit; die Funktion des Programms muss
anschließend an seinen I/Os oder mit `receiver-status` geprüft werden.
Beim Start kürzt der CX7000 die unterstützte 28-Byte-CRC-Datei auf die
ebenfalls gültige 20-Byte-Form. Nur das Entfernen dieses festen optionalen
Metadatensatzes wird nach dem Neustart akzeptiert. Prüfsumme, Anwendung,
Hardwarekonfiguration und Autostart-Marker müssen weiterhin übereinstimmen.

Fehler nach Beginn des Austauschs sowie SIGINT, SIGTERM und SIGHUP
lösen eine Rücksicherung mit Neustart und bytegenauem Vergleich aus.
Die Fehlermeldung nennt die lokale Sicherung. Bei **ROLLBACK INCOMPLETE**
bleiben die noch vorhandenen SD-Stagingdateien erhalten; ihre Namen
stehen ebenfalls in der Fehlermeldung. `staging-prefix.txt` in der lokalen
Installationssicherung hält den SD-Präfix bereits vor dem ersten Schreibzugriff
fest. Die Dateiendungen sind `-old-app.tmp`, `-old-crc.tmp`, `-new-app.tmp`
und `-new-crc.tmp`. Ein Stromausfall oder SIGKILL
kann zwischen den beiden Dateitauschoperationen liegen: Das Paar wird
nicht atomar getauscht. Für diesen Fall bleiben lokale Sicherung und
SD-Stagingdateien zur manuellen Wiederherstellung erhalten. `boot-restore`
ist für ein noch laufendes, kompatibles Bootpaar vorgesehen; es ist kein
Reparaturbefehl für einen bereits beschädigten Bootzustand.

Für das Compilerpaket mit geänderten PLC-I/O-Verknüpfungen dienen
`boot-install-io` und `boot-restore-io` mit denselben Argumenten wie
die entsprechenden Bootpaar-Befehle. Ein Installationspaket enthält
zusätzlich `PreviousConfig.xml`; es muss vor dem Upload bytegleich
zum Controllerstand sein. Der Compiler erlaubt nur Änderungen der
SPS-Kopierregeln und Symbolnamen. Native Geräteprofile, Task, PLC-
Instanz und Netzwerkeinstellungen bleiben erhalten. Bei einer solchen
Installation kommen die SD-Dateien `-old-config.tmp` und
`-new-config.tmp` hinzu. Rücksicherung stellt auch die Konfiguration
wieder her.

Der WebUI-Upload prüft zusätzlich die seit dem Compile unveränderte
Referenzanwendung und die Paket-Prüfsumme. Ein Fehler bei Empfänger-
Signatur, Null-Ausgangsquittung oder E-Bus-OP-Prüfung stellt den
vorherigen Stand wieder her. SIGINT, SIGTERM und SIGHUP fordern im
Server einen geordneten Abbruch an; ein laufender Dateitausch wird
zurückgesichert, bevor die HTTP-Worker und der Gateway enden.

`ctest` prüft den Dateitausch mit synthetischen Dateien und simulierten
Transportfehlern, ohne einen Controller anzusprechen. Für eine lokal
vorhandene Referenz lassen sich zusätzlich die echten Dateiformate und
die öffentliche Installationsschnittstelle prüfen:

```sh
./build/cx7000_boot_image_test /pfad/zur/referenz /pfad/zum/bootpaar /pfad/zur/main.bin
# Der Referenzordner enthält CurrentConfig.xml und receiver/ mit dem passenden Bootpaar.
./build/cx7000_boot_deploy_test /pfad/zur/referenz
```

Auch diese beiden Tests führen keine Hardwarezugriffe aus. Herstellerdateien
werden nur aus den angegebenen lokalen Ordnern gelesen.

## ARM-Empfänger prüfen

Für den Empfänger im obigen Build-Befehl die Datei `blinky.cpp`
durch `examples/standalone/output_receiver.cpp` ersetzen. Für den
Gateway-Betrieb kommt beim Cross-Compile die Prüfsumme der
zugehörigen, unveränderten Bootkonfiguration hinzu.

```sh
tag=$(./build/open-cx7000 receiver-tag /pfad/zur/CurrentConfig.xml)
# Diesen Schalter zum arm-linux-gnueabihf-g++-Aufruf hinzufügen
# -DCX7000_RECEIVER_BOOT_TAG="$tag"
```

Der folgende historische V1-Empfängertest verwendet das bestehende
32-Bit-Ausgangsabbild der Bootreferenz. Neue Builds verwenden V2 mit
variabler Länge und CRC über Header sowie das gesamte Ausgangsbild. Ein Bild enthält vier Little-Endian-Wörter.

| Wort | Inhalt |
| --- | --- |
| 0 | Fortlaufende Sequenznummer, beim Überlauf null überspringen |
| 1 | Watchdog-Intervall in Millisekunden von 100 bis 86.400.000 |
| 2 | Vollständiges 32-Bit-Ausgangsabbild |
| 3 | CRC-32/ISO-HDLC über die ersten zwölf Byte |

Die Referenz hat den Eingangsbereich für das Bild auf ADS-Port 851
mit Indexgruppe `0x4040` und Offset `0x5e890`. Der Empfänger
veröffentlicht die zuletzt angenommene Sequenz an Offset `0x5e6a8`
und die Boot-Prüfsumme an Offset `0x5e8ac`. Die Signatur
`0x43583701` an Offset `0x5e8b0` wird bei verfügbarer Uhr gesetzt.

Der Test lädt den kompilierten 424-Byte-Block und führt ihn unter
QEMU aus. Er prüft ein vollständiges Bild, ein während der
Übertragung inkonsistentes Bild, wiederholte und ältere
Sequenznummern, beide Zeitgrenzen und den Ausfall der Uhr.

```sh
arm-linux-gnueabihf-g++ -std=c++20 -O2 -static -I include \
  tests/output_receiver.cpp -o local/output_receiver_test
qemu-arm-static local/output_receiver_test local/main.bin
```

Wenn eine passende Empfänger-Anwendung auf dem CX7000 läuft, zeigt
der folgende Befehl ihre zuletzt quittierte Sequenznummer, das
Eingangs- und das Ausgangsabbild. Die Abfrage verändert keine Ausgänge.

```sh
./build/open-cx7000 receiver-status <CX7000-IPv4>
```

`./build/open-cx7000 receiver-map <CX7000-IPv4>` liest die Zuordnung
aus der gespeicherten Bootkonfiguration. Die Tabelle gibt pro
Verknüpfung die Station, den PDO-Eintrag und die Position im
32-Bit-SPS-Prozessabbild aus. Die Tabelle beschreibt die gespeicherte
Konfiguration. Welche E-Bus-Klemmen physisch antworten, steht im Scan.

Der C++-Transport prüft vor einem Schreibzugriff den RUN-Zustand,
die Empfängersignatur und beim Gateway die Boot-Prüfsumme. Er leitet die nächste Sequenznummer aus der
Quittung ab und überträgt die 16 Byte in einem einzelnen ADS-Aufruf.
Der Prüfstand bestätigte O1 und I1 auf High bei 50 ms Sendeintervall.
543 ms nach Beginn des letzten Sendeaufrufs waren O1 und I1 wieder
Low. Der eingestellte Watchdog betrug 500 ms. Das vorherige Bootpaar
wurde anschließend bytegenau wiederhergestellt.

Im anschließenden Gateway-Test schaltete ein Modbus-TCP-Schreibbefehl
O1. I1 folgte über die physische Drahtbrücke und wurde über Modbus
gelesen. Der Browser-Override hielt O1 über das Watchdog-Intervall
hinaus. O2 war in der getesteten Bootkonfiguration ohne Verknüpfung
und wurde für Schreibzugriffe abgelehnt. Nach dem Test wurde das
bisherige Bootprogramm wiederhergestellt.
