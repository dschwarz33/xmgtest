# Mitwirken

Änderungen für `main` bitte auf eine Aufgabe begrenzen und mit einem passenden Test einreichen. Bei Änderungen der Oberfläche helfen Screenshots mit Beispieldaten. Codekommentare sind auf Englisch. Texte der Oberfläche werden auf Deutsch und Englisch gepflegt.

## Lokal prüfen

```sh
tools/check
```

Der Testlauf verwendet ein temporäres Benutzerverzeichnis, eine eigene D-Bus-Sitzung und das Qt-Offscreen-Backend. Für zusätzliche Prüfungen mit Clang, AddressSanitizer und UndefinedBehaviorSanitizer gibt es das CMake-Preset `check`.

Hardwareaktionen benötigen eine bewusste Freigabe. Verwende für Tests von USB, OASIS, Lüftersteuerung und Profilwechseln die vorhandenen Simulationen. Für Prozesstests nur selbst gestartete Testprozesse verwenden.

## Freigaben

1. Die Projektversion in `CMakeLists.txt`, die Dokumentation und den Versionsverlauf aktualisieren. Den Stand auf `main` prüfen.
2. Einen neuen Zweig `release/vX.Y.Z` vom exakt getesteten Commit anlegen. Die Nummer muss mit der CMake-Projektversion übereinstimmen.
3. Die Updateprüfung mit der aktuellen und der vorherigen Version testen. Eine bestehende Freigabe bleibt unverändert. Korrekturen bekommen eine neue Versionsnummer.

Nur Quellcode, Tests, benötigte Assets und freigegebene Dokumentation gehören in das Repository. Messdaten, lokale Zuordnungen, Zugänge und private Systemberichte bleiben außerhalb.
