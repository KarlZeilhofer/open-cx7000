# API für eigenständige C++-Programme

`Arduino.h` stellt `setup()`, `loop()`, `millis()`, `digitalRead()` und
`digitalWrite()` bereit. Die erzeugte Datei `cx7000_io.hpp` enthält typisierte
Pins mit der tatsächlichen Bitposition und PDO-Breite. `analogRead(pin)` und
`analogWrite(pin, value)` übertragen Ganzzahlen mit und ohne Vorzeichen,
`float` und `double` als ihre ursprünglichen Bitmuster. Teilbreite Ganzzahlen
werden mit ihrer tatsächlichen Breite gelesen und geprüft: ein unsigned
3-Bit-Ausgang nimmt 0 bis 7 an. Ein Wert außerhalb des Wertebereichs führt zu
einem Programmfehler und einem Null-Ausgangsbild.

`CX_EXPORT(variable)` veröffentlicht einen benannten skalaren Wert für die
Diagnose. `CX_EXPORT_READONLY(variable)` schützt ihn vor Diagnose-Schreibbefehlen;
konstante Variablen sind automatisch schreibgeschützt. `logMessage("Text")`
und `logValue("Text", value)` schreiben in einen begrenzten Ringpuffer.
`diagnostics()` liefert unter anderem Zykluszähler, letzte und maximale Laufzeit,
kooperatives Laufzeitbudget und Fehlerzustand. Zeitangaben haben Millisekundenauflösung.

## Retain-Daten

Eine Anwendung reserviert ihren binären Speicher ausdrücklich:

```cpp
#include <Arduino.h>
CX_RETAIN_RESERVE(128, "my-machine/counter-v1");
std::uint32_t counter;

void setup() { retainLoad(counter); }
void loop() {
    // Bei einem passenden Ereignis:
    // ++counter;
    // if (!retainStore(counter)) logValue("retain error", retainError());
}
```

`retainLoad(destination, bytes, offset)` und
`retainStore(source, bytes, offset)` liefern `bool`. Für einen trivial kopierbaren
C++-Wert kann die Bytezahl entfallen: `retainStore(counter, offset)`.
`retainCapacity()` liefert die angeforderte Nutzgröße; `retainError()` den
nativen Fehlercode. Die API verwendet die tatsächliche NOVRAM-Schnittstelle
über SPI. Sie hat keinen Ersatzspeicher im RAM und schreibt keine SD-Datei.

Die Nutzgröße beträgt 1 bis 4064 Byte. Zwei versionierte Datensätze mit CRC
benötigen zusätzlichen physischen Speicher im 8-KiB-NOVRAM. Die stabile Kennung
enthält 1 bis 63 Zeichen. Sie muss bei einer neuen Programmversion unverändert
bleiben, solange das binäre Datenformat gleich bleibt. Schema, Versionsnummer,
Wertebereiche und Migrationen liegen beim Anwenderprogramm.

Vor der ersten Initialisierung veröffentlicht der Controller eine vollständige
8-KiB-Lesekopie. Konstruktoren und `setup()` warten; die Ausgänge bleiben null.
Der Linux-Installer muss die Sicherung dauerhaft speichern, zurücklesen und
erst danach die passende CRC und Reservierung freigeben. Die erste freigegebene
Reservierung enthält **Nullbytes**. Nichtnull-Standardwerte setzt und speichert
die Anwendung selbst, wie in [retained_counter.cpp](../examples/custom/retained_counter.cpp).
Ein gültiger eigener Datensatz wird beim nächsten Programmstart ohne Linux
wieder geladen. Fremde oder unbekannte belegte Bereiche werden nicht überschrieben.

Reservierung, Sicherungsfreigabe, Startreihenfolge, Eigentümerprüfung und
Fehlerfälle wurden im ARM-Modell mit dem tatsächlichen Journalcode geprüft.
SPI-Schreibzugriff und Datenhaltung nach Abschalten am realen Gerät sind noch
nicht bestätigt. Normale Builds sperren deshalb NOVRAM-Schreibzugriffe mit
`NativeRetainError::persistence_unverified`; eine frische Reservierung kann
noch nicht produktiv freigegeben werden. Der [Firmware-Audit](native-retain-audit.md)
beschreibt die offene Prüfung der Hardware und der SPI-Fehlermeldungen.

Programme mit `CX_RETAIN_RESERVE` lassen sich als Offline-Artefakt kompilieren.
Der reguläre Web-Upload bleibt für diese Programme gesperrt, solange der
physische Speicherpfad und seine Persistenz am Gerät nicht bestätigt sind.
Dadurch wird kein vorhersehbar fehlschlagender Retain-Build auf den Controller
übertragen. Die experimentellen Hardwareproben verwenden einen getrennten,
ausdrücklich aktivierten Transport.

## Laufzeitgrenzen

Code, Daten, BSS, unveränderte Datenvorlage und Relokationen teilen sich maximal
960 KiB. Jedes Prozessabbild umfasst höchstens 64 KiB. Heap, Betriebssystem- und
beliebige Arduino-Boardbibliotheken gehören nicht zur freistehenden Umgebung;
Exceptions und RTTI sind abgeschaltet.

`loop()` muss zurückkehren. Ein kooperatives Laufzeitbudget erkennt eine
Überschreitung nach der Rückkehr. Die native Unterbrechung einer Endlosschleife
und die anschließende Wiederaufnahme des SPS-Tasks werden noch untersucht;
diese CPU-Watchdog-Funktion ist in normalen Builds gesperrt. Der
Netzwerk-Watchdog des I/O-Empfängers bleibt davon getrennt.
