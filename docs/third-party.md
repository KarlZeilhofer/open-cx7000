# Drittkomponenten und Veröffentlichung

Die MIT-Lizenz dieses Repositorys gilt für den hier veröffentlichten
eigenen Code und die eigene Dokumentation. Das Repository enthält keine
Beckhoff-SD-Abbilder, TwinCAT-Firmware, ausgelesenen Bootprojekte,
lizenzpflichtigen Bibliotheken, proprietären Debug-Symbole oder
Anmeldedaten. ESI-Dateien und Bootreferenzen bezieht der Anwender für
seinen Aufbau aus den zulässigen Quellen und hält sie lokal.

- Beckhoff AdsLib wird aus dem offiziellen MIT-lizenzierten Repository
  gebaut. Bei einer Weitergabe des kompilierten Programms ist der
  zugehörige Copyright- und Lizenztext der Bibliothek beizulegen.
  [Beckhoff AdsLib](https://github.com/Beckhoff/ADS/blob/master/LICENSE)
- Boost.Asio und Boost.Beast stammen aus der Boost-Distribution.
  [Boost Software License](https://www.boost.org/LICENSE_1_0.txt)
- TinyXML-2 und RapidJSON werden als externe Linux-Bibliotheken verwendet.
  [TinyXML-2](https://github.com/leethomason/tinyxml2/blob/master/LICENSE.txt)
  · [RapidJSON](https://github.com/Tencent/rapidjson/blob/master/license.txt)
- Die Linux-Version von OpenSSL liefert SHA-256 für die Prüfung
  von Bootreferenzen. Bei Weitergabe gelten die Lizenzbedingungen
  der eingesetzten OpenSSL-Version.
  [OpenSSL](https://openssl-library.org/source/license/)

Der originale CX7000 verwendet seine Beckhoff-Laufzeit. Beckhoff führt
unter anderem TC1000 (ADS), TC1100 (I/O) und TC1200 (PLC) als ab Werk
lizenzierte Funktionen auf. Das Modbus-TCP-Gateway im Projekt läuft
auf dem Linux-Rechner. Welche zusätzlichen Nutzungsrechte sich auf
weitere Firmware, Referenzen oder einen bestimmten Einsatz beziehen,
richtet sich nach den jeweils einschlägigen Bedingungen.
[Beckhoff, CX7000-Produktübersicht](https://infosys.beckhoff.com/content/1033/cx7000/97432276599842581515.html)
